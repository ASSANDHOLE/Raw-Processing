// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "export_internal.hpp"
#include <QColorSpace>
#include <QFile>
#include <QScopeGuard>
#include <algorithm>
#include <avif/avif.h>
#include <cmath>
#include <jxl/color_encoding.h>
#include <jxl/decode.h>
#include <jxl/encode.h>
#include <jxl/thread_parallel_runner.h>
#include <memory>
#include <opencv2/core/utility.hpp>
#include <thread>
#include <turbojpeg.h>

namespace rawdev::gui {
namespace {
int threads() {
    return int(std::clamp(std::thread::hardware_concurrency(), 1u, 16u));
}
void avif_check(avifResult result) {
    if (result != AVIF_RESULT_OK)
        throw std::runtime_error(std::string("AVIF: ") + avifResultToString(result));
}
void jxl_check(JxlEncoderStatus result) {
    if (result != JXL_ENC_SUCCESS)
        throw std::runtime_error("JPEG XL encoding failed");
}
void jxl_check(JxlDecoderStatus result) {
    if (result != JXL_DEC_SUCCESS)
        throw std::runtime_error("JPEG XL decoding/profile verification failed");
}
JxlColorEncoding jxl_color(bool hdr) {
    JxlColorEncoding color{};
    JxlColorEncodingSetToSRGB(&color, JXL_FALSE);
    if (hdr) {
        color.primaries = JXL_PRIMARIES_2100;
        color.transfer_function = JXL_TRANSFER_FUNCTION_PQ;
    }
    return color;
}
double pq(double nits) {
    // SMPTE ST 2084 inverse EOTF, absolute luminance in cd/m².
    constexpr double m1 = 2610.0 / 16384, m2 = 2523.0 / 32;
    constexpr double c1 = 3424.0 / 4096, c2 = 2413.0 / 128, c3 = 2392.0 / 128;
    const double p = std::pow(std::clamp(nits / 10000.0, 0.0, 1.0), m1);
    return std::pow((c1 + c2 * p) / (1 + c3 * p), m2);
}
double srgb(double v) {
    v = std::clamp(v, 0.0, 1.0);
    return v <= .0031308 ? 12.92 * v : 1.055 * std::pow(v, 1.0 / 2.4) - .055;
}
}
void render_export_row(const Rgb *input, int count, uint16_t *output, const ExportSettings &settings,
                       int depth, float peak_ratio) {
    const double scale = (1u << depth) - 1;
    for (int i = 0; i < count; ++i) {
        const auto rgb = output_highlights(settings.hdr ? input[i] : rec2020_to_srgb(input[i]), peak_ratio, settings.hdr);
        for (int c = 0; c < 3; ++c) {
            if (!std::isfinite(rgb[c]))
                throw std::runtime_error("Export contains non-finite pixels");
            const double value = settings.hdr ? pq(double(rgb[c]) * settings.reference_white) : srgb(rgb[c]);
            output[3 * i + c] = uint16_t(std::lround(value * scale));
        }
    }
}
void render_export_rows(const Rgb *input, int input_stride, uint16_t *output, size_t output_stride,
                        int width, int height, const ExportSettings &settings, int depth, float peak_ratio,
                        const CancelCheck &cancel) {
    // Poll on the calling thread. Each worker writes disjoint rows using the same transfer function.
    for (int first = 0; first < height; first += 64) {
        check_cancelled(cancel);
        cv::parallel_for_(cv::Range(first, std::min(first + 64, height)), [&](const cv::Range &rows) {
            for (int y = rows.start; y < rows.end; ++y)
                render_export_row(input + size_t(y) * input_stride, width, output + size_t(y) * output_stride,
                                  settings, depth, peak_ratio);
        }, 8);
    }
    check_cancelled(cancel);
}
namespace {
void write_bytes(const QString &path, const void *data, std::size_t size) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) ||
        file.write(static_cast<const char *>(data), qint64(size)) != qint64(size) || !file.flush())
        throw std::runtime_error("Cannot write encoded export: " + file.errorString().toStdString());
}
QByteArray read_bytes(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error("Cannot reopen encoded export");
    auto bytes = file.readAll();
    if (bytes.isEmpty() || file.error() != QFile::NoError)
        throw std::runtime_error("Cannot read encoded export");
    return bytes;
}
void encode_avif(const QString &path, const Image &image, const ExportSettings &settings,
                 std::vector<uint16_t> &pixels, const ExportMetadata &metadata) {
    const auto sampling = export_sampling(ExportKind::Avif, settings);
    const auto format = sampling == ChromaSampling::S444   ? AVIF_PIXEL_FORMAT_YUV444
                        : sampling == ChromaSampling::S422 ? AVIF_PIXEL_FORMAT_YUV422
                                                           : AVIF_PIXEL_FORMAT_YUV420;
    std::unique_ptr<avifImage, decltype(&avifImageDestroy)> target(
        avifImageCreate(image.width, image.height, 10, format), avifImageDestroy);
    std::unique_ptr<avifEncoder, decltype(&avifEncoderDestroy)> encoder(avifEncoderCreate(),
                                                                        avifEncoderDestroy);
    if (!target || !encoder)
        throw std::bad_alloc();
    target->colorPrimaries = settings.hdr ? AVIF_COLOR_PRIMARIES_BT2020 : AVIF_COLOR_PRIMARIES_BT709;
    target->transferCharacteristics =
        settings.hdr ? AVIF_TRANSFER_CHARACTERISTICS_SMPTE2084 : AVIF_TRANSFER_CHARACTERISTICS_SRGB;
    target->matrixCoefficients =
        settings.hdr ? AVIF_MATRIX_COEFFICIENTS_BT2020_NCL : AVIF_MATRIX_COEFFICIENTS_BT709;
    target->yuvRange = AVIF_RANGE_FULL;
    if (!metadata.exif.isEmpty())
        avif_check(avifImageSetMetadataExif(target.get(),
                                            reinterpret_cast<const uint8_t *>(metadata.exif.constData()),
                                            metadata.exif.size()));
    if (!metadata.xmp.isEmpty())
        avif_check(avifImageSetMetadataXMP(
            target.get(), reinterpret_cast<const uint8_t *>(metadata.xmp.constData()), metadata.xmp.size()));
    avifRGBImage rgb{};
    avifRGBImageSetDefaults(&rgb, target.get());
    rgb.format = AVIF_RGB_FORMAT_RGB;
    rgb.depth = 10;
    rgb.pixels = reinterpret_cast<uint8_t *>(pixels.data());
    rgb.rowBytes = image.width * 3 * sizeof(uint16_t);
    avif_check(avifImageRGBToYUV(target.get(), &rgb));
    encoder->codecChoice = AVIF_CODEC_CHOICE_AOM;
    encoder->maxThreads = threads();
    encoder->autoTiling = AVIF_TRUE;
    encoder->speed = 6;
    encoder->quality = settings.quality;
    avifRWData output = AVIF_DATA_EMPTY;
    const auto cleanup = qScopeGuard([&] { avifRWDataFree(&output); });
    avif_check(avifEncoderWrite(encoder.get(), target.get(), &output));
    write_bytes(path, output.data, output.size);
}
void encode_jxl(const QString &path, const Image &image, const ExportSettings &settings,
                const std::vector<uint16_t> &pixels, const CancelCheck &cancel,
                const ExportMetadata &metadata) {
    std::unique_ptr<JxlEncoder, decltype(&JxlEncoderDestroy)> encoder(JxlEncoderCreate(nullptr),
                                                                      JxlEncoderDestroy);
    std::unique_ptr<void, decltype(&JxlThreadParallelRunnerDestroy)> runner(
        JxlThreadParallelRunnerCreate(nullptr, threads()), JxlThreadParallelRunnerDestroy);
    if (!encoder || !runner)
        throw std::bad_alloc();
    jxl_check(JxlEncoderSetParallelRunner(encoder.get(), JxlThreadParallelRunner, runner.get()));
    JxlBasicInfo info;
    JxlEncoderInitBasicInfo(&info);
    info.xsize = image.width;
    info.ysize = image.height;
    info.bits_per_sample = 16;
    info.uses_original_profile = settings.quality == 100;
    info.intensity_target = settings.hdr ? 10000 : 255;
    jxl_check(JxlEncoderSetBasicInfo(encoder.get(), &info));
    const auto color = jxl_color(settings.hdr);
    jxl_check(JxlEncoderSetColorEncoding(encoder.get(), &color));
    if (!metadata.empty()) {
        jxl_check(JxlEncoderUseContainer(encoder.get(), JXL_TRUE));
        jxl_check(JxlEncoderUseBoxes(encoder.get()));
        if (!metadata.exif.isEmpty()) {
            // JXL Exif boxes prefix the TIFF packet with a big-endian uint32
            // TIFF-header offset. Our packet starts immediately after it.
            QByteArray exif(4, '\0');
            exif.append(metadata.exif);
            jxl_check(JxlEncoderAddBox(encoder.get(), "Exif",
                                       reinterpret_cast<const uint8_t *>(exif.constData()), exif.size(),
                                       JXL_FALSE));
        }
        if (!metadata.xmp.isEmpty())
            jxl_check(JxlEncoderAddBox(encoder.get(), "xml ",
                                       reinterpret_cast<const uint8_t *>(metadata.xmp.constData()),
                                       metadata.xmp.size(), JXL_FALSE));
    }
    auto *frame = JxlEncoderFrameSettingsCreate(encoder.get(), nullptr);
    if (!frame)
        throw std::bad_alloc();
    jxl_check(JxlEncoderFrameSettingsSetOption(frame, JXL_ENC_FRAME_SETTING_EFFORT, 5));
    jxl_check(JxlEncoderSetFrameDistance(frame, JxlEncoderDistanceFromQuality(float(settings.quality))));
    jxl_check(JxlEncoderSetFrameLossless(frame, settings.quality == 100));
    const JxlPixelFormat format{3, JXL_TYPE_UINT16, JXL_NATIVE_ENDIAN, 0};
    jxl_check(JxlEncoderAddImageFrame(frame, &format, pixels.data(), pixels.size() * sizeof(uint16_t)));
    JxlEncoderCloseInput(encoder.get());
    QFile output(path);
    if (!output.open(QIODevice::WriteOnly))
        throw std::runtime_error("Cannot write JPEG XL export");
    std::vector<uint8_t> buffer(1024 * 1024);
    JxlEncoderStatus status = JXL_ENC_NEED_MORE_OUTPUT;
    while (status == JXL_ENC_NEED_MORE_OUTPUT) {
        check_cancelled(cancel);
        auto *next = buffer.data();
        auto remaining = buffer.size();
        status = JxlEncoderProcessOutput(encoder.get(), &next, &remaining);
        const auto count = qint64(buffer.size() - remaining);
        if (output.write(reinterpret_cast<const char *>(buffer.data()), count) != count)
            throw std::runtime_error("Cannot write JPEG XL export");
    }
    jxl_check(status);
    if (!output.flush())
        throw std::runtime_error("Cannot finish JPEG XL export");
}
}
QString export_extension(ExportKind kind) {
    switch (kind) {
    case ExportKind::Exr:
        return "exr";
    case ExportKind::Png:
        return "png";
    case ExportKind::Avif:
        return "avif";
    case ExportKind::Jxl:
        return "jxl";
    case ExportKind::Heic:
        return "heic";
    case ExportKind::Jpeg:
        return "jpg";
    default:
        throw std::invalid_argument("Select an export format");
    }
}
QString export_filter(ExportKind kind) {
    switch (kind) {
    case ExportKind::Exr:
        return "OpenEXR (*.exr)";
    case ExportKind::Png:
        return "PNG (*.png)";
    case ExportKind::Avif:
        return "AVIF (*.avif)";
    case ExportKind::Jxl:
        return "JPEG XL (*.jxl)";
    case ExportKind::Heic:
        return "HEIC (*.heic *.heif)";
    case ExportKind::Jpeg:
        return "JPEG (*.jpg *.jpeg)";
    default:
        throw std::invalid_argument("Select an export format");
    }
}
ChromaSampling export_sampling(ExportKind kind, const ExportSettings &settings) {
    if (settings.sampling != ChromaSampling::Auto)
        return settings.sampling;
    switch (kind) {
    case ExportKind::Heic:
        return ChromaSampling::S420;
    case ExportKind::Avif:
        return ChromaSampling::S444;
    case ExportKind::Jpeg:
        return settings.quality > 90 ? ChromaSampling::S444 : ChromaSampling::S420;
    default:
        return ChromaSampling::Auto;
    }
}
void validate_export_settings(const ExportSettings &settings) {
    const auto &h=settings.heic_compression;
    if(h.cb_offset < -12 || h.cb_offset > 12 || h.cr_offset < -12 || h.cr_offset > 12)
        throw std::invalid_argument("HEIC chroma QP offsets must be between -12 and +12");
    if (settings.quality < 1 || settings.quality > 100 || !std::isfinite(settings.reference_white) ||
        settings.reference_white < 80 || settings.reference_white > 500)
        throw std::invalid_argument("Export quality must be 1–100 and HDR reference white 80–500 nits");
    const auto s = settings.sampling;
    if (s != ChromaSampling::Auto && s != ChromaSampling::S420 && s != ChromaSampling::S422 &&
        s != ChromaSampling::S444)
        throw std::invalid_argument("Invalid export chroma sampling");
}
namespace {
int jpeg_sampling(ChromaSampling s) {
    switch (s) {
    case ChromaSampling::S420:
        return TJSAMP_420;
    case ChromaSampling::S422:
        return TJSAMP_422;
    case ChromaSampling::S444:
        return TJSAMP_444;
    default:
        throw std::invalid_argument("JPEG sampling must be resolved before encoding");
    }
}
void jpeg_check(tjhandle codec, int status) {
    if (status < 0)
        throw std::runtime_error(std::string("JPEG: ") + tj3GetErrorStr(codec));
}
}
void write_sampled_jpeg(const QString &path, const QImage &image, const ExportSettings &settings) {
    if (image.format() != QImage::Format_ARGB32)
        throw std::invalid_argument("Expected rendered 8-bit JPEG pixels");
    auto codec = tj3Init(TJINIT_COMPRESS);
    if (!codec)
        throw std::runtime_error(tj3GetErrorStr(nullptr));
    const auto close = qScopeGuard([&] { tj3Destroy(codec); });
    jpeg_check(codec,
               tj3Set(codec, TJPARAM_SUBSAMP, jpeg_sampling(export_sampling(ExportKind::Jpeg, settings))));
    jpeg_check(codec, tj3Set(codec, TJPARAM_QUALITY, settings.quality));
    jpeg_check(codec, tj3Set(codec, TJPARAM_DENSITYUNITS, 2));
    jpeg_check(codec, tj3Set(codec, TJPARAM_XDENSITY, (image.dotsPerMeterX() + 50) / 100));
    jpeg_check(codec, tj3Set(codec, TJPARAM_YDENSITY, (image.dotsPerMeterY() + 50) / 100));
    auto icc = image.colorSpace().iccProfile();
    if (icc.isEmpty())
        throw std::runtime_error("Missing JPEG color profile");
    jpeg_check(codec, tj3SetICCProfile(codec, reinterpret_cast<unsigned char *>(icc.data()), icc.size()));
    unsigned char *bytes = nullptr;
    size_t length = 0;
    const auto release = qScopeGuard([&] { tj3Free(bytes); });
    constexpr int format = Q_BYTE_ORDER == Q_LITTLE_ENDIAN ? TJPF_BGRA : TJPF_ARGB;
    jpeg_check(codec, tj3Compress8(codec, image.constBits(), image.width(), int(image.bytesPerLine()),
                                   image.height(), format, &bytes, &length));
    write_bytes(path, bytes, length);
}
void verify_jpeg_sampling(const QString &path, ChromaSampling expected) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error("Cannot reopen JPEG sampling header");
    const auto *bytes = file.map(0, file.size());
    if (!bytes)
        throw std::runtime_error("Cannot map JPEG sampling header");
    auto codec = tj3Init(TJINIT_DECOMPRESS);
    if (!codec)
        throw std::runtime_error(tj3GetErrorStr(nullptr));
    const auto close = qScopeGuard([&] { tj3Destroy(codec); });
    jpeg_check(codec, tj3DecompressHeader(codec, bytes, size_t(file.size())));
    if (tj3Get(codec, TJPARAM_SUBSAMP) != jpeg_sampling(expected))
        throw std::runtime_error("JPEG chroma sampling verification failed");
}
DecodedExport read_modern_export(const QString &path, ExportKind kind, QSize expected,
                                 const CancelCheck &cancel) {
    check_cancelled(cancel);
    const auto bytes = read_bytes(path);
    if (kind == ExportKind::Heic)
        return decode_heic(bytes, expected, cancel, true);
    DecodedExport result;
    if (kind == ExportKind::Avif) {
        std::unique_ptr<avifDecoder, decltype(&avifDecoderDestroy)> decoder(avifDecoderCreate(),
                                                                            avifDecoderDestroy);
        if (!decoder)
            throw std::bad_alloc();
        decoder->maxThreads = threads();
        decoder->imageSizeLimit = uint32_t(pixel_count(expected.width(), expected.height()));
        avif_check(avifDecoderSetIOMemory(decoder.get(), reinterpret_cast<const uint8_t *>(bytes.constData()),
                                          bytes.size()));
        avif_check(avifDecoderParse(decoder.get()));
        auto *image = decoder->image;
        if (QSize(image->width, image->height) != expected)
            throw std::runtime_error("AVIF dimensions verification failed");
        check_cancelled(cancel);
        // Subsampling and range are available from the decoded AV1 frame, not just the container parse.
        avif_check(avifDecoderNextImage(decoder.get()));
        result.size = QSize(image->width, image->height);
        result.depth = image->depth;
        result.hdr = image->transferCharacteristics == AVIF_TRANSFER_CHARACTERISTICS_SMPTE2084;
        if (image->yuvFormat == AVIF_PIXEL_FORMAT_YUV444)
            result.sampling = ChromaSampling::S444;
        else if (image->yuvFormat == AVIF_PIXEL_FORMAT_YUV422)
            result.sampling = ChromaSampling::S422;
        else if (image->yuvFormat == AVIF_PIXEL_FORMAT_YUV420)
            result.sampling = ChromaSampling::S420;
        if (result.size != expected || result.depth != 10 || result.sampling == ChromaSampling::Auto ||
            image->yuvRange != AVIF_RANGE_FULL || image->transformFlags || decoder->imageCount != 1 ||
            image->colorPrimaries !=
                (result.hdr ? AVIF_COLOR_PRIMARIES_BT2020 : AVIF_COLOR_PRIMARIES_BT709) ||
            image->transferCharacteristics !=
                (result.hdr ? AVIF_TRANSFER_CHARACTERISTICS_SMPTE2084 : AVIF_TRANSFER_CHARACTERISTICS_SRGB) ||
            image->matrixCoefficients !=
                (result.hdr ? AVIF_MATRIX_COEFFICIENTS_BT2020_NCL : AVIF_MATRIX_COEFFICIENTS_BT709))
            throw std::runtime_error("AVIF dimensions/depth/color verification failed");
        std::vector<uint16_t> pixels(std::size_t(expected.width()) * expected.height() * 3);
        avifRGBImage rgb{};
        avifRGBImageSetDefaults(&rgb, image);
        rgb.format = AVIF_RGB_FORMAT_RGB;
        rgb.depth = 16;
        rgb.pixels = reinterpret_cast<uint8_t *>(pixels.data());
        rgb.rowBytes = expected.width() * 3 * sizeof(uint16_t);
        avif_check(avifImageYUVToRGB(image, &rgb));
        result.rgb.resize(pixels.size());
        std::transform(pixels.begin(), pixels.end(), result.rgb.begin(),
                       [](uint16_t p) { return p / 65535.f; });
    } else if (kind == ExportKind::Jxl) {
        std::unique_ptr<JxlDecoder, decltype(&JxlDecoderDestroy)> decoder(JxlDecoderCreate(nullptr),
                                                                          JxlDecoderDestroy);
        std::unique_ptr<void, decltype(&JxlThreadParallelRunnerDestroy)> runner(
            JxlThreadParallelRunnerCreate(nullptr, threads()), JxlThreadParallelRunnerDestroy);
        if (!decoder || !runner)
            throw std::bad_alloc();
        jxl_check(JxlDecoderSetParallelRunner(decoder.get(), JxlThreadParallelRunner, runner.get()));
        jxl_check(JxlDecoderSubscribeEvents(decoder.get(), JXL_DEC_BASIC_INFO | JXL_DEC_COLOR_ENCODING |
                                                               JXL_DEC_FULL_IMAGE));
        jxl_check(JxlDecoderSetInput(decoder.get(), reinterpret_cast<const uint8_t *>(bytes.constData()),
                                     bytes.size()));
        JxlDecoderCloseInput(decoder.get());
        const JxlPixelFormat format{3, JXL_TYPE_FLOAT, JXL_NATIVE_ENDIAN, 0};
        bool complete = false;
        for (;;) {
            check_cancelled(cancel);
            const auto status = JxlDecoderProcessInput(decoder.get());
            if (status == JXL_DEC_BASIC_INFO) {
                JxlBasicInfo info;
                jxl_check(JxlDecoderGetBasicInfo(decoder.get(), &info));
                result.size = QSize(info.xsize, info.ysize);
                result.depth = info.bits_per_sample;
                if (result.size != expected || info.bits_per_sample != 16 || info.exponent_bits_per_sample ||
                    info.orientation != JXL_ORIENT_IDENTITY || info.num_color_channels != 3 ||
                    info.num_extra_channels || info.have_animation)
                    throw std::runtime_error("JPEG XL dimensions/depth verification failed");
            } else if (status == JXL_DEC_COLOR_ENCODING) {
                JxlColorEncoding color{};
                jxl_check(JxlDecoderGetColorAsEncodedProfile(decoder.get(), JXL_COLOR_PROFILE_TARGET_ORIGINAL,
                                                             &color));
                result.hdr = color.transfer_function == JXL_TRANSFER_FUNCTION_PQ;
                const auto wanted = jxl_color(result.hdr);
                if (color.color_space != wanted.color_space || color.white_point != wanted.white_point ||
                    color.primaries != wanted.primaries ||
                    color.transfer_function != wanted.transfer_function)
                    throw std::runtime_error("JPEG XL color verification failed");
                jxl_check(JxlDecoderSetPreferredColorProfile(decoder.get(), &wanted));
            } else if (status == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
                size_t size = 0;
                jxl_check(JxlDecoderImageOutBufferSize(decoder.get(), &format, &size));
                if (size != std::size_t(expected.width()) * expected.height() * 3 * sizeof(float))
                    throw std::runtime_error("JPEG XL output dimensions differ");
                result.rgb.resize(size / sizeof(float));
                jxl_check(JxlDecoderSetImageOutBuffer(decoder.get(), &format, result.rgb.data(), size));
            } else if (status == JXL_DEC_FULL_IMAGE) {
                complete = true;
            } else if (status == JXL_DEC_SUCCESS && complete) {
                break;
            } else {
                throw std::runtime_error("JPEG XL pixel verification failed");
            }
        }
    } else {
        throw std::invalid_argument("Unknown modern export format");
    }
    check_cancelled(cancel);
    if (!std::all_of(result.rgb.begin(), result.rgb.end(), [](float p) { return std::isfinite(p); }))
        throw std::runtime_error("Export decoded to non-finite pixels");
    return result;
}
void write_modern_export(const QString &path, const Image &image, ExportKind kind,
                         const ExportSettings &settings, const CancelCheck &cancel,
                         const ExportMetadata &metadata, float rolloff_peak_nits) {
    validate_export_settings(settings);
    const float peak_ratio = settings.hdr ? rolloff_peak_nits / settings.reference_white : float(rolloff_peak_nits > 0);
    if (image.pixels.size() != pixel_count(image.width, image.height))
        throw std::invalid_argument("Export image dimensions differ");
    const ExportMetadata emptyMetadata;
    const auto &capture = settings.keep_original_metadata ? metadata : emptyMetadata;
    check_cancelled(cancel);
    if (!supports_hdr_sdr(kind))
        throw std::invalid_argument("Unknown modern export format");
    std::vector<uint16_t> pixels;
    if (kind == ExportKind::Heic) {
        encode_heic(path, image, settings, capture, cancel, peak_ratio);
    } else {
        const int depth = kind == ExportKind::Avif ? 10 : 16;
        pixels.resize(image.pixels.size() * 3);
        render_export_rows(image.pixels.data(), image.width, pixels.data(), size_t(image.width) * 3,
                           image.width, image.height, settings, depth, peak_ratio, cancel);
        if (kind == ExportKind::Avif)
            encode_avif(path, image, settings, pixels, capture);
        else
            encode_jxl(path, image, settings, pixels, cancel, capture);
    }
    check_cancelled(cancel);
    const QSize expected(image.width, image.height);
    const auto decoded = kind == ExportKind::Heic
                             ? decode_heic(read_bytes(path), expected, cancel, false, &capture)
                             : read_modern_export(path, kind, expected, cancel);
    if (decoded.hdr != settings.hdr)
        throw std::runtime_error("Export dynamic range metadata differs");
    if (decoded.sampling != export_sampling(kind, settings))
        throw std::runtime_error("Export chroma sampling differs from the selected mode");
    if (kind != ExportKind::Heic)
        verify_export_metadata(path, capture, cancel);
    if (kind == ExportKind::Jxl && settings.quality == 100) {
        for (std::size_t i = 0; i < pixels.size(); ++i)
            if (std::abs(decoded.rgb[i] * 65535.f - pixels[i]) > .1f)
                throw std::runtime_error("Lossless JPEG XL pixel verification failed");
    }
}
}

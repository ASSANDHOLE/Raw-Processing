#include "rawdev/raw.hpp"
#include "classical_demosaic.hpp"
#ifdef __APPLE__
#include "platform/macos/apple_raw.hpp"
#endif
#ifdef RAWDEV_HAS_RAWNIND
#include "rawnind.hpp"
#endif
#include "rawdev/editor.hpp"
#include <opencv2/core.hpp>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <libraw/libraw.h>
#include <librtprocess.h>
#include <memory>
#include <stdexcept>

namespace rawdev {
#ifdef RAWDEV_HAS_JXL_DNG
std::vector<std::array<uint16_t, 3>> read_linear_jxl(const std::filesystem::path &, const tiff_ifd_t &,
                                                    const libraw_data_t &, bool little);
#endif
namespace {
class SignedDecoder : public LibRaw {
  public:
    using LibRaw::adjust_bl;
    using LibRaw::subtract_black_internal;
#ifdef _WIN32
    const tiff_ifd_t &linear_ifd() const {
        const auto &meta = libraw_internal_data;
        for (unsigned i = 0; i < std::min<unsigned>(meta.identify_data.tiff_nifds, LIBRAW_IFD_MAXCOUNT); ++i) {
            const auto &dir = tiff_ifd[i];
            if (dir.comp == 52546 && dir.phint == 34892 && dir.samples == 3 &&
                dir.offset == meta.unpacker_data.data_offset &&
                dir.t_width == imgdata.sizes.raw_width && dir.t_height == imgdata.sizes.raw_height)
                return dir;
        }
        throw std::runtime_error("Missing full-resolution JPEG XL LinearRaw directory");
    }
#endif
};
void check(int error, const char *stage) {
    if (error != LIBRAW_SUCCESS)
        throw std::runtime_error(std::string(stage) + ": " + libraw_strerror(error));
}
void open(LibRaw &raw, const std::filesystem::path &path) {
    raw.imgdata.rawparams.max_raw_memory_mb = 2048;
    check(raw.open_file(path.c_str()), "Open RAW");
}
std::string utf8(const std::filesystem::path &path) {
    const auto text = path.u8string();
    return {text.begin(), text.end()};
}
#ifdef _WIN32
// Work in camera samples until the float conversion. The LibRaw display
// bitmap path would clip colors and highlights to the output gamut.
void decode_full_color(SignedDecoder &raw, RawFrame &frame, const std::filesystem::path &path, bool four) {
    auto &d = raw.imgdata;
    auto &color = d.color;
    const int channels = four ? 4 : 3;
    std::vector<std::array<uint16_t, 3>> tiles;
    const auto &unpacker = raw.get_internal_data_pointer()->unpacker_data;
    if (!four && unpacker.tiff_compress == 52546) {
#ifdef RAWDEV_HAS_JXL_DNG
        tiles = read_linear_jxl(path, raw.linear_ifd(), d, unpacker.order == 0x4949);
        frame.metadata["decoder"] = "LibRaw metadata + libjxl LinearRaw";
#else
        throw std::runtime_error("This build requires libjxl for JPEG XL DNG");
#endif
    } else {
        check(raw.unpack(), "Unpack full-resolution RAW");
        if (four) {
            d.params.user_flip = 0;
            d.params.output_color = 0;
            d.params.no_auto_scale = 1;
            d.params.no_auto_bright = 1;
            d.params.adjust_maximum_thr = 0;
            d.params.user_qual = 1;
            check(raw.dcraw_process(), "Four-color VNG reconstruction");
        } else {
            if (!d.rawdata.color3_image && !d.rawdata.color4_image)
                throw std::runtime_error("No full-resolution linear RGB sensor samples");
            check(raw.raw2image(), "Extract linear RAW");
            check(raw.subtract_black(), "Subtract linear RAW black levels");
        }
        if (!d.image || d.idata.colors != channels || d.sizes.iwidth != frame.width || d.sizes.iheight != frame.height)
            throw std::runtime_error("Unexpected full-color sensor dimensions");
    }
    if (!color.maximum || color.maximum > 65535)
        throw std::runtime_error("Invalid full-color sensor white");
    bool asShot = !color.as_shot_wb_applied;
    for (int c = 0; c < channels; ++c)
        asShot &= std::isfinite(color.cam_mul[c]) && color.cam_mul[c] > 0;
    const auto *neutral = asShot ? color.cam_mul : color.pre_mul;
    std::array<float, 4> gains{};
    for (int c = 0; c < channels; ++c) {
        gains[c] = color.as_shot_wb_applied ? 1.f : neutral[c] / neutral[1];
        if (!(gains[c] > 0) || !std::isfinite(gains[c]))
            throw std::runtime_error("Invalid full-color white balance");
    }
    float matrix[3][4]{};
    for (int r = 0; r < 3; ++r) {
        float magnitude = 0;
        for (int c = 0; c < channels; ++c) {
            magnitude += std::abs(color.rgb_cam[r][c]);
            matrix[r][c] = color.rgb_cam[r][c] * gains[c] / float(color.maximum);
        }
        if (!(magnitude > .001f) || !std::isfinite(magnitude))
            throw std::runtime_error("Missing full-color camera matrix");
    }
    auto rgb = std::make_shared<Image>(frame.width, frame.height);
    for (size_t i = 0; i < rgb->pixels.size(); ++i) {
        const auto *input = tiles.empty() ? d.image[i] : tiles[i].data();
        Rgb pixel{};
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < channels; ++c)
                pixel[r] += matrix[r][c] * input[c];
        rgb->pixels[i] = srgb_to_rec2020(pixel);
    }
    validate_finite(*rgb);
    frame.layout = RawLayout::Linear;
    frame.linear = std::move(rgb);
    frame.camera_to_srgb = {{{1,0,0},{0,1,0},{0,0,1}}};
    auto &m = frame.metadata;
    m["raw_layout"] = "linear";
    m["raw_source_type"] = four ? "Four-color RAW" : "Linear DNG";
    m["camera_to_linear_srgb"] = frame.camera_to_srgb;
    m["camera_profile"] = "LibRaw camera matrix to linear Rec.2020";
    m["white_balance_source"] = color.as_shot_wb_applied ? "Already balanced" : asShot ? "as-shot" : "daylight";
    // The editor adjusts these already-balanced pixels in linear sRGB.
    // Keep the decoder's sensor gains separate from the editor's WB basis.
    m["decoder_white_balance_gains"] = gains;
    m["sensor_clipping"] = "Full-color input, no sensor clipping mask";
    m["black_handling"] = tiles.empty() ? "LibRaw black subtraction" : "LinearRaw zero black";
}
#endif
}
nlohmann::json inspect_pixel_shift_source(const std::filesystem::path &path) {
    // LibRaw's state exceeds the default Cocoa worker-thread stack on some builds.
    auto storage = std::make_unique<LibRaw>();
    auto &raw = *storage;
    open(raw, path);
    const auto &d = raw.imgdata;
    return {{"camera_make", d.idata.make},
            {"camera_model", d.idata.model},
            {"body_serial", d.shootinginfo.BodySerial},
            {"group", d.makernotes.sony.PixelShiftGroupID},
            {"prefix", d.makernotes.sony.PixelShiftGroupPrefix},
            {"count", int(static_cast<unsigned char>(d.makernotes.sony.nShotsInPixelShiftGroup))},
            {"index", int(static_cast<unsigned char>(d.makernotes.sony.numInPixelShiftGroup))}};
}
RawFrame decode(const std::filesystem::path &path, bool preserve_signed_black) {
    auto storage = std::make_unique<SignedDecoder>();
    auto &raw = *storage;
    open(raw, path);
    auto &d = raw.imgdata;
    // LibRaw can identify JPEG XL DNGs even when unpack() has no DNG SDK.
    // Classify from the RAW header, never the path or the embedded preview.
    const bool linearDng = d.idata.dng_version && !d.idata.filters && d.idata.colors == 3;
    const bool fourColor = d.idata.filters > 1000 && d.idata.colors == 4;
    const bool xtrans = d.idata.filters == 9;
    const bool systemRaw = linearDng || fourColor;
    if (preserve_signed_black && (systemRaw || xtrans))
        throw std::runtime_error("Pixel shift requires Bayer sensor data");
    if (!systemRaw) {
        check(raw.unpack(), "Unpack RAW");
        if (d.idata.colors != 3 || (!xtrans && d.idata.filters <= 1000) ||
            !d.rawdata.raw_image || d.color.as_shot_wb_applied)
            throw std::runtime_error("Unsupported RAW sensor layout. Use a full-size Bayer or X-Trans capture.");
    }
    RawFrame frame;
    frame.width = d.sizes.width;
    frame.height = d.sizes.height;
    if (frame.width < 64 || frame.height < 64)
        throw std::runtime_error("Image is too small for the selected demosaicers");
    pixel_count(frame.width, frame.height);
    auto &color = d.color;
    std::array<unsigned, 4> black_channels{};
    for (int c = 0; c < 4; ++c)
        black_channels[c] = color.cblack[c];
    libraw_decoder_info_t decoder{};
    check(raw.get_decoder_info(&decoder), "Identify decoder");
    frame.metadata = {
        {"source", utf8(std::filesystem::absolute(path))},
        {"libraw_version", LibRaw::version()},
        {"camera_make", d.idata.make},
        {"camera_model", d.idata.model},
        {"decoder", decoder.decoder_name ? decoder.decoder_name : "unknown"},
        {"raw_width", d.sizes.raw_width},
        {"raw_height", d.sizes.raw_height},
        {"width", frame.width},
        {"height", frame.height},
        {"top_margin", d.sizes.top_margin},
        {"left_margin", d.sizes.left_margin},
        {"orientation_libraw", d.sizes.flip},
        {"orientation_applied", false},
        {"raw_bits_per_sample", color.raw_bps},
        {"sony_raw_file_type", d.makernotes.sony.SonyRawFileType},
        {"sony_raw_file_type_legacy", d.makernotes.sony.RAWFileType},
        {"pixel_shift_group",
         {{"group", d.makernotes.sony.PixelShiftGroupID},
          {"prefix", d.makernotes.sony.PixelShiftGroupPrefix},
          {"count", int(static_cast<unsigned char>(d.makernotes.sony.nShotsInPixelShiftGroup))},
          {"index", int(static_cast<unsigned char>(d.makernotes.sony.numInPixelShiftGroup))}}},
        {"black_common_before_subtraction", color.black},
        {"black_channel_offsets", black_channels},
        {"white_before_subtraction", color.maximum},
        {"iso", d.other.iso_speed},
        {"shutter_seconds", d.other.shutter},
        {"aperture", d.other.aperture},
        {"focal_length_mm", d.other.focal_len},
        {"lens_make", d.lens.LensMake},
        {"lens_model", d.lens.Lens},
        {"focal_length_35mm", d.lens.FocalLengthIn35mmFormat},
        {"working_space", "Linear Rec.2020 / D65"},
        {"transfer_function", "linear"},
        {"reference_white", "relative; green-channel normalized sensor white = 1 before camera conversion"},
        {"sensor_clipping",
         "Lost sensor samples cannot be restored; optional highlight inpainting estimates color"},
        {"black_handling", "LibRaw raw2image + subtract_black; negative sensor noise is floored at black"}};

    frame.embedded_lens = read_embedded_lens(path);
    frame.metadata["embedded_lens"] = frame.embedded_lens;

    if (systemRaw) {
#ifdef __APPLE__
        const bool apple = linearDng && std::string_view(d.idata.make) == "Apple";
        decode_apple_raw(path, frame, fourColor ? "Four-color RAW" : apple ? "Apple ProRAW" : "Linear DNG");
        return frame;
#elif defined(_WIN32)
        decode_full_color(raw, frame, path, fourColor);
        return frame;
#else
        throw std::runtime_error("This build has no decoder for linear DNG or four-color RAW.");
#endif
    }
    frame.layout = xtrans ? RawLayout::XTrans : RawLayout::Bayer;
    frame.metadata["raw_layout"] = xtrans ? "xtrans" : "bayer";
    if (xtrans) {
        if (frame.width < 128 || frame.height < 128)
            throw std::runtime_error("X-Trans image too small for Markesteijn reconstruction");
        // Validate the repeating 6x6 arrangement before using the LUT as array indices.
        for (int y = 0; y < 6; ++y)
            for (int x = 0; x < 6; ++x) {
                const unsigned c = raw.COLOR(y, x);
                if (c >= 3)
                    throw std::runtime_error("Invalid X-Trans color channel");
                frame.xtrans[y][x] = c;
            }
        frame.metadata["cfa"] = frame.xtrans;
    }

    // Delegate active-area extraction, CFA phase and per-channel/repeating black
    // handling to LibRaw. Its integer output here is still sensor data, NOT an
    // RGB image after white balance, gamma, tone mapping or highlight clipping.
    check(raw.raw2image(), "Extract active sensor area");
    if (preserve_signed_black) {
        // Use the decoder's exact adjusted channel/repeating black levels, but
        // retain signed sensor noise before its integer subtraction floors it.
        raw.adjust_bl();
        frame.mosaic.resize(pixel_count(frame.width, frame.height));
        for (int y = 0; y < frame.height; ++y)
            for (int x = 0; x < frame.width; ++x) {
                const auto i = std::size_t(y) * frame.width + x;
                const auto c = raw.COLOR(y, x);
                double black = color.cblack[c];
                if (color.cblack[4] && color.cblack[5])
                    black += color.cblack[6 + (y % color.cblack[4]) * color.cblack[5] + x % color.cblack[5]];
                frame.mosaic[i] = float(double(d.image[i][c]) - black);
            }
        check(raw.subtract_black_internal(), "Normalize sensor white after signed black subtraction");
        frame.metadata["black_handling"] =
            "LibRaw adjusted black levels; signed sensor noise retained";
    } else {
        check(raw.subtract_black(), "Subtract sensor black levels");
    }
    if (d.sizes.iwidth != frame.width || d.sizes.iheight != frame.height)
        throw std::runtime_error("Unexpected sensor geometry after extraction");
    if (!color.maximum || color.maximum > 65535)
        throw std::runtime_error("Invalid normalized sensor white level");

    std::array<float, 4> wb{};
    bool as_shot = true;
    for (int c = 0; c < 3; ++c)
        as_shot &= std::isfinite(color.cam_mul[c]) && color.cam_mul[c] > 0;
    for (int c = 0; c < 4; ++c)
        wb[c] = as_shot ? color.cam_mul[c] : color.pre_mul[c];
    if (!(wb[3] > 0))
        wb[3] = wb[1];
    const float green = wb[1];
    for (auto &value : wb) {
        if (!std::isfinite(value) || value <= 0 || !std::isfinite(green) || green <= 0)
            throw std::runtime_error("Invalid white balance metadata");
        value /= green;
    }
    frame.metadata["white_balance_source"] = as_shot ? "as-shot" : "LibRaw daylight fallback";
    frame.metadata["white_balance_multipliers_green_reference"] = wb;
    std::array<float, 3> daylight{};
    for (int c = 0; c < 3; ++c)
        daylight[c] = color.pre_mul[c] / color.pre_mul[1];
    frame.metadata["daylight_white_balance_green_reference"] = daylight;
    frame.metadata["white_after_black_subtraction"] = color.maximum;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            frame.camera_to_srgb[r][c] = color.rgb_cam[r][c];
    const auto &m = frame.camera_to_srgb;
    const double determinant = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
                               m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                               m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-6)
        throw std::runtime_error("No usable camera-to-linear-sRGB matrix");
    frame.metadata["camera_to_linear_srgb"] = frame.camera_to_srgb;
    frame.metadata["camera_profile"] = "LibRaw matrix fallback, not dual-illuminant DCP/ICC";
    if (!xtrans) {
        std::array<int, 3> cfa_counts{};
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 2; ++x) {
                unsigned c = raw.COLOR(y, x);
                if (c > 3)
                    throw std::runtime_error("Invalid CFA channel");
                frame.cfa[y][x] = c == 3 ? 1 : c;
                ++cfa_counts[frame.cfa[y][x]];
            }
        if (cfa_counts != std::array<int, 3>{1, 2, 1} || frame.cfa[0][0] == frame.cfa[0][1] ||
            frame.cfa[0][0] == frame.cfa[1][0])
            throw std::runtime_error("Unsupported Bayer pattern");
        frame.metadata["cfa"] = {{frame.cfa[0][0], frame.cfa[0][1]}, {frame.cfa[1][0], frame.cfa[1][1]}};
    }
    frame.mosaic.resize(pixel_count(frame.width, frame.height));
    frame.reconstruction_scale = *std::max_element(wb.begin(), wb.end());
    std::size_t at_white = 0;
    for (int y = 0; y < frame.height; ++y)
        for (int x = 0; x < frame.width; ++x) {
            const auto i = static_cast<std::size_t>(y) * frame.width + x;
            const auto c = raw.COLOR(y, x);
            const float sample = preserve_signed_black ? frame.mosaic[i] : d.image[i][c];
            at_white += sample >= color.maximum;
            const float balanced = sample / color.maximum * wb[c];
            frame.mosaic[i] = balanced;
            frame.reconstruction_scale = std::max(frame.reconstruction_scale, balanced);
        }
    for (auto &sample : frame.mosaic)
        sample *= 65535.0f / frame.reconstruction_scale;
    for (int c = 0; c < 3; ++c)
        frame.sensor_clip[c] = wb[c] * 65535.0f / frame.reconstruction_scale;
    if (!xtrans) {
        std::array<float, 4> phase_white{};
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 2; ++x)
                phase_white[2*y+x] = wb[raw.COLOR(y, x)] * 65535.f / frame.reconstruction_scale;
        frame.metadata["sensor_white_by_phase"] = phase_white;
    }
    frame.metadata["samples_at_or_above_sensor_white"] = at_white;
    frame.metadata["demosaic_global_scale_restored_afterward"] = frame.reconstruction_scale;
    return frame;
}

std::span<const Demosaicer> demosaicers(RawLayout layout) {
    static constexpr Demosaicer fuji[]{
        {"markesteijn3", "Markesteijn · 3 passes", "Detailed X-Trans reconstruction."},
        {"markesteijn1", "Markesteijn · 1 pass", "Faster directional X-Trans reconstruction."},
        {"xtransfast", "X-Trans · Fast", "Fast interpolation for comparison."},
    };
    static constexpr Demosaicer linear[]{{"linear", "Linear RGB", "Decoded at full resolution."}};
    if (layout == RawLayout::XTrans)
        return fuji;
    if (layout == RawLayout::Linear)
        return linear;
    static constexpr Demosaicer choices[]{
        {"amaze", "AMaZE", "Fine detail. Repeating patterns can still produce false color."},
        {"rcd", "RCD", "Ratio-corrected interpolation. A useful detailed alternative to AMaZE."},
        {"lmmse", "LMMSE", "Noise-tolerant reconstruction; may soften fine texture."},
        {"dcb", "DCB",
         "Different detail and false-color decisions. Correction passes and enhanced color are adjustable."},
        {"igv", "IGV", "Useful for noisy detail and color artifacts; compare fine texture for smoothing."},
        {"vng4", "VNG4", "Softer directional alternative. Useful when sharper methods create maze patterns."},
        {"ahd", "AHD",
         "Adaptive homogeneity baseline. Can choose different edges but also create artifacts."},
        {"hphd", "HPHD", "High-pass homogeneity baseline with different edge decisions."},
        {"ddfapd", "DDFAPD / Menon",
         "Directional filtering with posterior decision and refinement. Retains signed linear values."},
        {"mhc", "MHC",
         "Fast fixed linear filters. Predictable baseline, less adaptive on complex textures."},
#ifdef RAWDEV_HAS_RAWNIND
        {"rawnind", "RawNIND Bayer", "Joint GPU denoising and demosaicing. Set strength in the RAW denoising adjustment."},
#endif
    };
    return choices;
}
bool algorithm_valid(std::string_view algorithm, RawLayout layout) {
    const auto list = demosaicers(layout);
    return std::any_of(list.begin(), list.end(),
                       [&](const auto &choice) { return algorithm == choice.id; });
}
void validate_raw_detail(const RawDetail &s) {
    if (!std::isfinite(s.mosaic_strength) || s.mosaic_strength < 0 || s.mosaic_strength > 1 ||
        !std::isfinite(s.rawnind_strength) || s.rawnind_strength < 0 || s.rawnind_strength > 1 ||
        !std::isfinite(s.rawnind_color) || s.rawnind_color < 0 || s.rawnind_color > 1 ||
        s.dcb_iterations < 0 || s.dcb_iterations > 5 || s.lmmse_iterations < 0 || s.lmmse_iterations > 6)
        throw std::invalid_argument("Invalid Bayer cleanup or demosaic refinement settings");
}

std::array<float, 4> prepared_phase_whites(const RawFrame &frame) {
    if (frame.layout != RawLayout::Bayer)
        throw std::invalid_argument("Bayer phases unavailable for this RAW layout");
    std::array<float, 4> whites{};
    if (frame.metadata.contains("sensor_white_by_phase"))
        whites = frame.metadata.at("sensor_white_by_phase").get<decltype(whites)>();
    for (int k = 0; k < 4; ++k) {
        const auto c = frame.cfa[k / 2][k % 2];
        if (c > 2)
            throw std::invalid_argument("Invalid Bayer phase");
        if (!(whites[k] > 0))
            whites[k] = frame.sensor_clip[c];
        if (!std::isfinite(whites[k]) || whites[k] <= 0)
            throw std::invalid_argument("Invalid Bayer phase white level");
    }
    return whites;
}

// Estimate noise separately on the four Bayer phases. The mixed second difference
// cancels ramps. Normalizing by signal plus a shadow floor approximates shot/read noise.
CfaVariance estimate_cfa_variance(const RawFrame &source, const std::function<bool()> &cancel) {
    const int w = source.width, h = source.height;
    CfaVariance variance{};
    const auto whites = prepared_phase_whites(source);
    const int stride = 2 * std::max(1, std::max(w, h) / 256);
    for (int row = 0; row < 2; ++row) {
        for (int col = 0; col < 2; ++col) {
            const float clip = whites[2 * row + col];
            std::vector<float> deviations;
            for (int y = row; y + 2 < h; y += stride) {
                check_cancelled(cancel);
                for (int x = col; x + 2 < w; x += stride) {
                    const auto *p = &source.mosaic[size_t(y) * w + x];
                    const float a = p[0], b = p[2], c = p[2 * w], d = p[2 * w + 2];
                    if (std::max({a, b, c, d}) >= .98f * clip)
                        continue;
                    const float signal = std::max(0.f, (a + b + c + d) * .25f) + .004f * clip;
                    deviations.push_back(std::abs(a - b - c + d) / (2.f * std::sqrt(signal)));
                }
            }
            if (!deviations.empty()) {
                auto mid = deviations.begin() + deviations.size() / 2;
                std::nth_element(deviations.begin(), mid, deviations.end());
                const float sigma = std::min(*mid / .67449f, .035f * std::sqrt(clip));
                variance[row][col] = sigma * sigma;
            }
        }
    }
    return variance;
}
namespace {
void clean_mosaic(const RawFrame &source, RawFrame &out, float amount, const CfaVariance &variance, const CancelCheck &cancel) {
    const int w = source.width, h = source.height;
    const auto whites = prepared_phase_whites(source);
    cv::parallel_for_(cv::Range(2, h - 2), [&](const cv::Range &rows) {
        for (int y = rows.start; y < rows.end; ++y) {
            check_cancelled(cancel);
            for (int x = 2; x < w - 2; ++x) {
                const auto i = size_t(y) * w + x;
                const auto *p = &source.mosaic[i];
                const float clip = whites[2 * (y & 1) + (x & 1)];
                const float v = 4.f * variance[y & 1][x & 1] * (std::max(0.f, *p) + .004f * clip);
                if (*p >= .98f * clip || v <= 1e-12f)
                    continue;
                float sum = 0, weights = 1;
                for (int dy : {-2, 0, 2})
                    for (int dx : {-2, 0, 2}) {
                        if (!dx && !dy)
                            continue;
                        const float other = p[dy * w + dx], delta = other - *p;
                        if (other >= .98f * clip || delta * delta >= 9.f * v)
                            continue;
                        const float weight = (dx && dy ? .5f : 1.f) * std::exp(-.5f * delta * delta / v);
                        sum += weight * delta;
                        weights += weight;
                    }
                out.mosaic[i] = *p + amount * sum / weights;
            }
        }
    });
}

// A saturated Bayer tile has no color measurement left. White balance turns the
// three sensor ceilings into unequal RGB values, often magenta under bright lamps.
// Estimate a local chromaticity only in connected highlights containing a blown
// core. Isolated single-channel clipping stays with librtprocess.
void repair_clipped_lights(const RawFrame &frame, std::array<std::vector<float>, 3> &planes,
                           bool neutral, const CancelCheck &cancel) {
    if (frame.layout != RawLayout::Bayer)
        return;
    const int width = frame.width, height = frame.height;
    const int cols = width / 2, rows = height / 2;
    const auto white = prepared_phase_whites(frame);
    std::vector<unsigned char> flags(size_t(cols) * rows);
    enum : unsigned char { bright = 1, core = 2, visited = 4 };
    auto cell = [&](int x, int y) {
        const auto *p = frame.mosaic.data() + (size_t(2 * y) * width + 2 * x);
        return std::array<float, 4>{p[0] / white[0], p[1] / white[1],
                                    p[width] / white[2], p[width+1] / white[3]};
    };
    for (int y = 0; y < rows; ++y) {
        check_cancelled(cancel);
        for (int x = 0; x < cols; ++x) {
            const auto v = cell(x, y);
            if (*std::max_element(v.begin(), v.end()) >= .93f)
                flags[y*cols+x] = *std::min_element(v.begin(), v.end()) >= .97f ? core : bright;
        }
    }
    std::vector<int> connected;
    std::array<std::vector<float>,2> colors;
    const float ceiling = *std::max_element(frame.sensor_clip.begin(),frame.sensor_clip.end());
    for (int seed = 0; seed < int(flags.size()); ++seed) {
        if (flags[seed] != core)
            continue;
        connected.assign(1, seed);
        flags[seed] |= visited;
        for (auto &samples : colors)
            samples.clear();
        for (size_t k = 0; k < connected.size(); ++k) {
            if ((k & 4095) == 0)
                check_cancelled(cancel);
            const int i = connected[k], x = i % cols, y = i / cols;
            for (int v = std::max(0,y-1); v <= std::min(rows-1,y+1); ++v)
                for (int u = std::max(0,x-1); u <= std::min(cols-1,x+1); ++u) {
                    auto &flag = flags[v*cols+u];
                    if (flag & visited)
                        continue;
                    if (flag) {
                        connected.push_back(v*cols+u);
                        flag |= visited;
                        continue;
                    }
                    if (neutral || colors[0].size() >= 4096)
                        continue;
                    const auto samples = cell(u,v);
                    Rgb rgb{};
                    for (int phase=0; phase<4; ++phase) {
                        const int c = frame.cfa[phase/2][phase%2];
                        rgb[c] += samples[phase] * white[phase] * (c == 1 ? .5f : 1.f);
                    }
                    if (rgb[1] < .075f * frame.sensor_clip[1] ||
                        *std::min_element(rgb.begin(),rgb.end()) < .25f * rgb[1] ||
                        *std::max_element(rgb.begin(),rgb.end()) > 3.f * rgb[1])
                        continue;
                    colors[0].push_back(rgb[0]/rgb[1]);
                    colors[1].push_back(rgb[2]/rgb[1]);
                }
        }
        // In the absence of donors, use neutral camera white. Limit the tint
        // contribution from very steep edges and neighboring colored objects.
        const auto ratio = [](std::vector<float> &values) {
            if (values.size() < 6)
                return 1.f;
            auto mid = values.begin() + values.size()/2;
            std::nth_element(values.begin(),mid,values.end());
            // Sampling a high-contrast edge at different Bayer sites biases
            // ratios. Fade uncertain color toward white in the lost core.
            return std::lerp(1.f, std::clamp(*mid,.65f,1.45f), .32f);
        };
        const Rgb tint{ratio(colors[0]), 1, ratio(colors[1])};
        const auto clippedCount = connected.size();
        for (size_t k = 0; k < clippedCount; ++k) {
            const auto x = connected[k] % cols, y = connected[k] / cols;
            for (int v = std::max(0,y-1); v <= std::min(rows-1,y+1); ++v)
                for (int u = std::max(0,x-1); u <= std::min(cols-1,x+1); ++u)
                    if (!flags[v*cols+u]) {
                        connected.push_back(v*cols+u);
                        flags[v*cols+u] = visited;
                    }
        }
        size_t done = 0;
        for (int tile : connected) {
            if ((done++ & 4095) == 0) check_cancelled(cancel);
            const int tx = 2*(tile%cols), ty = 2*(tile/cols);
            for (int y=ty; y<ty+2; ++y)
                for (int x=tx; x<tx+2; ++x) {
                    const size_t i = size_t(y)*width+x;
                    const float r = planes[0][i], g = planes[1][i], b = planes[2][i];
                    const float hi = std::max(r,b);
                    const float threshold = std::clamp((g / frame.sensor_clip[1] - .66f) / .27f,0.f,1.f);
                    const float fringe = std::clamp((std::min(r,b) - g * 1.12f) /
                                                   (frame.sensor_clip[1] * .22f), 0.f, 1.f);
                    const float plausible = std::clamp((std::min(r,b) / frame.sensor_clip[1] - .2f) / .5f, 0.f, 1.f);
                    float mix = std::max(threshold * plausible, fringe * std::clamp((hi / ceiling - .22f) / .45f,0.f,1.f));
                    if (flags[tile] & core)
                        mix = 1;
                    if (mix == 0)
                        continue;
                    // Preserve the HDR peak and any recovered intensity variation.
                    const float peak = ((flags[tile] & core) ? ceiling : std::max({r,g,b})) /
                                       std::max({tint[0],tint[1],tint[2]});
                    for (int c=0; c<3; ++c)
                        planes[c][i] = std::lerp(planes[c][i], peak*tint[c], mix);
                }
        }
    }
}

Image finish_camera(const RawFrame &frame, HighlightMode highlights,
                    std::array<std::vector<float>, 3> &planes, std::array<std::vector<float *>, 3> &rows,
                    const CancelCheck &cancel) {
    if (highlights != HighlightMode::None) {
        std::array<float, 3> maxima{};
        bool near_clipping = false;
        for (int c = 0; c < 3; ++c) {
            if (!std::isfinite(frame.sensor_clip[c]) || frame.sensor_clip[c] <= 0)
                throw std::invalid_argument("Invalid highlight clipping threshold");
            maxima[c] = *std::max_element(planes[c].begin(), planes[c].end());
            near_clipping |= maxima[c] >= frame.sensor_clip[c] * 0.95f;
        }
        // The upstream routine derives thresholds from maxima. Do not run it on
        // an entirely unexposed/unclipped image or with a zero channel maximum.
        if (near_clipping && *std::min_element(maxima.begin(), maxima.end()) > 1e-6f) {
            if (highlights == HighlightMode::Inpaint) {
                const auto error = HLRecovery_inpaint(frame.width, frame.height, rows[0].data(), rows[1].data(), rows[2].data(),
                                   maxima.data(), frame.sensor_clip.data(), [](double) { return false; });
                if (error != RP_NO_ERROR)
                    throw std::runtime_error("Highlight inpainting failed");
            }
            repair_clipped_lights(frame, planes, highlights == HighlightMode::WhiteCeiling, cancel);
        }
    }
    Image output(frame.width, frame.height);
    const float scale = frame.reconstruction_scale / 65535.0f;
    const float ceiling = *std::max_element(frame.sensor_clip.begin(),frame.sensor_clip.end()) * scale;
    for (std::size_t i = 0; i < output.pixels.size(); ++i) {
        Rgb camera{planes[0][i] * scale, planes[1][i] * scale, planes[2][i] * scale};
        auto rgb = srgb_to_rec2020(transform(frame.camera_to_srgb, camera));
        if (highlights == HighlightMode::WhiteCeiling) {
            // Also cover small emitters between Bayer cells and X-Trans highlights.
            const float saturation = std::min({planes[0][i]/frame.sensor_clip[0],
                                               planes[1][i]/frame.sensor_clip[1],
                                               planes[2][i]/frame.sensor_clip[2]});
            const float t = std::clamp((saturation - .86f) / .11f, 0.f, 1.f);
            if (t > 0)
                for (auto &channel : rgb)
                    channel = std::lerp(channel, ceiling, t*t*(3-2*t));
        }
        output.pixels[i] = rgb;
    }
    return output;
}
Image reconstruct_prepared(const RawFrame &frame, std::string_view algorithm, HighlightMode highlights,
                           const RawDetail &detail, [[maybe_unused]] const CancelCheck &cancel,
                           [[maybe_unused]] std::shared_ptr<const RawNindBasis> *cache) {
    if (!algorithm_valid(algorithm, frame.layout))
        throw std::invalid_argument("Incompatible demosaicing algorithm: " + std::string(algorithm));
    const auto count = pixel_count(frame.width, frame.height);
    if (frame.mosaic.size() != count || frame.width < 64 || frame.height < 64)
        throw std::invalid_argument("Invalid sensor buffer");
    std::vector<const float *> raw_rows(frame.height);
    std::array<std::vector<float>, 3> planes;
    std::array<std::vector<float *>, 3> rows;
    for (int c = 0; c < 3; ++c) {
        planes[c].resize(count);
        rows[c].resize(frame.height);
        for (int y = 0; y < frame.height; ++y)
            rows[c][y] = planes[c].data() + static_cast<std::size_t>(y) * frame.width;
    }
    for (int y = 0; y < frame.height; ++y)
        raw_rows[y] = frame.mosaic.data() + static_cast<std::size_t>(y) * frame.width;
    const auto progress = [](double) { return false; };
    rpError error = RP_NO_ERROR;
    if (frame.layout == RawLayout::XTrans) {
        check_cancelled(cancel);
        if (frame.width < 128 || frame.height < 128)
            throw std::invalid_argument("X-Trans reconstruction requires at least 128 × 128 pixels");
        for (const auto &row : frame.xtrans)
            for (auto channel : row)
                if (channel >= 3)
                    throw std::invalid_argument("Invalid X-Trans channel");
        float matrix[3][4]{};
        for (int c = 0; c < 3; ++c)
            for (int k = 0; k < 3; ++k)
                matrix[c][k] = float(frame.camera_to_srgb[c][k]);
        if (algorithm == "xtransfast")
            error = xtransfast_demosaic(frame.width, frame.height, raw_rows.data(), rows[0].data(),
                                        rows[1].data(), rows[2].data(), frame.xtrans, progress);
        else
            error = markesteijn_demosaic(frame.width, frame.height, raw_rows.data(), rows[0].data(),
                                         rows[1].data(), rows[2].data(), frame.xtrans, matrix, progress,
                                         algorithm == "markesteijn3" ? 3 : 1, false);
        if (error != RP_NO_ERROR)
            throw std::runtime_error("X-Trans reconstruction failed: " + std::to_string(error));
        check_cancelled(cancel);
        // Both algorithms include their own X-Trans border interpolation.
        return finish_camera(frame, highlights, planes, rows, cancel);
    }
    if (algorithm == "amaze")
        error = amaze_demosaic(frame.width, frame.height, 0, 0, frame.width, frame.height, raw_rows.data(),
                               rows[0].data(), rows[1].data(), rows[2].data(), frame.cfa, progress, 1.0, 0,
                               65535.0f, 65535.0f);
    else if (algorithm == "rcd" || algorithm == "rawnind")
        error = rcd_demosaic(frame.width, frame.height, raw_rows.data(), rows[0].data(), rows[1].data(),
                             rows[2].data(), frame.cfa, progress);
    else if (algorithm == "lmmse")
        error = lmmse_demosaic(frame.width, frame.height, raw_rows.data(), rows[0].data(), rows[1].data(),
                               rows[2].data(), frame.cfa, progress, detail.lmmse_iterations);
    else if (algorithm == "dcb")
        error = dcb_demosaic(frame.width, frame.height, raw_rows.data(), rows[0].data(), rows[1].data(),
                             rows[2].data(), frame.cfa, progress, detail.dcb_iterations, detail.dcb_enhance);
    else if (algorithm == "igv")
        error = igv_demosaic(frame.width, frame.height, raw_rows.data(), rows[0].data(), rows[1].data(),
                             rows[2].data(), frame.cfa, progress);
    else if (algorithm == "vng4") {
        unsigned cfa4[2][2]{};
        bool first_green = true;
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 2; ++x) {
                cfa4[y][x] = frame.cfa[y][x];
                if (cfa4[y][x] == 1) {
                    cfa4[y][x] = first_green ? 1 : 3;
                    first_green = false;
                }
            }
        error = vng4_demosaic(frame.width, frame.height, raw_rows.data(), rows[0].data(), rows[1].data(),
                              rows[2].data(), cfa4, progress);
    } else if (algorithm == "hphd")
        error = hphd_demosaic(frame.width, frame.height, raw_rows.data(), rows[0].data(), rows[1].data(),
                              rows[2].data(), frame.cfa, progress);
    else if (algorithm == "ahd") {
        float matrix[3][4]{};
        for (int c = 0; c < 3; ++c)
            for (int k = 0; k < 3; ++k)
                matrix[c][k] = float(frame.camera_to_srgb[c][k]);
        error = ahd_demosaic(frame.width, frame.height, raw_rows.data(), rows[0].data(), rows[1].data(),
                             rows[2].data(), frame.cfa, matrix, progress);
    } else
        classical_demosaic(frame, algorithm, planes);
    if (error != RP_NO_ERROR)
        throw std::runtime_error("librtprocess failed: " + std::to_string(error));
    // LMMSE's internal zero padding biases the outer pixels. Use the upstream
    // border interpolator for the same 16-pixel rim in every alternative. This
    // avoids algorithm-dependent dark/color fringes without cropping/rescaling.
    error = bayerborder_demosaic(frame.width, frame.height, 16, raw_rows.data(), rows[0].data(),
                                 rows[1].data(), rows[2].data(), frame.cfa);
    if (error != RP_NO_ERROR)
        throw std::runtime_error("Border reconstruction failed");
#ifdef RAWDEV_HAS_RAWNIND
    if (algorithm == "rawnind") {
        // Match one exposure gain for the full frame before highlight recovery. Camera
        // white balance is already present in the RCD planes and must be restored to ML.
        auto camera = predict_rawnind(frame, cancel);
        const auto whites = prepared_phase_whites(frame);
        Rgb wb{};
        for (int k = 0; k < 4; ++k) {
            const int c = frame.cfa[k / 2][k % 2];
            wb[c] += whites[k] * (c == 1 ? .5f : 1.f);
        }
        double nativeY = 0, modelY = 0;
        for (int c = 0; c < 3; ++c) {
            Rgb unit{};
            unit[c] = 1;
            const auto col = srgb_to_rec2020(transform(frame.camera_to_srgb, unit));
            const double coeff = .2627 * col[0] + .6780 * col[1] + .0593 * col[2];
            double original = 0, predicted = 0;
            for (size_t i = 0; i < count; ++i) {
                original += planes[c][i];
                predicted += camera.pixels[i][c];
            }
            nativeY += coeff * original;
            modelY += coeff * predicted * wb[c];
        }
        if (!std::isfinite(modelY) || (std::abs(modelY) < 1e-12 && std::abs(nativeY) > 1e-12))
            throw std::runtime_error("RawNIND produced an invalid exposure reference");
        const float gain = std::abs(modelY) < 1e-12 ? 0.f : float(nativeY / modelY);
        auto native = finish_camera(frame, highlights, planes, rows, cancel);
        for (int y = 0; y < frame.height; ++y) {
            check_cancelled(cancel);
            for (int x = 0; x < frame.width; ++x) {
                const size_t i = size_t(y) * frame.width + x;
                for (int c = 0; c < 3; ++c)
                    planes[c][i] = camera.pixels[i][c] * (wb[c] * gain);
            }
        }
        decltype(camera.pixels)(camera.pixels.get_allocator()).swap(camera.pixels);
        auto basis = std::make_shared<RawNindBasis>(
            RawNindBasis{std::move(native), finish_camera(frame, highlights, planes, rows, cancel), highlights});
        for (auto &plane : planes)
            std::vector<float>().swap(plane);
        if (detail.rawnind_texture)
            restore_rawnind_texture(frame, *basis, cancel);
        protect_rawnind_edges(*basis, cancel);
        validate_finite(basis->learned);
        auto mixed = mix_rawnind(*basis, detail, cancel);
        check_cancelled(cancel);
        if (cache)
            *cache = std::move(basis);
        return mixed;
    }
#endif
    return finish_camera(frame, highlights, planes, rows, cancel);
}

} // namespace

Image reconstruct(const RawFrame &frame, std::string_view algorithm, HighlightMode highlights,
                  const RawDetail &detail, const CancelCheck &cancel, const CfaVariance *full_frame_variance,
                  std::shared_ptr<const RawNindBasis> *cache) {
    validate_raw_detail(detail);
    if (frame.layout != RawLayout::Bayer) {
        check_cancelled(cancel);
        if (detail.mosaic_strength != 0 || algorithm == "rawnind")
            throw std::invalid_argument("RAW denoising requires a Bayer mosaic");
        if (!algorithm_valid(algorithm, frame.layout) && !algorithm_valid(algorithm))
            throw std::invalid_argument("Unknown reconstruction algorithm for this RAW");
        if (frame.layout == RawLayout::Linear) {
            if (!frame.linear || frame.linear->width != frame.width || frame.linear->height != frame.height ||
                highlights != HighlightMode::None)
                throw std::invalid_argument("Invalid linear RAW input or sensor highlight mode");
            return *frame.linear;
        }
        if (algorithm_valid(algorithm))
            algorithm = demosaicers(frame.layout).front().id;
    }
#ifdef RAWDEV_HAS_RAWNIND
    if (algorithm == "rawnind" && cache && *cache && (*cache)->highlights == highlights)
        return mix_rawnind(**cache, detail, cancel);
    if (algorithm == "rawnind" && detail.rawnind_strength == 0 && detail.rawnind_color == 0)
        algorithm = "rcd";
#endif
    if (detail.mosaic_strength == 0)
        return reconstruct_prepared(frame, algorithm, highlights, detail, cancel, cache);
    if (!algorithm_valid(algorithm) || frame.width < 64 || frame.height < 64 ||
        frame.mosaic.size() != pixel_count(frame.width, frame.height))
        throw std::invalid_argument("Invalid RAW input for mosaic cleanup");
    for (const auto &row : frame.cfa)
        for (auto c : row)
            if (c > 2 || !(frame.sensor_clip[c] > 0) || !std::isfinite(frame.sensor_clip[c]))
                throw std::invalid_argument("Invalid CFA calibration for cleanup");
    check_cancelled(cancel);
    RawFrame filtered = frame;
    clean_mosaic(frame, filtered, detail.mosaic_strength, full_frame_variance ? *full_frame_variance : estimate_cfa_variance(frame,cancel), cancel);
    check_cancelled(cancel);
    return reconstruct_prepared(filtered, algorithm, highlights, detail, cancel, cache);
}

Image reference_libraw(const std::filesystem::path &path) {
    // LibRaw's state exceeds the default Cocoa worker-thread stack on some builds.
    auto storage = std::make_unique<LibRaw>();
    auto &raw = *storage;
    open(raw, path);
    auto &p = raw.imgdata.params;
    p.use_camera_wb = 1;
    p.no_auto_bright = 1;
    p.adjust_maximum_thr = 0;
    p.output_bps = 16;
    p.output_color = 1;
    p.gamm[0] = 1;
    p.gamm[1] = 1;
    p.user_qual = 3;
    p.user_flip = 0;
    p.highlight = 0;
    check(raw.unpack(), "Reference unpack");
    check(raw.dcraw_process(), "Reference AHD process");
    int error = 0;
    std::unique_ptr<libraw_processed_image_t, decltype(&LibRaw::dcraw_clear_mem)> memory(
        raw.dcraw_make_mem_image(&error), &LibRaw::dcraw_clear_mem);
    check(error, "Reference memory image");
    if (!memory || memory->type != LIBRAW_IMAGE_BITMAP || memory->colors != 3 || memory->bits != 16)
        throw std::runtime_error("Unexpected LibRaw reference format");
    Image output(memory->width, memory->height);
    const auto *data = reinterpret_cast<const unsigned short *>(memory->data);
    for (std::size_t i = 0; i < output.pixels.size(); ++i)
        output.pixels[i] =
            srgb_to_rec2020({data[i * 3] / 65535.0f, data[i * 3 + 1] / 65535.0f, data[i * 3 + 2] / 65535.0f});
    return output;
}
void extract_thumbnail(const std::filesystem::path &input, const std::filesystem::path &output) {
    // LibRaw's state exceeds the default Cocoa worker-thread stack on some builds.
    auto storage = std::make_unique<LibRaw>();
    auto &raw = *storage;
    open(raw, input);
    check(raw.unpack_thumb(), "Unpack embedded thumbnail");
    const auto &thumb = raw.imgdata.thumbnail;
    if (thumb.tformat != LIBRAW_THUMBNAIL_JPEG)
        throw std::runtime_error("Embedded thumbnail is not JPEG");
    std::ofstream stream(output, std::ios::binary);
    stream.exceptions(std::ios::failbit | std::ios::badbit);
    stream.write(thumb.thumb, thumb.tlength);
    stream.close();
}
}

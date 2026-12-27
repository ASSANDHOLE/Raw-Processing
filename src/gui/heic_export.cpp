// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "export_internal.hpp"
#include <QFile>
#include <algorithm>
#include <climits>
#include <libheif/heif.h>
#include <libheif/heif_items.h>
#include <memory>

namespace rawdev::gui {
namespace {
void check(heif_error e) {
    if (e.code != heif_error_Ok)
        throw std::runtime_error(std::string("HEIC: ") + (e.message ? e.message : "codec error"));
}
template <class T, class Deleter> auto own(T *p, Deleter release) {
    if (!p)
        throw std::bad_alloc();
    return std::unique_ptr<T, decltype(release)>(p, release);
}
auto profile(bool hdr) {
    auto p = own(heif_nclx_color_profile_alloc(), heif_nclx_color_profile_free);
    p->color_primaries =
        hdr ? heif_color_primaries_ITU_R_BT_2020_2_and_2100_0 : heif_color_primaries_ITU_R_BT_709_5;
    p->transfer_characteristics =
        hdr ? heif_transfer_characteristic_ITU_R_BT_2100_0_PQ : heif_transfer_characteristic_IEC_61966_2_1;
    p->matrix_coefficients = hdr ? heif_matrix_coefficients_ITU_R_BT_2020_2_non_constant_luminance
                                 : heif_matrix_coefficients_ITU_R_BT_709_5;
    p->full_range_flag = 1;
    return p;
}
int tile_extent(int length) {
    const int count = (length + 1023) / 1024;
    const int extent = (length + count - 1) / count;
    return ((extent + 63) / 64) * 64;
}
auto context() {
    struct Library {
        Library() {
            check(heif_init(nullptr));
        }
        ~Library() {
            heif_deinit();
        }
    };
    static const Library library;
    return own(heif_context_alloc(), heif_context_free);
}
}

void encode_heic(const QString &path, const Image &image, const ExportSettings &settings,
                 const ExportMetadata &metadata, const CancelCheck &cancel, float peak_ratio) {
    auto ctx = context();
    heif_encoder *encoder_ptr = nullptr;
    check(heif_context_get_encoder_for_format(ctx.get(), heif_compression_HEVC, &encoder_ptr));
    auto encoder = own(encoder_ptr, heif_encoder_release);
    check(heif_encoder_set_lossy_quality(encoder.get(), settings.quality));
    check(heif_encoder_set_parameter_string(encoder.get(), "preset", "fast"));
    const auto sampling = std::to_string(int(export_sampling(ExportKind::Heic, settings)));
    check(heif_encoder_set_parameter_string(encoder.get(), "chroma", sampling.c_str()));
    check(heif_encoder_set_parameter_string(encoder.get(), "x265:pools", "4"));
    const auto &compression = settings.heic_compression;
    if (compression.manual) {
        check(heif_encoder_set_parameter_string(encoder.get(), "x265:auto-chroma-qp-offset", "0"));
        check(heif_encoder_set_parameter_string(encoder.get(), "x265:cbqpoffs",
                                                std::to_string(compression.cb_offset).c_str()));
        check(heif_encoder_set_parameter_string(encoder.get(), "x265:crqpoffs",
                                                std::to_string(compression.cr_offset).c_str()));
        check(heif_encoder_set_parameter_string(encoder.get(), "x265:psy-rd",
                                                compression.psy_rd ? "1.0" : "0"));
    }
    auto nclx = profile(settings.hdr);
    auto options = own(heif_encoding_options_alloc(), heif_encoding_options_free);
    options->output_nclx_profile = nclx.get();
    options->save_alpha_channel = false;
    const int tw = tile_extent(image.width), th = tile_extent(image.height);
    const int nx = (image.width + tw - 1) / tw, ny = (image.height + th - 1) / th;
    // A standard HEIF grid crops padded codec blocks to the exact photo size.
    // It also keeps HEVC pictures and cancellation latency bounded for 2x merges.
    const bool grid = (tw != image.width || th != image.height);
    std::unique_ptr<heif_image_handle, decltype(&heif_image_handle_release)> primary(
        nullptr, heif_image_handle_release);
    heif_image_handle *handle = nullptr;
    if (grid) {
        check(heif_context_add_grid_image(ctx.get(), image.width, image.height, nx, ny, options.get(),
                                          &handle));
        primary.reset(handle);
    }
    heif_image *tile_ptr = nullptr;
    check(heif_image_create(tw, th, heif_colorspace_RGB, heif_chroma_interleaved_RRGGBB_LE, &tile_ptr));
    auto tile = own(tile_ptr, heif_image_release);
    check(heif_image_add_plane(tile.get(), heif_channel_interleaved, tw, th, 10));
    check(heif_image_set_nclx_color_profile(tile.get(), nclx.get()));
    size_t stride = 0;
    auto *plane = heif_image_get_plane2(tile.get(), heif_channel_interleaved, &stride);
    if (!plane || stride < size_t(tw) * 6)
        throw std::runtime_error("Invalid HEIC input plane");
    for (int ty = 0; ty < ny; ++ty) {
        for (int tx = 0; tx < nx; ++tx) {
            const int x = tx * tw, y = ty * th;
            const int valid = std::min(tw, image.width - x);
            const int valid_rows = std::min(th, image.height - y);
            const auto *src = image.pixels.data() + size_t(y) * image.width + x;
            render_export_rows(src, image.width, reinterpret_cast<uint16_t *>(plane), stride / sizeof(uint16_t),
                               valid, valid_rows, settings, 10, peak_ratio, cancel);
            if (valid < tw || valid_rows < th) {
                for (int row = 0; row < th; ++row) {
                    check_cancelled(cancel);
                    auto *dst = reinterpret_cast<uint16_t *>(plane + size_t(row) * stride);
                    if (row >= valid_rows) {
                        const auto *last = reinterpret_cast<const uint16_t *>(plane + size_t(valid_rows - 1) * stride);
                        std::copy_n(last, 3 * tw, dst);
                    } else {
                        for (int col = valid; col < tw; ++col)
                            std::copy_n(dst + 3 * (valid - 1), 3, dst + 3 * col);
                    }
                }
            }
            if (grid) {
                check(
                    heif_context_add_image_tile(ctx.get(), primary.get(), tx, ty, tile.get(), encoder.get()));
            } else {
                check(
                    heif_context_encode_image(ctx.get(), tile.get(), encoder.get(), options.get(), &handle));
                primary.reset(handle);
            }
        }
    }
    check_cancelled(cancel);
    check(heif_context_set_primary_image(ctx.get(), primary.get()));
    if (!metadata.exif.isEmpty())
        check(heif_context_add_exif_metadata(ctx.get(), primary.get(), metadata.exif.constData(),
                                             int(metadata.exif.size())));
    if (!metadata.xmp.isEmpty())
        check(heif_context_add_XMP_metadata(ctx.get(), primary.get(), metadata.xmp.constData(),
                                            int(metadata.xmp.size())));
    QFile output(path);
    if (!output.open(QIODevice::WriteOnly))
        throw std::runtime_error("Cannot open HEIC export for writing");
    heif_writer writer{};
    writer.writer_api_version = 1;
    writer.write = [](heif_context *, const void *data, size_t n, void *user) -> heif_error {
        auto &file = *static_cast<QFile *>(user);
        if (file.write(static_cast<const char *>(data), qint64(n)) != qint64(n))
            return {heif_error_Encoding_error, heif_suberror_Unspecified, "Cannot write HEIC output"};
        return {heif_error_Ok, heif_suberror_Unspecified, "Success"};
    };
    check(heif_context_write(ctx.get(), &writer, &output));
    if (!output.flush())
        throw std::runtime_error("Cannot finish HEIC export");
}

namespace {
void verify_capture(heif_image_handle *handle, const ExportMetadata &expected) {
    // Follow the primary image's metadata associations (it can be a grid).
    // Check the complete normalized TIFF/XMP packets, including maker notes.
    const auto verify = [&](const char *type, const QByteArray &packet) {
        if (heif_image_handle_get_number_of_metadata_blocks(handle, type) != (packet.isEmpty() ? 0 : 1))
            throw std::runtime_error(std::string("HEIC metadata count mismatch: ") + type);
        if (packet.isEmpty())
            return;
        heif_item_id id{};
        if (heif_image_handle_get_list_of_metadata_block_IDs(handle, type, &id, 1) != 1 ||
            heif_image_handle_get_metadata_size(handle, id) != size_t(packet.size()))
            throw std::runtime_error(std::string("HEIC metadata size mismatch: ") + type);
        QByteArray actual(packet.size(), Qt::Uninitialized);
        check(heif_image_handle_get_metadata(handle, id, actual.data()));
        if (actual != packet)
            throw std::runtime_error(std::string("HEIC metadata contents differ: ") + type);
    };
    QByteArray exif;
    if (!expected.exif.isEmpty()) {
        exif = QByteArray(4, '\0'); // Big-endian offset to the TIFF header.
        exif.append(expected.exif);
    }
    verify("Exif", exif);
    verify("mime", expected.xmp);
}
}
bool verify_heic_metadata_if_applicable(const QByteArray &bytes, const ExportMetadata &expected) {
    const auto *data = reinterpret_cast<const uint8_t *>(bytes.constData());
    const int size = int(std::min<qsizetype>(bytes.size(), INT_MAX));
    if (heif_has_compatible_brand(data, size, "heix") != 1 &&
        heif_has_compatible_brand(data, size, "heic") != 1)
        return false;
    auto ctx = context();
    check(heif_context_read_from_memory_without_copy(ctx.get(), data, size_t(bytes.size()), nullptr));
    heif_image_handle *handle = nullptr;
    check(heif_context_get_primary_image_handle(ctx.get(), &handle));
    auto primary = own(handle, heif_image_handle_release);
    verify_capture(handle, expected);
    return true;
}
DecodedExport decode_heic(const QByteArray &bytes, QSize expected, const CancelCheck &cancel,
                          bool keep_pixels, const ExportMetadata *capture) {
    const size_t count = pixel_count(expected.width(), expected.height());
    auto ctx = context();
    check(heif_context_read_from_memory_without_copy(ctx.get(), bytes.constData(), size_t(bytes.size()),
                                                     nullptr));
    heif_image_handle *handle = nullptr;
    check(heif_context_get_primary_image_handle(ctx.get(), &handle));
    auto primary = own(handle, heif_image_handle_release);
    if (capture)
        verify_capture(handle, *capture);
    DecodedExport result;
    result.size = {heif_image_handle_get_width(handle), heif_image_handle_get_height(handle)};
    result.depth = heif_image_handle_get_luma_bits_per_pixel(handle);
    heif_colorspace space{};
    heif_chroma chroma{};
    check(heif_image_handle_get_preferred_decoding_colorspace(handle, &space, &chroma));
    if (chroma == heif_chroma_444)
        result.sampling = ChromaSampling::S444;
    else if (chroma == heif_chroma_422)
        result.sampling = ChromaSampling::S422;
    else if (chroma == heif_chroma_420)
        result.sampling = ChromaSampling::S420;
    if (result.size != expected || result.depth != 10 || space != heif_colorspace_YCbCr ||
        result.sampling == ChromaSampling::Auto ||
        heif_context_get_number_of_top_level_images(ctx.get()) != 1)
        throw std::runtime_error("HEIC dimensions or bit depth verification failed");
    heif_color_profile_nclx *color = nullptr;
    check(heif_image_handle_get_nclx_color_profile(handle, &color));
    auto nclx = own(color, heif_nclx_color_profile_free);
    result.hdr = nclx->transfer_characteristics == heif_transfer_characteristic_ITU_R_BT_2100_0_PQ;
    const auto wanted = profile(result.hdr);
    if (nclx->color_primaries != wanted->color_primaries ||
        nclx->transfer_characteristics != wanted->transfer_characteristics ||
        nclx->matrix_coefficients != wanted->matrix_coefficients || !nclx->full_range_flag)
        throw std::runtime_error("HEIC color profile verification failed");
    heif_image_tiling t{};
    check(heif_image_handle_get_image_tiling(handle, 1, &t));
    if (!t.tile_width || !t.tile_height || t.image_width != unsigned(expected.width()) ||
        t.image_height != unsigned(expected.height()) ||
        t.num_columns != 1 + (t.image_width - 1) / t.tile_width ||
        t.num_rows != 1 + (t.image_height - 1) / t.tile_height || t.left_offset || t.top_offset)
        throw std::runtime_error("Invalid HEIC tile geometry");
    auto id = heif_image_handle_get_item_id(handle);
    const bool grid = heif_item_get_item_type(ctx.get(), id) == heif_fourcc('g', 'r', 'i', 'd');
    if (keep_pixels)
        result.rgb.resize(count * 3);
    auto options = own(heif_decoding_options_alloc(), heif_decoding_options_free);
    options->strict_decoding = true;
    options->convert_hdr_to_8bit = false;
    for (uint32_t y = 0; y < t.num_rows; ++y) {
        for (uint32_t x = 0; x < t.num_columns; ++x) {
            check_cancelled(cancel);
            if (grid)
                check(heif_image_handle_get_grid_image_tile_id(handle, 1, x, y, &id));
            if (heif_item_get_item_type(ctx.get(), id) != heif_fourcc('h', 'v', 'c', '1'))
                throw std::runtime_error("HEIC image does not contain HEVC");
            heif_image *decoded = nullptr;
            check(heif_image_handle_decode_image_tile(handle, &decoded, heif_colorspace_RGB,
                                                      heif_chroma_interleaved_RRGGBB_LE, options.get(), x,
                                                      y));
            auto tile = own(decoded, heif_image_release);
            const auto ox = x * t.tile_width, oy = y * t.tile_height;
            const auto w = std::min(t.tile_width, t.image_width - ox),
                       h = std::min(t.tile_height, t.image_height - oy);
            size_t stride = 0;
            const auto *plane = heif_image_get_plane_readonly2(tile.get(), heif_channel_interleaved, &stride);
            if (!plane || stride < size_t(w) * 6 ||
                heif_image_get_width(tile.get(), heif_channel_interleaved) < int(w) ||
                heif_image_get_height(tile.get(), heif_channel_interleaved) < int(h) ||
                heif_image_get_bits_per_pixel_range(tile.get(), heif_channel_interleaved) != 10)
                throw std::runtime_error("HEIC decoded pixel verification failed");
            if (keep_pixels) {
                for (uint32_t row = 0; row < h; ++row) {
                    const auto *src = reinterpret_cast<const uint16_t *>(plane + size_t(row) * stride);
                    auto dst = result.rgb.begin() + 3 * (size_t(oy + row) * t.image_width + ox);
                    std::transform(src, src + 3 * w, dst, [](uint16_t value) { return value / 1023.f; });
                }
            }
        }
    }
    return result;
}
}

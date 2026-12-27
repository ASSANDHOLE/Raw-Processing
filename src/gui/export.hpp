// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "export_metadata.hpp"
#include "rawdev/editor.hpp"
#include <QImage>
#include <QSize>
#include <QString>

namespace rawdev::gui {
enum class ExportKind { Preview, Exr, Png, Avif, Jxl, Jpeg, Heic };
enum class ChromaSampling { Auto = 0, S420 = 420, S422 = 422, S444 = 444 };
struct HeicCompression {
    bool manual{};
    int cb_offset{}, cr_offset{};
    bool psy_rd{true};
    bool operator==(const HeicCompression &) const = default;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(HeicCompression, manual, cb_offset, cr_offset, psy_rd)
inline bool supports_hdr_sdr(ExportKind kind) {
    return kind == ExportKind::Avif || kind == ExportKind::Jxl || kind == ExportKind::Heic;
}
struct ExportSettings {
    bool hdr{true};
    int quality{90};
    float reference_white{203}; // Scene-linear 1.0 maps to this many cd/m² in PQ exports.
    bool keep_original_metadata{true};
    ChromaSampling sampling{ChromaSampling::Auto};
    HeicCompression heic_compression;
    bool operator==(const ExportSettings &) const = default;
};
ChromaSampling export_sampling(ExportKind kind, const ExportSettings &settings);
struct DecodedExport {
    QSize size;
    int depth{};
    bool hdr{};
    std::vector<float> rgb; // Encoded Rec.2020 PQ or encoded sRGB, normalized to [0,1].
    ChromaSampling sampling{ChromaSampling::Auto};
};
void write_sampled_jpeg(const QString &path, const QImage &image, const ExportSettings &settings);
void verify_jpeg_sampling(const QString &path, ChromaSampling expected);
QString export_extension(ExportKind kind);
QString export_filter(ExportKind kind);
void validate_export_settings(const ExportSettings &settings);
// These operate on a temporary file. The controller performs the atomic final replacement.
void write_modern_export(const QString &path, const Image &image, ExportKind kind,
                         const ExportSettings &settings, const CancelCheck &cancel = {},
                         const ExportMetadata &metadata = {}, float rolloff_peak_nits = 0);
DecodedExport read_modern_export(const QString &path, ExportKind kind, QSize expected,
                                 const CancelCheck &cancel = {});
}

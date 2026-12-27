// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "export.hpp"

namespace rawdev::gui {
void render_export_row(const Rgb *input, int count, uint16_t *output, const ExportSettings &settings,
                       int depth, float peak_ratio = 0);
// Strides are measured in RGB pixels for input and uint16_t channel values for output.
void render_export_rows(const Rgb *input, int input_stride, uint16_t *output, size_t output_stride,
                        int width, int height, const ExportSettings &settings, int depth, float peak_ratio,
                        const CancelCheck &cancel);
void encode_heic(const QString &path, const Image &image, const ExportSettings &settings,
                 const ExportMetadata &metadata, const CancelCheck &cancel, float peak_ratio);
DecodedExport decode_heic(const QByteArray &bytes, QSize expected, const CancelCheck &cancel,
                          bool keep_pixels, const ExportMetadata *capture = nullptr);
bool verify_heic_metadata_if_applicable(const QByteArray &bytes, const ExportMetadata &expected);
}

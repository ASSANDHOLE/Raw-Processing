// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/editor.hpp"
#include <QByteArray>
#include <QSize>
#include <QString>

namespace rawdev::gui {
// Portable capture metadata. Pixel layout/orientation/color declarations describe
// the developed output; sensor previews and RAW layout tags are not exported.
struct ExportMetadata {
    QByteArray exif, xmp, iptc;
    nlohmann::json tags = nlohmann::json::object();
    bool empty() const {
        return exif.isEmpty() && xmp.isEmpty() && iptc.isEmpty();
    }
    nlohmann::json provenance() const;
};
ExportMetadata read_export_metadata(const QString &source, QSize output, bool srgb,
                                    const CancelCheck &cancel = {});
// JPEG/PNG only; modern formats embed the same packets through their codecs.
void attach_export_metadata(const QString &temporary, const ExportMetadata &metadata,
                            const CancelCheck &cancel = {});
void verify_export_metadata(const QString &temporary, const ExportMetadata &metadata,
                            const CancelCheck &cancel = {});
}

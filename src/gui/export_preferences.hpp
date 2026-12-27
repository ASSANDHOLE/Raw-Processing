// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "export.hpp"
#include <map>

class QSettings;
namespace rawdev::gui {
struct ExportPreferences {
    ExportPreferences();
    ExportKind format{ExportKind::Avif};
    std::map<ExportKind, ExportSettings> formats;
    const ExportSettings &current() const { return formats.at(format); }

    nlohmann::json json() const;
    static ExportPreferences fromJson(const nlohmann::json &record);
    static void migrateRemembered(QSettings &legacy, QSettings &current);
    void loadRemembered();
    bool rememberChanges(const ExportPreferences &before) const;
};
}

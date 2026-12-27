// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "hdr_renderer.hpp"
#include <QMap>
#include <functional>

namespace rawdev::gui {
QString mac_display_uuid(uint32_t display);
void read_reference_presets(DisplayInfo &info);
DisplayInfo current_mac_presets(const QString &uuid);
bool select_mac_preset(const DisplayInfo &screen, const ReferencePreset &target);

std::optional<float> mac_preset_brightness(const DisplayInfo &screen);
bool restore_mac_brightness(const DisplayInfo &screen, float brightness);

struct PresetChange {
    QString screen, uuid;
    ReferencePreset original, applied;
    std::optional<float> brightness;
};

class PresetSession {
  public:
    using Reader = std::function<DisplayInfo(const QString &)>;
    using Selector = std::function<bool(const DisplayInfo &, const ReferencePreset &)>;
    using Brightness = std::function<std::optional<float>(const DisplayInfo &)>;
    using Restore = std::function<bool(const DisplayInfo &, float)>;
    PresetSession(Reader read = current_mac_presets, Selector select = select_mac_preset,
                  Brightness brightness = mac_preset_brightness, Restore restore = restore_mac_brightness)
        : read_(std::move(read)), select_(std::move(select)),
          brightness_(std::move(brightness)), restore_(std::move(restore)) {}

    // Calls are serialized by the window. Only explicit, verified changes
    // belong to this session. Nothing is saved in the project or preferences.
    QString apply(const DisplayInfo &display, const ReferencePreset &target);
    QList<PresetChange> pending() const;
    bool confirmQuit(QWidget *parent);

  private:
    Reader read_;
    Selector select_;
    Brightness brightness_;
    Restore restore_;
    QMap<QString, PresetChange> changes_;
};
}

// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "hdr_renderer.hpp"

namespace rawdev::gui {
// Slot numbers are meaningful only in the current CoreDisplay snapshot.
struct PreferredPresets {
    QList<int> choices;
    int defaultSlot{-1};
    bool customized{};
};
PreferredPresets preferred_presets(const DisplayInfo &display);
bool edit_preferred_presets(QWidget *parent, DisplayInfo display);
}

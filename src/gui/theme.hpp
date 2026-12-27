// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "native_appearance.hpp"
#include <QSettings>

namespace rawdev::gui {
struct Appearance {
    bool light{};
    QString family; // Empty follows the system UI family.
    int points{11};
    bool grayscaleText{default_grayscale_text()};
    QFont interfaceFont() const;
    static constexpr int minPoints = 8, maxPoints = 20;
    static Appearance load();
    void write(QSettings &settings) const;
    bool operator==(const Appearance &) const = default;
};
void apply_theme_colors(QApplication &app, bool light);
void apply_appearance(QApplication &app, const Appearance &appearance);
void apply_theme(QApplication &app);
}

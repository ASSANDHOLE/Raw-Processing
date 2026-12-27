// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include <QApplication>
#include <QFont>

namespace rawdev::gui {
void install_native_caption_theme(QApplication &app);
QFont::StyleStrategy native_font_strategy(QFont::StyleStrategy strategy, bool grayscale);
bool default_grayscale_text();
void configure_ui_font_backend();
}

// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "native_appearance.hpp"

namespace rawdev::gui {
void install_native_caption_theme(QApplication &) {}
void configure_ui_font_backend() {
#ifdef Q_OS_MACOS
    // Only the Metal canvas needs its own NSView. Promoting every sibling to a
    // native view breaks the raster scroll area's clipping on Cocoa.
    QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
#endif
}
bool default_grayscale_text() { return false; }
QFont::StyleStrategy native_font_strategy(QFont::StyleStrategy original, bool grayscale) {
    const int strategy = original & ~QFont::NoSubpixelAntialias;
    return QFont::StyleStrategy(grayscale ? strategy | QFont::NoSubpixelAntialias : strategy);
}
}

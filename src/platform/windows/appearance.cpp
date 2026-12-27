// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "native_appearance.hpp"
#include <QEvent>
#include <QWidget>
#include <qt_windows.h>
#include <dwmapi.h>

namespace rawdev::gui {
namespace {
class CaptionTheme final : public QObject {
  public:
    using QObject::QObject;

  protected:
    bool eventFilter(QObject *object, QEvent *event) override {
        switch (event->type()) {
        case QEvent::WinIdChange:
        case QEvent::Show:
        case QEvent::PaletteChange:
        case QEvent::ApplicationPaletteChange:
        case QEvent::ThemeChange:
        case QEvent::WindowActivate:
        case QEvent::WindowDeactivate:
            break;
        default:
            return false;
        }
        auto *w = qobject_cast<QWidget *>(object);
        if (!w ||
            (w->windowType() != Qt::Window && w->windowType() != Qt::Dialog && w->windowType() != Qt::Tool) ||
            w->windowFlags().testFlag(Qt::FramelessWindowHint) || !w->internalWinId())
            return false;
        // The OS keeps its caption buttons, system menu, hit tests and Snap layouts.
        HIGHCONTRASTW contrast{};
        contrast.cbSize = sizeof(contrast);
        const bool systemColors =
            SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
            (contrast.dwFlags & HCF_HIGHCONTRASTON);
        const auto palette = QApplication::palette();
        const auto nativeColor = [&](QPalette::ColorRole role) -> COLORREF {
            const auto c = palette.color(role);
            return systemColors ? DWMWA_COLOR_DEFAULT : RGB(c.red(), c.green(), c.blue());
        };
        const BOOL dark = !systemColors && palette.color(QPalette::Window).lightness() < 128;
        const COLORREF caption = nativeColor(QPalette::Window);
        const COLORREF text = nativeColor(QPalette::WindowText);
        const COLORREF border = nativeColor(QPalette::Mid);
        const HWND hwnd = reinterpret_cast<HWND>(w->internalWinId());
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
        DwmSetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
        DwmSetWindowAttribute(hwnd, DWMWA_TEXT_COLOR, &text, sizeof(text));
        DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &border, sizeof(border));
        return false;
    }
};
}

void install_native_caption_theme(QApplication &app) {
    if (app.platformName() == "windows")
        app.installEventFilter(new CaptionTheme(&app));
}
bool default_grayscale_text() { return true; }
void configure_ui_font_backend() {
    // FreeType honors per-font grayscale on the Windows widget paint path,
    // including when the device pixel ratio is fractional.
    const auto platform = qgetenv("QT_QPA_PLATFORM");
    if (!platform.isEmpty() && platform != "windows")
        return;
    qputenv("QT_QPA_PLATFORM", "windows:fontengine=freetype");
    UINT order{};
    if (!qEnvironmentVariableIsSet("QT_SUBPIXEL_AA_TYPE") &&
        SystemParametersInfoW(SPI_GETFONTSMOOTHINGORIENTATION, 0, &order, 0))
        qputenv("QT_SUBPIXEL_AA_TYPE", order == FE_FONTSMOOTHINGORIENTATIONBGR ? "BGR" : "RGB");
}

QFont::StyleStrategy native_font_strategy(QFont::StyleStrategy original, bool grayscale) {
    int strategy = original & ~QFont::NoSubpixelAntialias;
    if (!grayscale) {
        BOOL enabled{};
        UINT type{};
        if (SystemParametersInfoW(SPI_GETFONTSMOOTHING, 0, &enabled, 0) && !enabled)
            strategy |= QFont::NoAntialias;
        else if (SystemParametersInfoW(SPI_GETFONTSMOOTHINGTYPE, 0, &type, 0))
            grayscale = type != FE_FONTSMOOTHINGCLEARTYPE;
    }
    if (grayscale)
        strategy |= QFont::NoSubpixelAntialias;
    return QFont::StyleStrategy(strategy);
}
}

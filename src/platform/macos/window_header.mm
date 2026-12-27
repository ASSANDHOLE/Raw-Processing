// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "window_header.hpp"
#import <AppKit/AppKit.h>
#include <QApplication>
#include <QDialog>
#include <QEvent>
#include <QMainWindow>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QTimer>
#include <QToolBar>
#include <QWindow>
#include <algorithm>
#include <cmath>

namespace rawdev::gui {
namespace {
class DocumentTitle final : public QWidget {
  public:
    explicit DocumentTitle(QMainWindow &window) : window_(window) {
        setObjectName("headerDocumentTitle");
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        setMinimumWidth(32);
        connect(&window, &QWidget::windowTitleChanged, this, [this] { update(); });
    }

  private:
    QMainWindow &window_;
    void paintEvent(QPaintEvent *) override {
        auto title = window_.windowTitle().remove("[*]");
        if (title == "Raw Processing")
            return;
        const QString suffix = QStringLiteral(" — Raw Processing");
        if (title.endsWith(suffix))
            title.chop(suffix.size());
        QPainter p(this);
        p.setPen(palette().color(QPalette::WindowText));
        auto area = rect().adjusted(8, 0, -12, 0);
        p.drawText(area, Qt::AlignVCenter | Qt::AlignRight,
                   fontMetrics().elidedText(title, Qt::ElideMiddle, area.width()));
    }
};

struct ButtonInset {
    QWidget *space;
    QAction *action;
    explicit ButtonInset(QToolBar &bar) : space(new QWidget(&bar)) {
        space->setAttribute(Qt::WA_TransparentForMouseEvents);
        space->setFixedWidth(0);
        action = bar.insertWidget(bar.actions().value(0), space);
        action->setVisible(false);
    }
    void setWidth(int width) {
        if (space->width() != width)
            space->setFixedWidth(width);
        action->setVisible(width > 0);
    }
};

class WindowHeader final : public QObject {
  public:
    WindowHeader(QMainWindow &window, QToolBar &photo, QToolBar &display)
        : QObject(&window), window_(window), photo_(&photo), display_(&display), photoInset_(photo),
          displayInset_(display), title_(display.addWidget(new DocumentTitle(window))) {
        window.installEventFilter(this);
        photo.installEventFilter(this);
        display.installEventFilter(this);
    }

  private:
    QMainWindow &window_;
    QPointer<QToolBar> photo_, display_;
    ButtonInset photoInset_, displayInset_;
    QAction *title_;
    void updateHeader() {
        if (!photo_ || !display_)
            return;
        auto *view = (__bridge NSView *)reinterpret_cast<void *>(window_.internalWinId());
        NSWindow *native = view.window;
        if (!native)
            return;
        const bool integrated = !photo_->isHidden() || !display_->isHidden();
        native.titleVisibility = integrated ? NSWindowTitleHidden : NSWindowTitleVisible;
        native.titlebarAppearsTransparent = integrated;
#if QT_VERSION < QT_VERSION_CHECK(6, 9, 0)
        if (integrated)
            native.styleMask |= NSWindowStyleMaskFullSizeContentView;
        else
            native.styleMask &= ~NSWindowStyleMaskFullSizeContentView;
#endif
        window_.setAttribute(Qt::WA_ContentsMarginsRespectsSafeArea, !integrated || window_.isFullScreen());
        int left = 0;
        if (integrated && !window_.isFullScreen()) {
            for (auto kind : {NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton}) {
                auto *button = [native standardWindowButton:kind];
                if (!button || button.hidden)
                    continue;
                NSRect bounds = [button convertRect:button.bounds toView:view];
                left = std::max(left, int(std::ceil(NSMaxX(bounds))) + 8);
            }
        }
        photoInset_.setWidth(photo_->isHidden() ? 0 : left);
        displayInset_.setWidth(photo_->isHidden() ? left : 0);
    }
    bool eventFilter(QObject *object, QEvent *event) override {
        if (object == &window_ &&
            (event->type() == QEvent::Show || event->type() == QEvent::WindowStateChange ||
             event->type() == QEvent::WinIdChange
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
             || event->type() == QEvent::SafeAreaMarginsChange
#endif
             )) {
            updateHeader();
            if (event->type() == QEvent::Show || event->type() == QEvent::WindowStateChange)
                QTimer::singleShot(0, this, [this] { updateHeader(); });
        }
        if (object == photo_ || object == display_) {
            auto *bar = static_cast<QToolBar *>(object);
            if (event->type() == QEvent::Show || event->type() == QEvent::Hide)
                QTimer::singleShot(0, this, [this] { updateHeader(); });
            if (event->type() == QEvent::MouseButtonPress && !window_.isFullScreen()) {
                auto *mouse = static_cast<QMouseEvent *>(event);
                auto *action = bar->actionAt(mouse->position().toPoint());
                if (mouse->button() == Qt::LeftButton &&
                    (!action || action == title_ || action == photoInset_.action ||
                     action == displayInset_.action) &&
                    window_.windowHandle() && window_.windowHandle()->startSystemMove())
                    return true;
            }
        }
        return false;
    }
};
}

void install_mac_dialog_header(QDialog &dialog) {
    if (QApplication::platformName() != "cocoa")
        return;
    class DialogHeader final : public QObject {
      public:
        using QObject::QObject;
        bool eventFilter(QObject *object, QEvent *event) override {
            if (event->type() == QEvent::Show || event->type() == QEvent::PaletteChange ||
                event->type() == QEvent::WinIdChange) {
                auto *dialog = static_cast<QDialog *>(object);
                auto *view = (__bridge NSView *)reinterpret_cast<void *>(dialog->internalWinId());
                NSWindow *window = view.window;
                if (window) {
                    const auto color = dialog->palette().color(QPalette::Window);
                    window.appearance = [NSAppearance appearanceNamed:color.lightnessF() < .5 ?
                                         NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
                    window.titlebarAppearsTransparent = YES;
                    window.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;
                    window.backgroundColor = [NSColor colorWithSRGBRed:color.redF() green:color.greenF()
                                                                   blue:color.blueF() alpha:1];
                }
            }
            return false;
        }
    };
    dialog.installEventFilter(new DialogHeader(&dialog));
}
void install_mac_window_header(QMainWindow &window, QToolBar &photo, QToolBar &display) {
    if (QApplication::platformName() != "cocoa")
        return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    window.setWindowFlags(window.windowFlags() | Qt::ExpandedClientAreaHint | Qt::NoTitleBarBackgroundHint);
#endif
    window.setAttribute(Qt::WA_ContentsMarginsRespectsSafeArea, false);
    new WindowHeader(window, photo, display);
}
}

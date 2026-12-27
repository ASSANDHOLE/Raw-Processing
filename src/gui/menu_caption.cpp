// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "menu_caption.hpp"
#include <QApplication>
#include <QAbstractNativeEventFilter>
#include <QEvent>
#include <QHBoxLayout>
#include <QMainWindow>
#include <QMenuBar>
#include <QPainter>
#include <QStyle>
#include <QToolButton>
#include <algorithm>
#include <cmath>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <qt_windows.h>
#include <windowsx.h>
#endif

namespace rawdev::gui {
#ifdef Q_OS_WIN
namespace {
void popupSystemMenu(HWND hwnd, POINT at) {
    const auto menu = GetSystemMenu(hwnd, FALSE);
    if (!menu)
        return;
    const bool maximized = IsZoomed(hwnd);
    EnableMenuItem(menu, SC_MAXIMIZE, MF_BYCOMMAND | (maximized ? MF_GRAYED : MF_ENABLED));
    EnableMenuItem(menu, SC_RESTORE, MF_BYCOMMAND | (maximized ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, SC_MOVE, MF_BYCOMMAND | (maximized ? MF_GRAYED : MF_ENABLED));
    EnableMenuItem(menu, SC_SIZE, MF_BYCOMMAND | (maximized ? MF_GRAYED : MF_ENABLED));
    const auto cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, hwnd, nullptr);
    if (cmd)
        PostMessageW(hwnd, WM_SYSCOMMAND, cmd, 0);
}

enum class WindowCommand { Minimize, Maximize, Close };

class CaptionButton final : public QToolButton {
  public:
    CaptionButton(WindowCommand command, QWidget *parent) : QToolButton(parent), command_(command) {
        setFixedWidth(46);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
        setFocusPolicy(Qt::TabFocus);
        setAutoRaise(true);
        setMouseTracking(true);
        updateName();
    }
    void updateName() {
        const auto name = command_ == WindowCommand::Close      ? tr("Close")
                          : command_ == WindowCommand::Minimize ? tr("Minimize")
                          : window()->isMaximized()             ? tr("Restore")
                                                                : tr("Maximize");
        setAccessibleName(name);
        setToolTip(name);
        update();
    }
    void nativeHover(bool over) {
        if (over != hover_) {
            hover_ = over;
            update();
        }
    }

  protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        const bool hot = underMouse() || hover_;
        const QColor background = command_ == WindowCommand::Close && (hot || isDown())
                                      ? QColor(isDown() ? "#a5281c" : "#bd3024")
                                      : palette().color(isDown() ? QPalette::Mid : hot ? QPalette::Light : QPalette::Window);
        p.fillRect(rect(), background);
        p.setRenderHint(QPainter::Antialiasing);
        p.translate(QRectF(rect()).center());
        const bool closeHot = command_ == WindowCommand::Close && (hot || isDown());
        p.setPen(QPen(closeHot ? QColor(Qt::white) : palette().color(QPalette::ButtonText), 1.1));
        p.setBrush(background);
        switch (command_) {
        case WindowCommand::Minimize:
            p.drawLine(QPointF(-5, 0), QPointF(5, 0));
            break;
        case WindowCommand::Maximize:
            if (window()->isMaximized()) {
                p.drawRect(QRectF(-2.5, -5, 7.5, 7.5));
                p.drawRect(QRectF(-5, -2.5, 7.5, 7.5));
            } else
                p.drawRect(QRectF(-4.5, -4.5, 9, 9));
            break;
        case WindowCommand::Close:
            p.drawLine(QPointF(-5, -5), QPointF(5, 5));
            p.drawLine(QPointF(-5, 5), QPointF(5, -5));
            break;
        }
        if (hasFocus() && testAttribute(Qt::WA_KeyboardFocusChange)) {
            p.resetTransform();
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(palette().color(QPalette::Link), 1, Qt::DotLine));
            p.drawRect(rect().adjusted(2, 2, -3, -3));
        }
    }

  private:
    WindowCommand command_;
    bool hover_{};
};
}

class MenuCaption final : public QObject, public QAbstractNativeEventFilter {
  public:
    explicit MenuCaption(QMainWindow &window) : QObject(&window), window_(window), bar_(window.menuBar()) {
        icon_ = new QToolButton(bar_);
        icon_->setObjectName("windowSystemMenu");
        icon_->setAccessibleName(tr("Window menu"));
        icon_->setToolTip(tr("Window menu"));
        icon_->setAutoRaise(true);
        icon_->setFixedSize(32, 28);
        icon_->setIconSize(QSize(16, 16));
        icon_->setIcon(window.windowIcon().isNull() ? window.style()->standardIcon(QStyle::SP_ComputerIcon)
                                                    : window.windowIcon());
        bar_->setCornerWidget(icon_, Qt::TopLeftCorner);
        auto *controls = new QWidget(bar_);
        controls->setObjectName("windowButtonSpace");
        auto *row = new QHBoxLayout(controls);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(0);
        auto *minimize = new CaptionButton(WindowCommand::Minimize, controls);
        maximize_ = new CaptionButton(WindowCommand::Maximize, controls);
        auto *close = new CaptionButton(WindowCommand::Close, controls);
        minimize->setObjectName("captionMinimize");
        maximize_->setObjectName("captionMaximize");
        close->setObjectName("captionClose");
        row->addWidget(minimize);
        row->addWidget(maximize_);
        row->addWidget(close);
        bar_->setCornerWidget(controls, Qt::TopRightCorner);
        updateBarHeight();
        bar_->installEventFilter(this);
        connect(minimize, &QToolButton::clicked, &window, &QWidget::showMinimized);
        connect(maximize_, &QToolButton::clicked, this, [this] {
            if (window_.isMaximized())
                window_.showNormal();
            else
                window_.showMaximized();
        });
        connect(close, &QToolButton::clicked, &window, &QWidget::close);
        connect(icon_, &QToolButton::clicked, this, [this] {
            const auto hwnd = reinterpret_cast<HWND>(window_.winId());
            const auto pos = icon_->mapTo(&window_, QPoint(0, icon_->height()));
            const double scale = window_.devicePixelRatioF();
            POINT at{qRound(pos.x() * scale), qRound(pos.y() * scale)};
            ClientToScreen(hwnd, &at);
            popupSystemMenu(hwnd, at);
        });
        window.installEventFilter(this);
        qApp->installNativeEventFilter(this);
    }
    ~MenuCaption() override { qApp->removeNativeEventFilter(this); }

    bool nativeEventFilter(const QByteArray &, void *message, qintptr *result) override {
        const auto &msg = *static_cast<const MSG *>(message);
        if (msg.message != WM_NCHITTEST || !window_.internalWinId() || window_.isFullScreen())
            return false;
        const auto frame = reinterpret_cast<HWND>(window_.internalWinId());
        if (!IsChild(frame, msg.hwnd))
            return false;
        // The native HDR viewport can give the menu bar and its children their own HWNDs.
        // Pass frame hits through those siblings so Windows moves the top-level window.
        MSG frameHit = msg;
        frameHit.hwnd = frame;
        qintptr hit{};
        if (!nativeEvent(frameHit, &hit) || hit == HTCLIENT)
            return false;
        *result = HTTRANSPARENT;
        return true;
    }

    bool nativeEvent(const MSG &msg, qintptr *result) {
        const HWND hwnd = msg.hwnd;
        switch (msg.message) {
        case WM_NCCALCSIZE:
            if (msg.wParam && (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CAPTION)) {
                auto &r = reinterpret_cast<NCCALCSIZE_PARAMS *>(msg.lParam)->rgrc[0];
                const LONG top = r.top;
                DefWindowProcW(hwnd, msg.message, msg.wParam, msg.lParam);
                r.top = top + (IsZoomed(hwnd) ? resizeBorder(hwnd) : 1);
                *result = 0;
                return true;
            }
            break;
        case WM_NCHITTEST: {
            if (window_.isFullScreen())
                break;
            const auto pos = position(msg, true);
            RECT rect{};
            GetClientRect(hwnd, &rect);
            POINT native{GET_X_LPARAM(msg.lParam), GET_Y_LPARAM(msg.lParam)};
            ScreenToClient(hwnd, &native);
            if (native.x < 0 || native.x >= rect.right || native.y < 0 || native.y >= rect.bottom)
                break;
            const auto border = resizeBorder(hwnd);
            if (!IsZoomed(hwnd) && native.y < border) {
                *result = native.x < border                 ? HTTOPLEFT
                          : native.x >= rect.right - border ? HTTOPRIGHT
                                                            : HTTOP;
                return true;
            }
            const auto local = bar_->mapFrom(&window_, pos);
            if (!bar_->rect().contains(local))
                break;
            if (over(maximize_, pos))
                *result = HTMAXBUTTON; // Windows uses this for Snap Layouts on hover.
            else if (over(icon_, pos))
                *result = HTSYSMENU;
            else
                *result = (bar_->actionAt(local) || bar_->childAt(local)) ? HTCLIENT : HTCAPTION;
            return true;
        }
        case WM_NCMOUSEMOVE:
            maximize_->nativeHover(msg.wParam == HTMAXBUTTON);
            if (msg.wParam == HTMAXBUTTON) {
                TRACKMOUSEEVENT track{sizeof(TRACKMOUSEEVENT), TME_LEAVE | TME_NONCLIENT, hwnd, 0};
                TrackMouseEvent(&track);
            }
            break; // Let Windows present its Snap flyout.
        case WM_NCMOUSELEAVE:
            maximize_->nativeHover(false);
            break;
        case WM_NCLBUTTONDOWN:
        case WM_NCLBUTTONDBLCLK:
            if (msg.wParam == HTMAXBUTTON) {
                maxPressed_ = true;
                maximize_->setDown(true);
                SetCapture(hwnd);
                *result = 0;
                return true;
            }
            break;
        case WM_MOUSEMOVE:
            if (maxPressed_) {
                maximize_->setDown(over(maximize_, position(msg, false)));
                *result = 0;
                return true;
            }
            break;
        case WM_LBUTTONUP:
        case WM_NCLBUTTONUP:
            if (maxPressed_) {
                const bool click = over(maximize_, position(msg, msg.message == WM_NCLBUTTONUP));
                maxPressed_ = false;
                maximize_->setDown(false);
                if (GetCapture() == hwnd)
                    ReleaseCapture();
                if (click)
                    maximize_->click();
                *result = 0;
                return true;
            }
            break;
        case WM_CAPTURECHANGED:
        case WM_CANCELMODE:
            if (maxPressed_) {
                maxPressed_ = false;
                maximize_->setDown(false);
            }
            break;
        default:
            break;
        }
        return false;
    }

  protected:
    bool eventFilter(QObject *object, QEvent *event) override {
        if (object == bar_ && event->type() == QEvent::FontChange)
            updateBarHeight();
        if (object == &window_) {
            if (event->type() == QEvent::WindowStateChange)
                maximize_->updateName();
            if ((event->type() == QEvent::Show || event->type() == QEvent::WinIdChange) &&
                window_.internalWinId())
                SetWindowPos(reinterpret_cast<HWND>(window_.internalWinId()), nullptr, 0, 0, 0, 0,
                             SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER |
                                 SWP_NOOWNERZORDER);
        }
        return false;
    }

  private:
    void updateBarHeight() {
        const int height = std::max(32, bar_->fontMetrics().height() + 10);
        bar_->cornerWidget(Qt::TopRightCorner)->setFixedSize(3 * 46, height);
        bar_->setMinimumHeight(height);
    }
    static int resizeBorder(HWND hwnd) {
        const auto dpi = GetDpiForWindow(hwnd);
        return GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
    }
    QPoint position(const MSG &msg, bool screen) const {
        POINT p{GET_X_LPARAM(msg.lParam), GET_Y_LPARAM(msg.lParam)};
        if (screen)
            ScreenToClient(msg.hwnd, &p);
        const double scale = window_.devicePixelRatioF();
        return QPoint(int(std::floor(p.x / scale)), int(std::floor(p.y / scale)));
    }

    bool over(QWidget *widget, QPoint pos) const {
        return widget->rect().contains(widget->mapFrom(&window_, pos));
    }
    QMainWindow &window_;
    QMenuBar *bar_;
    QToolButton *icon_{};
    CaptionButton *maximize_{};
    bool maxPressed_{};
};
#endif

MenuCaption *install_menu_caption(QMainWindow &window) {
#ifdef Q_OS_WIN
    if (qApp->platformName() == "windows")
        return new MenuCaption(window);
#else
    Q_UNUSED(window)
#endif
    return nullptr;
}
bool handle_menu_caption(MenuCaption *caption, void *message, qintptr *result) {
#ifdef Q_OS_WIN
    return caption && caption->nativeEvent(*static_cast<MSG *>(message), result);
#else
    Q_UNUSED(caption)
    Q_UNUSED(message)
    Q_UNUSED(result)
    return false;
#endif
}
}

// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "theme.hpp"
#include <QEvent>
#include <QAbstractSpinBox>
#include <QKeyEvent>
#include <QLineEdit>
#include <QPointer>
#include <QFontDatabase>
#include <QStyleOptionSpinBox>
#include <QPainter>
#include <QProxyStyle>
#include <QStyleFactory>
#include <QStyleOptionToolButton>
#include <QToolBar>
#include <QToolButton>
#include <algorithm>

namespace rawdev::gui {
namespace {
// Spin boxes with keyboard tracking off must commit before a click is handled,
// including clicks on labels, empty space and buttons that never acquire focus.
class NumericEditFilter final : public QObject {
    static QAbstractSpinBox *spinFor(QWidget *widget) {
        if (qobject_cast<QLineEdit *>(widget))
            widget = widget->parentWidget();
        return qobject_cast<QAbstractSpinBox *>(widget);
    }
    bool eventFilter(QObject *object, QEvent *event) override {
        const auto type = event->type();
        if (type == QEvent::ShortcutOverride || type == QEvent::KeyPress) {
            auto *key = static_cast<QKeyEvent *>(event);
            if (key->key() != Qt::Key_Return && key->key() != Qt::Key_Enter)
                return false;
            QPointer<QAbstractSpinBox> spin = spinFor(qobject_cast<QWidget *>(object));
            if (!spin || spin->isReadOnly())
                return false;
            // Qt otherwise forwards Return to the dialog's default button.
            key->accept();
            if (type == QEvent::KeyPress) {
                spin->interpretText();
                if (spin)
                    spin->selectAll();
            }
            return true;
        }
        if (type != QEvent::MouseButtonPress && type != QEvent::Close)
            return false;
        auto *widget = qobject_cast<QWidget *>(object);
        if (!widget)
            return false;
        auto *spin = spinFor(type == QEvent::Close ? widget->focusWidget() : QApplication::focusWidget());
        if (!spin || spin->isReadOnly() || spin == widget || spin->isAncestorOf(widget))
            return false;
        if (type == QEvent::Close && spin->window() != widget)
            return false;
        // A valueChanged handler may rebuild the clicked control.
        QPointer<QWidget> target(widget);
        spin->interpretText();
        return !target;
    }
  public:
    using QObject::QObject;
};

constexpr int menuWidth = 20;
constexpr int labelPadding = 6;

bool toolbarTool(const QWidget *w) {
    return qobject_cast<const QToolButton *>(w) && qobject_cast<QToolBar *>(w->parentWidget()) &&
           w->objectName() != "qt_toolbar_ext_button";
}

// A single trailing area is used for both drawing and pointer hit-testing.
QRect trailingArea(const QStyleOptionToolButton &o) {
    QRect tail = o.rect;
    tail.setLeft(std::max(tail.left(), tail.right() - menuWidth + 1));
    return QStyle::visualRect(o.direction, o.rect, tail);
}
QRect labelArea(const QStyleOptionToolButton &o) {
    const bool menu = o.features.testFlag(QStyleOptionToolButton::HasMenu);
    return QStyle::visualRect(o.direction, o.rect, o.rect.adjusted(0, 0, menu ? -menuWidth : 0, 0));
}

class WorkspaceStyle final : public QProxyStyle {
  public:
    WorkspaceStyle() : QProxyStyle(QStyleFactory::create("Fusion")) {}

    int pixelMetric(PixelMetric metric, const QStyleOption *option, const QWidget *widget) const override {
        switch (metric) {
        case PM_ToolBarFrameWidth:
            return 0;
        case PM_ToolBarItemSpacing:
            return 3;
        case PM_ToolBarItemMargin:
            return 2;
        case PM_MenuPanelWidth:
            return 1;
        case PM_MenuHMargin:
            return 3;
        case PM_MenuVMargin:
            return 4;
        case PM_MenuButtonIndicator:
            if (toolbarTool(widget))
                return menuWidth;
            break;
        default:
            break;
        }
        return QProxyStyle::pixelMetric(metric, option, widget);
    }

    QSize sizeFromContents(ContentsType type, const QStyleOption *option, const QSize &size,
                           const QWidget *widget) const override {
        auto hint = QProxyStyle::sizeFromContents(type, option, size, widget);
        const auto *o = qstyleoption_cast<const QStyleOptionToolButton *>(option);
        if ((type == CT_SpinBox || type == CT_ComboBox) && option)
            hint.setHeight(std::max(hint.height(), option->fontMetrics.height() + 8));
        if (type == CT_ToolButton && o && toolbarTool(widget)) {
            const bool icon = !o->icon.isNull() && o->toolButtonStyle != Qt::ToolButtonTextOnly;
            const bool text = !o->text.isEmpty() && o->toolButtonStyle != Qt::ToolButtonIconOnly;
            const auto caption = o->fontMetrics.size(Qt::TextShowMnemonic, o->text);
            const int content =
                (text ? caption.width() : 0) + (icon ? o->iconSize.width() : 0) + (text && icon ? 4 : 0);
            const int tail = o->features.testFlag(QStyleOptionToolButton::HasMenu) ? menuWidth : 0;
            hint = hint.expandedTo(
                QSize(content + 2 * labelPadding + tail,
                      std::max(o->fontMetrics.height(), icon ? o->iconSize.height() : 0) + 10));
        }
        return hint;
    }

    QRect subControlRect(ComplexControl cc, const QStyleOptionComplex *option, SubControl sc,
                         const QWidget *widget) const override {
        const auto *o = qstyleoption_cast<const QStyleOptionToolButton *>(option);
        if (cc == CC_ToolButton && o && toolbarTool(widget) &&
            o->features.testFlag(QStyleOptionToolButton::MenuButtonPopup)) {
            if (sc == SC_ToolButtonMenu)
                return trailingArea(*o);
            if (sc == SC_ToolButton)
                return labelArea(*o);
        }
        return QProxyStyle::subControlRect(cc, option, sc, widget);
    }

    void drawComplexControl(ComplexControl cc, const QStyleOptionComplex *option, QPainter *p,
                            const QWidget *widget) const override {
        if (cc == CC_SpinBox || cc == CC_ComboBox) {
            p->save();
            p->setRenderHint(QPainter::Antialiasing);
            const auto &pal = option->palette;
            const bool enabled = option->state.testFlag(State_Enabled);
            const auto group = enabled ? QPalette::Active : QPalette::Disabled;
            const bool focus = enabled && option->state.testFlag(State_HasFocus);
            p->setPen(pal.color(group, focus ? QPalette::Link : QPalette::Mid));
            p->setBrush(pal.color(group, enabled ? QPalette::Base : QPalette::Window));
            p->drawRoundedRect(QRectF(option->rect).adjusted(.5, .5, -.5, -.5), 3, 3);
            const auto indicator = [&](SubControl control, bool up, bool available, bool plusMinus) {
                if (!(option->subControls & control))
                    return;
                const auto r = subControlRect(cc, option, control, widget);
                const bool hot = enabled && available && option->activeSubControls.testFlag(control) &&
                                 option->state.testFlag(State_MouseOver);
                if (hot)
                    p->fillRect(r.adjusted(1, 1, -1, -1), pal.color(QPalette::Light));
                p->setPen(QPen(pal.color(enabled && available ? group : QPalette::Disabled, QPalette::Text),
                               1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                p->setBrush(Qt::NoBrush);
                const QPointF c = QRectF(r).center();
                if (plusMinus) {
                    p->drawLine(c + QPointF(-3, 0), c + QPointF(3, 0));
                    if (up)
                        p->drawLine(c + QPointF(0, -3), c + QPointF(0, 3));
                } else {
                    const qreal d = up ? -1.5 : 1.5;
                    const QPointF points[]{c + QPointF(-3, -d), c + QPointF(0, d), c + QPointF(3, -d)};
                    p->drawPolyline(points, 3);
                }
            };
            if (const auto *spin = qstyleoption_cast<const QStyleOptionSpinBox *>(option)) {
                if (spin->buttonSymbols != QAbstractSpinBox::NoButtons) {
                    const bool plusMinus = spin->buttonSymbols == QAbstractSpinBox::PlusMinus;
                    indicator(SC_SpinBoxUp, true, spin->stepEnabled.testFlag(QAbstractSpinBox::StepUpEnabled), plusMinus);
                    indicator(SC_SpinBoxDown, false, spin->stepEnabled.testFlag(QAbstractSpinBox::StepDownEnabled), plusMinus);
                }
            } else {
                indicator(SC_ComboBoxArrow, false, true, false);
            }
            p->restore();
            return;
        }
        const auto *o = qstyleoption_cast<const QStyleOptionToolButton *>(option);
        if (cc != CC_ToolButton || !o || !toolbarTool(widget)) {
            QProxyStyle::drawComplexControl(cc, option, p, widget);
            return;
        }
        const bool enabled = o->state.testFlag(State_Enabled);
        const bool checked = o->state.testFlag(State_On);
        const auto group = enabled ? QPalette::Active : QPalette::Disabled;
        const QColor text = o->palette.color(group, QPalette::ButtonText);
        p->save();
        if (enabled && o->state.testFlag(State_Sunken))
            p->fillRect(o->rect, o->palette.color(QPalette::Mid));
        else if (enabled && o->state.testFlag(State_MouseOver))
            p->fillRect(o->rect, o->palette.color(QPalette::Light));
        if (checked) {
            auto underline = o->rect.adjusted(3, o->rect.height() - 2, -3, 0);
            p->fillRect(underline, enabled ? o->palette.color(QPalette::Accent) : text);
        }

        QStyleOptionToolButton label(*o);
        label.rect = labelArea(*o);
        label.state &= ~(State_On | State_Sunken | State_Raised);
        QProxyStyle::drawControl(CE_ToolButtonLabel, &label, p, widget);
        if (o->features.testFlag(QStyleOptionToolButton::HasMenu)) {
            const QPointF c = QRectF(trailingArea(*o)).center();
            p->setRenderHint(QPainter::Antialiasing);
            p->setPen(QPen(text, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p->setBrush(Qt::NoBrush);
            const QPointF points[]{c + QPointF(-3.4, -1.5), c + QPointF(0, 1.7), c + QPointF(3.4, -1.5)};
            p->drawPolyline(points, 3);
        }
        if (enabled && o->state.testFlag(State_HasFocus) && o->state.testFlag(State_KeyboardFocusChange)) {
            p->setBrush(Qt::NoBrush);
            p->setPen(QPen(o->palette.color(QPalette::Link), 1, Qt::DotLine));
            p->drawRect(o->rect.adjusted(1, 1, -2, -2));
        }
        p->restore();
    }
};

} // namespace

void install_workspace_style(QApplication &app) {
    app.setStyle(new WorkspaceStyle);
    app.installEventFilter(new NumericEditFilter(&app));
    install_native_caption_theme(app);
}

Appearance Appearance::load() {
    QSettings settings;
    Appearance a;
    a.light = settings.value("appearance/theme").toString() == "light";
    a.family = settings.value("appearance/fontFamily").toString();
    a.grayscaleText = settings.value("appearance/grayscaleText", a.grayscaleText).toBool();
    bool valid{};
    int points = settings.value("appearance/fontPoints", a.points).toInt(&valid);
    if (valid && points >= minPoints && points <= maxPoints)
        a.points = points;
    return a;
}

void Appearance::write(QSettings &settings) const {
    settings.setValue("appearance/theme", light ? "light" : "dark");
    settings.setValue("appearance/fontFamily", family);
    settings.setValue("appearance/fontPoints", points);
    settings.setValue("appearance/grayscaleText", grayscaleText);
}

QFont Appearance::interfaceFont() const {
    auto font = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    if (!family.isEmpty())
        font.setFamily(family);
    font.setPointSize(points);
    font.setStyleStrategy(native_font_strategy(font.styleStrategy(), grayscaleText));
    return font;
}

void apply_appearance(QApplication &app, const Appearance &appearance) {
    const auto font = appearance.interfaceFont();
    if (app.font() != font) {
        app.setFont(font);
        // Refresh existing styled controls as well as the default for future windows.
        app.setFont(font, "QWidget");
    }
    apply_theme_colors(app, appearance.light);
}

void apply_theme_colors(QApplication &app, bool light) {
    const auto previous = app.property("rawdevLightTheme");
    if (previous.isValid() && previous.toBool() == light)
        return;
    app.setProperty("rawdevLightTheme", light);
    const auto color = [light](const char *dark, const char *day) { return QColor(light ? day : dark); };
    QPalette pal;
    const auto window = color("#282828", "#f2f2f2");
    const auto field = color("#222222", "#ffffff");
    const auto text = color("#dedede", "#242424");
    const auto button = color("#303030", "#fafafa");
    const auto hover = color("#383838", "#e4e4e4");
    const auto border = color("#505050", "#b9b9b9");
    const auto muted = color("#acacac", "#585858");
    const auto link = color("#a0c9ed", "#225d87");
    pal.setColor(QPalette::Window, window);
    pal.setColor(QPalette::WindowText, text);
    pal.setColor(QPalette::Base, field);
    pal.setColor(QPalette::AlternateBase, window);
    pal.setColor(QPalette::Text, text);
    pal.setColor(QPalette::Button, button);
    pal.setColor(QPalette::ButtonText, text);
    pal.setColor(QPalette::Light, hover);
    pal.setColor(QPalette::Midlight, button);
    pal.setColor(QPalette::Mid, border);
    pal.setColor(QPalette::Dark, color("#1e1e1e", "#a0a0a0"));
    pal.setColor(QPalette::Shadow, color("#181818", "#909090"));
    pal.setColor(QPalette::Highlight, color("#3b5b73", "#c5ddf0"));
    pal.setColor(QPalette::HighlightedText, color("#ffffff", "#152b3a"));
    pal.setColor(QPalette::Accent, color("#9ebccb", "#346580"));
    pal.setColor(QPalette::Link, link);
    pal.setColor(QPalette::LinkVisited, color("#b5a8d7", "#604589"));
    pal.setColor(QPalette::PlaceholderText, muted);
    pal.setColor(QPalette::ToolTipBase, button);
    pal.setColor(QPalette::ToolTipText, text);
    for (auto role : {QPalette::Text, QPalette::WindowText, QPalette::ButtonText, QPalette::HighlightedText})
        pal.setColor(QPalette::Disabled, role, color("#909090", "#737373"));
#ifdef Q_OS_MACOS
    const QFont uiFont = app.font();
    // Release the old Cocoa widget style before Qt polishes the next palette.
    // Repolishing its cached list can revisit controls from closed dialogs.
    if (!app.styleSheet().isEmpty())
        app.setStyleSheet(QString());
#endif
    app.setPalette(pal);

    QString sheet = QStringLiteral(R"(
        QMenuBar, QToolBar { background: $window; border: 0; }
        QMenuBar::item { padding: 4px 9px; background: transparent; }
        QMenuBar::item:selected, QMenu::item:selected { background: $hover; color: $text; }
        QMenu { background: $window; border: 1px solid $border; }
        QMenu::item { padding: 5px 32px 5px 22px; }
        QMenu::separator { height: 1px; background: $border; margin: 4px 7px; }
        QToolBar { padding: 0px 4px; border-bottom: 1px solid $border; }
        QTabWidget::pane { background: $window; border: 1px solid $border; }
        QTabBar::tab { background: $window; color: $muted; border: 0; border-bottom: 2px solid transparent;
                       padding: 6px 10px; }
        QTabBar#inspectorGroups::tab { padding: 7px 4px; }
        QCheckBox[comparisonToggle="true"] { spacing: 9px; padding: 2px 5px; border-radius: 3px; }
        QCheckBox[sectionSwitch="true"]:focus, QCheckBox[comparisonToggle="true"]:hover,
        QCheckBox[comparisonToggle="true"]:focus {
            background: $hover; }
        QToolButton[sectionFold="true"], QToolButton[sectionMenu="true"], QToolButton#toggleHistogram {
            background: transparent; border: 0; border-radius: 3px; padding: 2px 4px; }
        QToolButton[sectionFold="true"]:hover, QToolButton[sectionMenu="true"]:hover,
        QToolButton#toggleHistogram:hover { background: $hover; }
        QToolButton[sectionMenu="true"]::menu-indicator { image: none; width: 0; }
        QTabBar::tab:hover { background: $hover; color: $text; }
        QTabBar::tab:selected { color: $text; border-bottom-color: $accent; }
        QGroupBox { font-weight: 600; border: 0; border-top: 1px solid $border;
                    margin-top: 11px; padding-top: 12px; }
        QGroupBox::title { subcontrol-origin: margin; left: 0px; padding-right: 7px; color: $text; }
        QLabel[sectionTitle="true"] { font-weight: 600; color: $text; }
        QLabel[secondaryText="true"] { color: $muted; }
        QSplitter#adjustmentListSplit::handle:vertical { background: $border; }
        QSplitter#adjustmentListSplit::handle:vertical:hover { background: $accent; }
        QListWidget#files, QListWidget#adjustmentList { background: $window; border: 0; }
        QListWidget#files::item, QListWidget#adjustmentList::item { padding: 3px 4px; }
        QListWidget#files::item:selected, QListWidget#adjustmentList::item:selected {
            background: $selection; color: $selectedText; }
        QLineEdit { background: $field; border: 1px solid $border; border-radius: 3px; padding: 3px 4px; }
        QAbstractSpinBox QLineEdit, QComboBox QLineEdit { border: 0; padding: 0; background: transparent; }
        QPushButton { padding: 4px 9px; background: $button; border: 1px solid $border; border-radius: 3px; }
        QPushButton:hover { background: $hover; }
        QPushButton:pressed, QPushButton:disabled { background: $window; }
        QPushButton:focus, QLineEdit:focus { border-color: $link; }
        QPushButton#exportPhoto:enabled { background: $exportBg; color: $exportText;
            border: 1px solid $exportBg; padding: 6px 10px; font-weight: 600; }
        QPushButton#exportPhoto:focus { border-color: $link; }
        QToolButton#curveY { font-weight: bold; color: $text; }
        QToolButton#curveRed { font-weight: bold; color: $red; }
        QToolButton#curveGreen { font-weight: bold; color: $green; }
        QToolButton#curveBlue { font-weight: bold; color: $blue; }
        QStatusBar { background: $window; border-top: 1px solid $border; min-height: 24px; }
        QStatusBar::item { border: 0; }
    )");
    sheet.replace("$window", window.name()).replace("$field", field.name()).replace("$text", text.name())
         .replace("$button", button.name()).replace("$hover", hover.name()).replace("$border", border.name())
         .replace("$muted", muted.name()).replace("$link", link.name()).replace("$accent", pal.color(QPalette::Accent).name())
         .replace("$selection", pal.color(QPalette::Highlight).name()).replace("$selectedText", pal.color(QPalette::HighlightedText).name())
         .replace("$exportBg", color("#d8e9fa", "#30556e").name()).replace("$exportText", color("#172a3a", "#ffffff").name())
         .replace("$red", color("#ff9298", "#a02c3b").name()).replace("$green", color("#80d39a", "#24653a").name())
         .replace("$blue", color("#85b8ff", "#275b99").name());
#ifdef Q_OS_WIN
    sheet += QStringLiteral(R"(
        QTabBar#inspectorGroups::tab { padding: 5px 3px; }
        QCheckBox[comparisonToggle="true"] { padding: 0px 5px; }
    )");
#endif
    app.setStyleSheet(sheet);
#ifdef Q_OS_MACOS
    // Reinstalling the style restores platform class fonts; keep the user's saved UI font.
    app.setFont(uiFont);
    app.setFont(uiFont, "QWidget");
#endif
}

void apply_theme(QApplication &app) {
    install_workspace_style(app);
    apply_appearance(app, Appearance::load());
}
} // namespace rawdev::gui

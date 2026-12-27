// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "viewport.hpp"
#include <QAbstractItemView>
#include <QComboBox>
#include <QKeyEvent>
#include <QLineEdit>
#include <QLocale>
#include <QMouseEvent>
#include <cmath>

namespace rawdev::gui {
class ZoomControl final : public QComboBox {
  public:
    ZoomControl(Viewport &viewport, QWidget *parent) : QComboBox(parent), viewport_(viewport) {
        setObjectName("zoomPercent");
        setAccessibleName(tr("Zoom percentage"));
        setToolTip(tr("Choose a zoom level or enter a percentage (0.5% to 6400%)."));
        setEditable(true);
        setInsertPolicy(NoInsert);
        setCompleter(nullptr);
        setSizeAdjustPolicy(AdjustToMinimumContentsLengthWithIcon);
        setMinimumContentsLength(6);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        lineEdit()->setAlignment(Qt::AlignCenter);
        lineEdit()->setAccessibleName(accessibleName());
        addItem(tr("Fit to window"));
        for (double percent : {12.5, 25., 50., 75., 100., 125., 150., 200., 300., 400., 800.})
            addItem(formatPercent(percent), percent);
        setMaxVisibleItems(count());
        connect(this, &QComboBox::activated, this, [this](int row) {
            lineEdit()->setModified(false);
            if (row == 0)
                viewport_.fit();
            else
                viewport_.setZoom(itemData(row).toDouble() / 100.);
            sync(true);
            viewport_.setFocus();
        });
        connect(lineEdit(), &QLineEdit::editingFinished, this, [this] { commit(); });
        lineEdit()->installEventFilter(this);
        sync(true);
    }

    void sync(bool force = false) {
        const bool hasPhoto = viewport_.imageSize().width > 0;
        const double zoom = hasPhoto ? viewport_.view().zoom : 0.;
        const bool fit = viewport_.isFit();
        if (!force && shownZoom_ == zoom && shownFit_ == fit)
            return;
        shownZoom_ = zoom;
        shownFit_ = fit;
        if (!hasPhoto)
            lineEdit()->setModified(false);
        setEnabled(hasPhoto);
        if (!force && hasPhoto && lineEdit()->isModified())
            return;
        setCurrentIndex(hasPhoto && fit ? 0 : findData(zoom * 100.));
        setEditText(hasPhoto ? formatPercent(zoom * 100.) : tr("Fit"));
    }

  protected:
    bool event(QEvent *event) override {
        return handleEditKey(event) || QComboBox::event(event);
    }

    bool eventFilter(QObject *watched, QEvent *event) override {
        if (watched == lineEdit()) {
            if (event->type() == QEvent::MouseButtonRelease && selectOnClick_) {
                selectOnClick_ = false;
                if (!lineEdit()->hasSelectedText())
                    lineEdit()->selectAll();
            }
            if (handleEditKey(event))
                return true;
        }
        return QComboBox::eventFilter(watched, event);
    }

    void focusInEvent(QFocusEvent *event) override {
        QComboBox::focusInEvent(event);
        selectOnClick_ = event->reason() == Qt::MouseFocusReason;
    }

  private:
    Viewport &viewport_;
    double shownZoom_{-1};
    bool shownFit_{}, selectOnClick_{};

    bool handleEditKey(QEvent *event) {
        if (event->type() != QEvent::ShortcutOverride && event->type() != QEvent::KeyPress)
            return false;
        auto *key = static_cast<QKeyEvent *>(event);
        if ((key->key() != Qt::Key_Return && key->key() != Qt::Key_Enter && key->key() != Qt::Key_Escape) ||
            view()->isVisible())
            return false;
        key->accept();
        if (event->type() == QEvent::KeyPress) {
            if (key->key() == Qt::Key_Escape) {
                lineEdit()->setModified(false);
                sync(true);
            } else {
                commit();
            }
            viewport_.setFocus();
        }
        return true;
    }

    QString formatPercent(double percent) const {
        auto numbers = locale();
        numbers.setNumberOptions(numbers.numberOptions() | QLocale::OmitGroupSeparator);
        auto text = numbers.toString(percent, 'f', 2);
        while (text.endsWith(numbers.zeroDigit()))
            text.chop(numbers.zeroDigit().size());
        if (text.endsWith(numbers.decimalPoint()))
            text.chop(numbers.decimalPoint().size());
        return text + numbers.percent();
    }

    void commit() {
        if (!lineEdit()->isModified())
            return;
        lineEdit()->setModified(false);
        auto text = currentText().trimmed();
        auto numbers = locale();
        numbers.setNumberOptions(numbers.numberOptions() | QLocale::RejectGroupSeparator);
        if (text.endsWith(numbers.percent()))
            text.chop(numbers.percent().size());
        else if (text.endsWith('%'))
            text.chop(1);
        bool ok{};
        double percent = numbers.toDouble(text.trimmed(), &ok);
        if (!ok)
            percent = text.trimmed().toDouble(&ok);
        if (ok && std::isfinite(percent) && percent >= .5 && percent <= 100. * max_pixel_zoom)
            viewport_.setZoom(percent / 100.);
        sync(true);
    }
};
}

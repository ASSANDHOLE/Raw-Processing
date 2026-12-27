// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/pixelshift.hpp"
#include <QDialog>
#include <QStringList>
class QCheckBox;
class QComboBox;
class QSlider;
class QTextBrowser;
class QTableWidget;
namespace rawdev::gui {
class PixelShiftDialog : public QDialog {
    Q_OBJECT
  public:
    PixelShiftDialog(const QStringList &sources, QWidget *parent = nullptr);
    void setData(const PixelShiftSettings &, const nlohmann::json &report);
  signals:
    void edited(const PixelShiftSettings &);
    void undoRequested();
    void redoRequested();

  protected:
    void keyPressEvent(QKeyEvent *) override;

  private:
    PixelShiftSettings settings_;
    bool syncing_{};
    QComboBox *method_{}, *scale_{}, *reference_{};
    QCheckBox *reference_only_{};
    QSlider *motion_{}, *detail_{}, *chroma_{};
    QTextBrowser *report_{};
    QTableWidget *positions_{};
    void changed();
};
}

// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/bracket.hpp"
#include <QDialog>
#include <QStringList>
class QCheckBox;
class QComboBox;
class QSlider;
class QLabel;
class QTableWidget;
class QTextBrowser;
class QDoubleSpinBox;
namespace rawdev::gui {
class ControlHelp;
class BracketDialog : public QDialog {
    Q_OBJECT
  public:
    BracketDialog(const QStringList &paths, QWidget *parent = nullptr);
    void setData(const BracketSettings &settings, const nlohmann::json &report);
  signals:
    void edited(const BracketSettings &settings);
    void undoRequested();
    void redoRequested();

  protected:
    void keyPressEvent(QKeyEvent *event) override;

  private:
    BracketSettings settings_;
    bool syncing_{};
    QCheckBox *enabled_{}, *align_{}, *match_{};
    QComboBox *reference_{};
    QSlider *ghost_{};
    QLabel *strength_{};
    QTableWidget *sources_{};
    QTextBrowser *report_{};
    ControlHelp *help_{};
    std::vector<QDoubleSpinBox *> biases_;
    void changed();
};
}

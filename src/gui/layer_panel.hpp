// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/editor.hpp"
#include <QWidget>

class QCheckBox;
class QLabel;
class QListWidget;
class QPushButton;
namespace rawdev::gui {
class LayerPanel : public QWidget {
    Q_OBJECT
  public:
    explicit LayerPanel(QWidget *parent = nullptr);
    void refresh(const Edits &edits, int selected, bool ready);
  signals:
    void selected(int id);
    void changed(const std::vector<EditLayer> &layers, int selection, const QString &label);
  private:
    std::vector<EditLayer> layers_;
    QListWidget *list_{};
    QPushButton *add_{}, *duplicate_{}, *remove_{}, *earlier_{}, *later_{};
    QCheckBox *locked_{};
    QLabel *summary_{};
    int current_{};
    void insert(bool duplicate);
    void moveLayer(int direction);
};
}

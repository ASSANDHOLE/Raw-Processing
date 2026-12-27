// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/editor.hpp"
#include <QDialog>
#include <QPoint>
#include <optional>

class QLineEdit;
class QDoubleSpinBox;
class QCheckBox;
class QLabel;
class QPushButton;
namespace rawdev::gui {
struct PixelNeighborhood;
class PixelEditor : public QDialog {
    Q_OBJECT
  public:
    PixelEditor(const PixelNeighborhood &pixels, QWidget *parent);
    Rgb value() const;
    bool removeEdit() const {
        return remove_;
    }

  private:
    Rgb original_;
    std::array<QLineEdit *, 3> rgb_{};
    QDoubleSpinBox *ev_{}, *sat_{}, *hue_{}, *mix_{};
    QCheckBox *color_only_{};
    QLabel *message_{};
    QPushButton *apply_{}, *copy_{}, *center_{};
    bool remove_{};
    std::optional<Rgb> adjusted() const;
    void setValues(Rgb color);
    void useSample(Rgb color);
    void refresh();
    void paste();
    bool eventFilter(QObject *object, QEvent *event) override;
};
}

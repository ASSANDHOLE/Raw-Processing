// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/masks.hpp"
#include <QWidget>

namespace rawdev::gui {
class GradientEditor final : public QWidget {
    Q_OBJECT
  public:
    explicit GradientEditor(const MaskShape &shape, QWidget *parent);
    const MaskShape &shape() const {
        return shape_;
    }
    int selected() const {
        return selected_;
    }
    void setPoint(double position, double strength);
    void removePoint();
    void reset();
  signals:
    void changed();

  private:
    MaskShape shape_;
    int selected_ = -1;
    bool dragging_{};
    QRectF graph() const;
    QPointF pos(MaskPoint p) const;
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
};
}

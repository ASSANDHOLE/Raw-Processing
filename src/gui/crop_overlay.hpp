// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include <QRectF>
#include <vector>
class QMouseEvent;
class QKeyEvent;
class QPainter;
namespace rawdev::gui {
class Viewport;
class CropOverlay {
  public:
    explicit CropOverlay(Viewport &view) : view_(view) {}
    void begin(QRectF normalized);
    void end();
    bool active() const {
        return active_;
    }
    QRectF rectangle() const {
        return rect_;
    }
    void setRectangle(QRectF normalized, bool remember = true);
    void setAspect(double widthOverHeight);
    bool press(QMouseEvent *);
    bool move(QMouseEvent *);
    bool release(QMouseEvent *);
    bool key(QKeyEvent *, bool shortcut = false);
    void paint(QPainter &);
    void pause();

  private:
    Viewport &view_;
    bool active_{}, down_{}, moved_{};
    int edges_{}, history_index_{};
    enum class Drag { New, Move, Resize } drag_{};
    double aspect_{};
    QRectF rect_{0, 0, 1, 1}, original_;
    QPointF start_, widget_start_;
    std::vector<QRectF> history_;
    QPointF normalized(QPointF) const;
    QRectF widgetRect() const;
    int hit(QPointF) const;
    void updateDrag(QPointF);
    QRectF fromCorner(QPointF anchor, QPointF point) const;
    void remember();
};
}

// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include <QApplication>
#include <QIconEngine>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <algorithm>

namespace rawdev::gui {
enum class WorkspaceTool { Open, Crop, Curve, Pixel, Lock };

class WorkspaceIcon final : public QIconEngine {
  public:
    explicit WorkspaceIcon(WorkspaceTool tool) : tool_(tool) {}
    QIconEngine *clone() const override { return new WorkspaceIcon(tool_); }
    QPixmap pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state) override {
        return scaledPixmap(size, mode, state, 1.);
    }
    QPixmap scaledPixmap(const QSize &size, QIcon::Mode mode, QIcon::State state, qreal scale) override {
        QPixmap raster(size * scale);
        raster.setDevicePixelRatio(scale);
        raster.fill(Qt::transparent);
        QPainter painter(&raster);
        paint(&painter, QRect(QPoint(), size), mode, state);
        return raster;
    }
    void paint(QPainter *p, const QRect &rect, QIcon::Mode mode, QIcon::State) override {
        p->save();
        const auto side = std::min(rect.width(), rect.height());
        p->translate(rect.x() + (rect.width() - side) * .5, rect.y() + (rect.height() - side) * .5);
        p->scale(side / 20., side / 20.);
        const auto group = mode == QIcon::Disabled ? QPalette::Disabled : QPalette::Active;
        p->setPen(QPen(QApplication::palette().color(group, QPalette::ButtonText), 1.6,
                       Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p->setBrush(Qt::NoBrush);
        p->setRenderHint(QPainter::Antialiasing);
        QPainterPath path;
        switch (tool_) {
        case WorkspaceTool::Open:
            path.moveTo(2, 16); path.lineTo(2, 4); path.lineTo(8, 4); path.lineTo(10, 6); path.lineTo(16, 6);
            path.lineTo(16, 8); path.moveTo(2, 16); path.lineTo(5, 9); path.lineTo(18, 9);
            path.lineTo(15, 16); path.closeSubpath();
            break;
        case WorkspaceTool::Crop:
            path.moveTo(5, 2); path.lineTo(5, 15); path.lineTo(18, 15);
            path.moveTo(2, 5); path.lineTo(15, 5); path.lineTo(15, 18);
            break;
        case WorkspaceTool::Curve:
            path.moveTo(3, 3); path.lineTo(3, 17); path.lineTo(17, 17);
            path.moveTo(5, 14); path.cubicTo(12, 14, 8, 5, 17, 4);
            break;
        case WorkspaceTool::Lock:
            p->drawRoundedRect(QRectF(4, 8, 12, 10), 2, 2);
            path.moveTo(6.5, 8);
            path.lineTo(6.5, 6);
            path.cubicTo(6.5, 1, 13.5, 1, 13.5, 6);
            path.lineTo(13.5, 8);
            path.moveTo(10, 12);
            path.lineTo(10, 14);
            break;
        case WorkspaceTool::Pixel:
            p->drawRect(QRectF(2.5, 2.5, 15, 15));
            path.moveTo(7.5, 3); path.lineTo(7.5, 17); path.moveTo(12.5, 3); path.lineTo(12.5, 17);
            path.moveTo(3, 7.5); path.lineTo(17, 7.5); path.moveTo(3, 12.5); path.lineTo(17, 12.5);
            p->fillRect(QRectF(8, 8, 4, 4), p->pen().color());
            break;
        }
        p->drawPath(path);
        p->restore();
    }

  private:
    WorkspaceTool tool_;
};
inline QIcon toolIcon(WorkspaceTool tool) { return QIcon(new WorkspaceIcon(tool)); }
}

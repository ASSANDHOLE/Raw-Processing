// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "crop_overlay.hpp"
#include "viewport.hpp"
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <cmath>
namespace rawdev::gui {
QPointF CropOverlay::normalized(QPointF widget) const {
    const auto p = view_.imageAt(widget);
    const auto size = view_.imageSize();
    return {std::clamp(p.x() / size.width, 0., 1.), std::clamp(p.y() / size.height, 0., 1.)};
}
QRectF CropOverlay::widgetRect() const {
    const auto size = view_.imageSize();
    return QRectF(view_.widgetAt({rect_.left() * size.width, rect_.top() * size.height}),
                  view_.widgetAt({rect_.right() * size.width, rect_.bottom() * size.height}))
        .normalized();
}
void CropOverlay::begin(QRectF value) {
    active_ = true;
    down_ = false;
    aspect_ = 0;
    setRectangle(value, false);
    history_ = {rect_};
    history_index_ = 0;
}
void CropOverlay::end() {
    active_ = false;
    down_ = false;
    history_.clear();
    view_.update();
}
void CropOverlay::setRectangle(QRectF value, bool save) {
    const auto size = view_.imageSize();
    value = value.normalized();
    const double ratio = aspect_ ? aspect_ * size.height / std::max(1, size.width) : 0;
    const bool valid = QRectF(0, 0, 1, 1).contains(value) &&
                       float(value.right()) - float(value.left()) >= .001f &&
                       float(value.bottom()) - float(value.top()) >= .001f;
    if (valid && (!ratio || std::abs(value.width() / value.height() - ratio) < ratio * 1e-9))
        rect_ = value; // Preserve valid snapshots exactly, including a reopened crop.
    else {
        // Leave enough room for endpoint rounding when stored as float project coordinates.
        double w = std::max(value.width(), std::max(.001001, 1. / std::max(1, size.width)));
        double h = std::max(value.height(), std::max(.001001, 1. / std::max(1, size.height)));
        if (ratio) {
            if (w / h > ratio)
                h = w / ratio;
            else
                w = h * ratio;
        }
        const double scale = std::min({1., 1. / w, 1. / h});
        w *= scale;
        h *= scale;
        rect_ = {std::clamp(value.center().x() - w / 2, 0., 1. - w),
                 std::clamp(value.center().y() - h / 2, 0., 1. - h), w, h};
    }
    if (save)
        remember();
    emit view_.cropChanged(rect_);
    view_.update();
}
void CropOverlay::remember() {
    if (!history_.empty() && history_[history_index_] == rect_)
        return;
    history_.resize(history_index_ + 1);
    history_.push_back(rect_);
    ++history_index_;
}
void CropOverlay::setAspect(double ratio) {
    aspect_ = std::isfinite(ratio) && ratio > 0 ? ratio : 0;
    if (!aspect_ || !active_)
        return;
    const auto size = view_.imageSize();
    const double r = aspect_ * size.height / size.width;
    const auto c = rect_.center();
    double w = rect_.width(), h = rect_.height();
    if (w / h > r)
        w = h * r;
    else
        h = w / r;
    setRectangle({c.x() - w / 2, c.y() - h / 2, w, h});
}
int CropOverlay::hit(QPointF p) const {
    const auto r = widgetRect();
    constexpr double slop = 9;
    if (!r.adjusted(-slop, -slop, slop, slop).contains(p))
        return 0;
    int e = 0;
    if (std::abs(p.x() - r.left()) <= slop)
        e |= 1;
    else if (std::abs(p.x() - r.right()) <= slop)
        e |= 2;
    if (std::abs(p.y() - r.top()) <= slop)
        e |= 4;
    else if (std::abs(p.y() - r.bottom()) <= slop)
        e |= 8;
    return e;
}
bool CropOverlay::press(QMouseEvent *e) {
    if (!active_ || !view_.overlaysVisible() || e->button() != Qt::LeftButton)
        return false;
    original_ = rect_;
    widget_start_ = e->position();
    moved_ = false;
    start_ = normalized(e->position());
    edges_ = hit(e->position());
    down_ = true;
    drag_ = edges_ ? Drag::Resize : widgetRect().contains(e->position()) ? Drag::Move : Drag::New;
    view_.setFocus();
    return true;
}
QRectF CropOverlay::fromCorner(QPointF anchor, QPointF point) const {
    const auto size = view_.imageSize();
    const double sx = point.x() < anchor.x() ? -1 : 1, sy = point.y() < anchor.y() ? -1 : 1;
    double w = std::max(1. / size.width, std::abs(point.x() - anchor.x()));
    double h = std::max(1. / size.height, std::abs(point.y() - anchor.y()));
    if (aspect_) {
        const double r = aspect_ * size.height / size.width;
        if (w / h > r)
            h = w / r;
        else
            w = h * r;
    }
    const double maxw = sx < 0 ? anchor.x() : 1 - anchor.x(), maxh = sy < 0 ? anchor.y() : 1 - anchor.y();
    const double scale = std::min({1., maxw / w, maxh / h});
    w *= scale;
    h *= scale;
    return QRectF(anchor, anchor + QPointF(sx * w, sy * h)).normalized();
}
void CropOverlay::updateDrag(QPointF widget) {
    const auto p = normalized(widget);
    if (drag_ == Drag::Move) {
        const auto delta = p - start_;
        setRectangle({std::clamp(original_.x() + delta.x(), 0., 1. - original_.width()),
                      std::clamp(original_.y() + delta.y(), 0., 1. - original_.height()), original_.width(),
                      original_.height()},
                     false);
        return;
    }
    if (drag_ == Drag::New) {
        setRectangle(fromCorner(start_, p), false);
        return;
    }
    const auto size = view_.imageSize();
    if (aspect_ && (edges_ & 3) && (edges_ & 12)) {
        const QPointF anchor((edges_ & 1) ? original_.right() : original_.left(),
                             (edges_ & 4) ? original_.bottom() : original_.top());
        setRectangle(fromCorner(anchor, p), false);
        return;
    }
    auto r = original_;
    if (edges_ & 1)
        r.setLeft(std::clamp(p.x(), 0., r.right() - 1. / size.width));
    if (edges_ & 2)
        r.setRight(std::clamp(p.x(), r.left() + 1. / size.width, 1.));
    if (edges_ & 4)
        r.setTop(std::clamp(p.y(), 0., r.bottom() - 1. / size.height));
    if (edges_ & 8)
        r.setBottom(std::clamp(p.y(), r.top() + 1. / size.height, 1.));
    if (aspect_) {
        const auto c = original_.center();
        const double ratio = aspect_ * size.height / size.width;
        if (edges_ & 3) {
            double w = std::min(r.width(), 2 * std::min(c.y(), 1 - c.y()) * ratio), h = w / ratio;
            r = {edges_ & 1 ? original_.right() - w : original_.left(), c.y() - h / 2, w, h};
        } else {
            double h = std::min(r.height(), 2 * std::min(c.x(), 1 - c.x()) / ratio), w = h * ratio;
            r = {c.x() - w / 2, edges_ & 4 ? original_.bottom() - h : original_.top(), w, h};
        }
    }
    setRectangle(r, false);
}
bool CropOverlay::move(QMouseEvent *e) {
    if (!active_ || !view_.overlaysVisible())
        return false;
    if (down_ && (moved_ || (e->position() - widget_start_).manhattanLength() >= 3)) {
        moved_ = true;
        updateDrag(e->position());
    }
    const auto h = hit(e->position());
    view_.setCursor(h == 5 || h == 10                      ? Qt::SizeFDiagCursor
                    : h == 6 || h == 9                     ? Qt::SizeBDiagCursor
                    : h & 3                                ? Qt::SizeHorCursor
                    : h & 12                               ? Qt::SizeVerCursor
                    : widgetRect().contains(e->position()) ? Qt::SizeAllCursor
                                                           : Qt::CrossCursor);
    return true;
}
bool CropOverlay::release(QMouseEvent *e) {
    if (!active_ || !down_ || e->button() != Qt::LeftButton)
        return false;
    if (moved_ || (e->position() - widget_start_).manhattanLength() >= 3)
        updateDrag(e->position());
    down_ = false;
    remember();
    return true;
}
void CropOverlay::pause() {
    if (down_) {
        down_ = false;
        setRectangle(original_, false);
    }
}
bool CropOverlay::key(QKeyEvent *e, bool shortcut) {
    if (!active_)
        return false;
    const bool undo = e->matches(QKeySequence::Undo), redo = e->matches(QKeySequence::Redo);
    if (!undo && !redo && e->key() != Qt::Key_Escape && e->key() != Qt::Key_Return &&
        e->key() != Qt::Key_Enter)
        return false;
    e->accept();
    if (shortcut)
        return true;
    if (e->key() == Qt::Key_Escape) {
        if (down_)
            pause();
        else
            emit view_.cropCancelled();
    } else if (undo || redo) {
        pause();
        const int next = history_index_ + (undo ? -1 : 1);
        if (next >= 0 && next < int(history_.size())) {
            history_index_ = next;
            setRectangle(history_[next], false);
        }
    } else
        emit view_.cropAccepted();
    return true;
}
void CropOverlay::paint(QPainter &p) {
    if (!active_ || !view_.overlaysVisible())
        return;
    const auto size = view_.imageSize();
    const auto r = widgetRect();
    const QRectF photo(view_.widgetAt({0, 0}), view_.widgetAt({double(size.width), double(size.height)}));
    p.save();
    p.setClipRect(view_.rect());
    QPainterPath shade;
    shade.addRect(photo);
    shade.addRect(r);
    shade.setFillRule(Qt::OddEvenFill);
    p.fillPath(shade, QColor(0, 0, 0, 135));
    view_.paintGrid(p, r, view_.gridDivisions(true));
    p.setPen(QPen(QColor("#a9d7ff"), 1.5));
    p.setBrush(Qt::NoBrush);
    p.drawRect(r);
    p.setBrush(QColor("#a9d7ff"));
    for (auto point : {r.topLeft(), r.topRight(), r.bottomLeft(), r.bottomRight(),
                       QPointF(r.center().x(), r.top()), QPointF(r.center().x(), r.bottom()),
                       QPointF(r.left(), r.center().y()), QPointF(r.right(), r.center().y())})
        p.drawRect(QRectF(point - QPointF(4, 4), QSizeF(8, 8)));
    const int w =
        int(std::ceil(float(rect_.right()) * size.width)) - int(std::floor(float(rect_.left()) * size.width));
    const int h = int(std::ceil(float(rect_.bottom()) * size.height)) -
                  int(std::floor(float(rect_.top()) * size.height));
    QRectF label(r.left() + 8, r.top() + 8, 175, 24);
    p.fillRect(label, QColor(0, 0, 0, 180));
    p.setPen(Qt::white);
    p.drawText(label, Qt::AlignCenter, QString("%1 × %2 px").arg(w).arg(h));
    p.restore();
}
}

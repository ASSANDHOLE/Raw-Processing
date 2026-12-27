// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "gradient_editor.hpp"
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <cmath>
namespace rawdev::gui {
GradientEditor::GradientEditor(const MaskShape &s, QWidget *parent) : QWidget(parent), shape_(s) {
    setObjectName("gradientPlot");
    setAccessibleName(tr("Gradient position and strength"));
    setMinimumSize(360, 200);
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::CrossCursor);
    reset();
    if (!s.gradient_stops.empty())
        shape_ = s;
    else if (s.gradient_midpoint != .5f)
        shape_.gradient_stops.insert(shape_.gradient_stops.begin() + 1, {s.gradient_midpoint, .5f});
}
QRectF GradientEditor::graph() const {
    return QRectF(rect()).adjusted(44, 13, -15, -31);
}
QPointF GradientEditor::pos(MaskPoint p) const {
    const auto box = graph();
    return {box.left() + p.x * box.width(), box.bottom() - p.y * box.height()};
}
void GradientEditor::reset() {
    shape_.gradient_stops = {{0, 0}, {1, 1}};
    selected_ = 0;
    dragging_ = false;
    update();
    emit changed();
}
void GradientEditor::paintEvent(QPaintEvent *) {
    QPainter p(this);
    const auto box = graph();
    p.fillRect(box, QColor("#191c20"));
    for (int i = 0; i <= 4; ++i) {
        const float t = i * .25f;
        p.setPen(QColor("#444950"));
        p.drawLine(pos({0, t}), pos({1, t}));
        p.drawLine(pos({t, 0}), pos({t, 1}));
        p.setPen(palette().color(QPalette::Text));
        p.drawText(QRectF(0, pos({0, t}).y() - 10, 38, 20), Qt::AlignRight | Qt::AlignVCenter,
                   QString::number(i * 25) + "%");
        p.drawText(QRectF(pos({t, 0}).x() - 25, box.bottom() + 6, 50, 20), Qt::AlignCenter,
                   QString::number(i * 25) + "%");
    }
    p.setRenderHint(QPainter::Antialiasing);
    QPainterPath line;
    for (int i = 0; i <= 512; ++i) {
        const float t = i / 512.f;
        const auto pt = pos({t, gradient_strength(shape_, t)});
        if (!i)
            line.moveTo(pt);
        else
            line.lineTo(pt);
    }
    auto area = line;
    area.lineTo(box.bottomRight());
    area.lineTo(box.bottomLeft());
    area.closeSubpath();
    p.fillPath(area, QColor(43, 166, 231, 55));
    p.setPen(QPen(QColor("#69ccff"), 2));
    p.drawPath(line);
    for (int i = 0; i < int(shape_.gradient_stops.size()); ++i) {
        p.setPen(QPen(QColor("#101418"), 1.5));
        p.setBrush(i == selected_ ? QColor("#ffba67") : Qt::white);
        p.drawEllipse(pos(shape_.gradient_stops[i]), 6, 6);
    }
}
void GradientEditor::setPoint(double x, double y) {
    auto &v = shape_.gradient_stops;
    if (selected_ < 0 || selected_ >= int(v.size()))
        return;
    auto &point = v[selected_];
    if (selected_ && selected_ + 1 < int(v.size()))
        point.x = std::clamp(float(x), v[selected_ - 1].x + .001f, v[selected_ + 1].x - .001f);
    point.y = std::clamp(float(y), 0.f, 1.f);
    update();
    emit changed();
}
void GradientEditor::removePoint() {
    auto &v = shape_.gradient_stops;
    if (selected_ <= 0 || selected_ + 1 >= int(v.size()))
        return;
    v.erase(v.begin() + selected_);
    --selected_;
    dragging_ = false;
    update();
    emit changed();
}
void GradientEditor::mousePressEvent(QMouseEvent *e) {
    if (e->button() != Qt::LeftButton && e->button() != Qt::RightButton)
        return;
    auto &v = shape_.gradient_stops;
    const auto point = e->position();
    float best = 11;
    int idx = -1;
    for (int i = 0; i < int(v.size()); ++i) {
        const auto d = QLineF(pos(v[i]), point).length();
        if (d < best) {
            best = float(d);
            idx = i;
        }
    }
    if (e->button() == Qt::RightButton) {
        if (idx > 0 && idx + 1 < int(v.size())) {
            selected_ = idx;
            removePoint();
        }
        return;
    }
    if (idx < 0) {
        const auto box = graph();
        if (!box.contains(point) || v.size() >= 16)
            return;
        const float t = float((point.x() - box.left()) / box.width());
        auto it = std::lower_bound(v.begin(), v.end(), t, [](auto p, float value) { return p.x < value; });
        if (it == v.begin() || it == v.end() || it->x - t < .001f || t - it[-1].x < .001f)
            return;
        idx = int(it - v.begin());
        v.insert(it, {t, float((box.bottom() - point.y()) / box.height())});
    }
    selected_ = idx;
    dragging_ = true;
    update();
    emit changed();
}
void GradientEditor::mouseMoveEvent(QMouseEvent *e) {
    if (!dragging_)
        return;
    const auto p = e->position();
    const auto box = graph();
    setPoint((p.x() - box.left()) / box.width(), (box.bottom() - p.y()) / box.height());
}
void GradientEditor::mouseReleaseEvent(QMouseEvent *) {
    dragging_ = false;
}
void GradientEditor::keyPressEvent(QKeyEvent *e) {
    if (e->key() == Qt::Key_Delete || e->key() == Qt::Key_Backspace)
        removePoint();
    else
        QWidget::keyPressEvent(e);
}
}

// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "mask_overlay.hpp"
#include "viewport.hpp"
#include <QBitmap>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPathStroker>
#include <QRegion>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace rawdev::gui {
namespace {
MaskPoint centerOf(const MaskShape &s) {
    const auto a = s.points.front(), b = s.points.back();
    return {(a.x + b.x) * .5f, (a.y + b.y) * .5f};
}
MaskPoint rotated(const MaskShape &s, MaskPoint p) {
    if (!s.rotation)
        return p;
    const auto origin = centerOf(s);
    const auto [c, sn] = ellipse_axis(s.rotation);
    const float dx = p.x - origin.x, dy = p.y - origin.y;
    return {origin.x + dx*c - dy*sn, origin.y + dx*sn + dy*c};
}
std::vector<MaskPoint> handles(const MaskShape &s) {
    if (s.kind == "brush")
        return {};
    if ((s.kind == "rectangle" || s.kind == "ellipse" || s.kind == "raster") && s.points.size() == 2) {
        const auto a = s.points[0], b = s.points[1];
        return {rotated(s, a), rotated(s, b), rotated(s, {a.x, b.y}), rotated(s, {b.x, a.y})};
    }
    return s.points;
}
MaskPoint gradientPoint(const MaskShape &shape, float t) {
    const auto a = shape.points.front(), b = shape.points.back();
    return {std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t)};
}
MaskPoint snapped(MaskPoint fixed, MaskPoint point) {
    const double x = point.x - fixed.x, y = point.y - fixed.y;
    const double step = std::numbers::pi / 12;
    const double angle = std::round(std::atan2(y, x) / step) * step;
    const double radius = std::hypot(x, y);
    return {float(fixed.x + radius * std::cos(angle)), float(fixed.y + radius * std::sin(angle))};
}
void resizeEllipse(MaskShape &shape, int vertex, MaskPoint pointer) {
    // Fix the diagonal corner in the authored plane. Store the new two
    // corners in the local axes of the ellipse about its new center.
    const auto fixed = handles(shape).at(vertex ^ 1);
    const auto [c, sn] = ellipse_axis(shape.rotation);
    const float dx = (pointer.x - fixed.x) * .5f, dy = (pointer.y - fixed.y) * .5f;
    const float cx = fixed.x + dx, cy = fixed.y + dy;
    const float x = (dx*c + dy*sn) * (vertex == 0 || vertex == 2 ? 1 : -1);
    const float y = (dy*c - dx*sn) * (vertex == 0 || vertex == 3 ? 1 : -1);
    shape.points = {{cx+x, cy+y}, {cx-x, cy-y}};
}
}
MaskPoint MaskOverlay::sensor(const MaskShape &shape, QPointF p) const {
    auto q = view_.imageAt(p);
    const auto size = view_.imageSize();
    q.setX(std::clamp(q.x(), 0., double(size.width)));
    q.setY(std::clamp(q.y(), 0., double(size.height)));
    if (geometry_) {
        auto space =
            shape.anchored ? shape.space : MaskSpace{geometry_->space().lens, geometry_->space().ca, {}, 0};
        const auto s = geometry_->into(space, {q.x(), q.y()});
        return {float(s[0]), float(s[1])};
    }
    const auto s = display_to_sensor({q.x(), q.y()}, view_.source_width_, view_.source_height_, view_.flip_);
    return {float(s.x), float(s.y)};
}
QPointF MaskOverlay::widget(const MaskShape &shape, MaskPoint p) const {
    if (geometry_) {
        auto space =
            shape.anchored ? shape.space : MaskSpace{geometry_->space().lens, geometry_->space().ca, {}, 0};
        const auto q = geometry_->outof(space, {p.x, p.y});
        return view_.widgetAt({q[0], q[1]});
    }
    const auto q = sensor_to_display({p.x, p.y}, view_.source_width_, view_.source_height_, view_.flip_);
    return view_.widgetAt({q.x, q.y});
}
std::optional<MaskOverlay::RotationHandle> MaskOverlay::rotationHandle(const MaskShape &s, int side) const {
    if (s.kind != "ellipse" || s.points.size() != 2)
        return {};
    const auto mid = centerOf(s);
    const auto center = widget(s, mid);
    const auto a = s.points[0], b = s.points[1];
    const float rx = std::abs(a.x - b.x) * .5f, ry = std::abs(a.y - b.y) * .5f;
    const MaskPoint ends[]{{mid.x, mid.y - ry}, {mid.x, mid.y + ry},
                           {mid.x + rx, mid.y}, {mid.x - rx, mid.y}};
    const auto visible = view_.frameRect().intersected(view_.rect()).adjusted(11, 11, -11, -11);
    for (int i = 0; i < 4; ++i) {
        if (side >= 0 && i != side)
            continue;
        const auto edge = widget(s, rotated(s, ends[i]));
        const QLineF radius(center, edge);
        if (radius.length() < .01)
            continue;
        const auto tip = edge + (edge - center) * (28. / radius.length());
        if (side >= 0 || visible.contains(tip))
            return RotationHandle{{edge, tip}, i};
    }
    return {};
}
QPainterPath MaskOverlay::path(const MaskShape &s) const {
    QPainterPath source;
    if (s.points.empty())
        return source;
    const QPointF a(s.points.front().x, s.points.front().y), b(s.points.back().x, s.points.back().y);
    if (s.kind == "raster" && s.raster.pixels) {
        auto found = raster_paths_.find(s.raster.pixels);
        if (found == raster_paths_.end()) {
            QImage mono(s.raster.width, s.raster.height, QImage::Format_Mono);
            mono.setColorTable({qRgb(255, 255, 255), qRgb(0, 0, 0)});
            mono.fill(0);
            for (int y = 0; y < mono.height(); ++y)
                for (int x = 0; x < mono.width(); ++x)
                    if ((*s.raster.pixels)[y * mono.width() + x] >= 128)
                        mono.setPixel(x, y, 1);
            QPainterPath pixels;
            pixels.addRegion(QRegion(QBitmap::fromImage(mono)));
            found = raster_paths_.emplace(s.raster.pixels, pixels.simplified()).first;
        }
        QTransform transform;
        transform.translate(a.x(), a.y());
        transform.scale((b.x() - a.x()) / s.raster.width, (b.y() - a.y()) / s.raster.height);
        source = transform.map(found->second);
    } else if (s.kind == "rectangle")
        source.addRect(QRectF(a, b).normalized());
    else if (s.kind == "ellipse") {
        source.addEllipse(QRectF(a, b).normalized());
        if (s.rotation != 0) {
            const auto c = centerOf(s);
            QTransform transform;
            transform.translate(c.x, c.y).rotate(s.rotation).translate(-c.x, -c.y);
            source = transform.map(source);
        }
    } else {
        source.moveTo(a);
        for (size_t i = 1; i < s.points.size(); ++i)
            source.lineTo(s.points[i].x, s.points[i].y);
        if (s.kind == "polygon")
            source.closeSubpath();
        if (s.kind == "brush") {
            if (s.points.size() == 1)
                source.addEllipse(a, s.radius, s.radius);
            else {
                QPainterPathStroker stroke;
                stroke.setWidth(2 * s.radius);
                stroke.setCapStyle(Qt::RoundCap);
                stroke.setJoinStyle(Qt::RoundJoin);
                source = stroke.createStroke(source);
            }
        }
    }
    QPainterPath projected;
    projected.setFillRule(source.fillRule());
    const double flatten = std::max(1., view_.zoom_ / view_.devicePixelRatioF());
    QTransform t;
    t.scale(flatten, flatten);
    for (const auto &polygon : source.toSubpathPolygons(t)) {
        if (polygon.empty())
            continue;
        auto previous = polygon.front() / flatten;
        projected.moveTo(widget(s, {float(previous.x()), float(previous.y())}));
        for (int i = 1; i < polygon.size(); ++i) {
            const auto next = polygon[i] / flatten;
            const int steps = std::max(
                1, int(std::ceil(QLineF(previous, next).length() / std::max(4., 32. / std::sqrt(flatten)))));
            for (int j = 1; j <= steps; ++j) {
                const auto p = previous + (next - previous) * (double(j) / steps);
                projected.lineTo(widget(s, {float(p.x()), float(p.y())}));
            }
            previous = next;
        }
        if (s.kind != "linear")
            projected.closeSubpath();
    }
    return projected;
}
void MaskOverlay::set(std::vector<CanvasMask> shapes, int group, int selected, bool enabled, bool fill, MaskPreview preview) {
    preview_ = preview;
    shapes_ = std::move(shapes);
    outlines_.clear();
    std::erase_if(raster_paths_, [&](const auto &v) {
        return std::none_of(shapes_.begin(), shapes_.end(),
                            [&](const auto &m) { return m.shape.raster.pixels == v.first; });
    });
    group_ = group;
    selected_ = selected;
    fill_ = fill;
    if (enabled_ && !enabled)
        clear();
    enabled_ = enabled;
    if (drag_id_ && std::any_of(shapes_.begin(), shapes_.end(), [&](const auto &m) {
            return m.group == drag_group_ && m.shape.id == drag_id_ && !m.visible;
        }))
        pauseInteraction();
    if (drag_id_ && std::none_of(shapes_.begin(), shapes_.end(), [&](const auto &m) {
            return m.group == drag_group_ && m.shape.id == drag_id_;
        }))
        clear();
    view_.invalidateGuides();
}
void MaskOverlay::tool(const QString &kind, float radius, float softness) {
    clear();
    tool_ = kind;
    radius_ = radius;
    softness_ = softness;
    view_.setCursor(kind.isEmpty() ? Qt::OpenHandCursor : Qt::CrossCursor);
}
void MaskOverlay::clear() {
    draft_ = {};
    undone_.clear();
    down_ = false;
    drag_id_ = 0;
    vertex_ = rotation_side_ = -1;
    tool_.clear();
    view_.invalidateGuides();
}
void MaskOverlay::pauseInteraction() {
    down_ = false;
    drag_id_ = 0;
    hover_id_ = hover_group_ = 0;
    vertex_ = rotation_side_ = -1;
    // A half-drawn polygon can resume when overlays return. Mouse drags are cancelled.
    if (draft_.kind != "polygon") {
        draft_ = {};
        undone_.clear();
    }
    view_.invalidateGuides();
}
MaskOverlay::Outline &MaskOverlay::outline(const CanvasMask &mask) const {
    auto &cached = outlines_[{mask.group, mask.shape.id}];
    const double scale = view_.zoom_ / view_.devicePixelRatioF();
    const QSize size(view_.source_width_, view_.source_height_);
    if (cached.scale != scale || cached.sensorSize != size || cached.flip != view_.flip_) {
        cached = {path(mask.shape), std::nullopt, view_.widgetAt({0, 0}), scale, size, view_.flip_};
    }
    return cached;
}
MaskOverlay::Hit MaskOverlay::hit(QPointF p) const {
    if (!view_.overlaysVisible() || !enabled_ || !tool_.isEmpty() || !view_.frameRect().contains(p))
        return {};
    const auto check = [&](const CanvasMask &m, bool selected) -> Hit {
        if (!m.visible)
            return {};
        if (selected) {
            if (const auto rotate = rotationHandle(m.shape); rotate && QLineF(rotate->arm.p2(), p).length() <= 12)
                return {m.group, m.shape.id, -1, false, rotate->side};
        }
        const auto points = handles(m.shape);
        for (size_t i = 0; i < points.size(); ++i)
            if (QLineF(widget(m.shape, points[i]), p).length() <= 10)
                return {m.group, m.shape.id, int(i), false};
        if (selected && m.shape.kind == "linear" && !m.shape.gradient_stops.empty()) {
            for (size_t i=1; i+1<m.shape.gradient_stops.size(); ++i)
                if (QLineF(widget(m.shape,gradientPoint(m.shape,m.shape.gradient_stops[i].x)),p).length() <= 9)
                    return {m.group,m.shape.id,int(i)+2,false};
        } else if (selected && m.shape.kind == "linear" && m.shape.points.size() == 2) {
            const auto mid = widget(m.shape, gradientPoint(m.shape, m.shape.gradient_midpoint));
            if (QLineF(mid, p).length() <= 10)
                return {m.group, m.shape.id, 2, false};
        }
        auto &cached = outline(m);
        const auto point = p - (view_.widgetAt({0, 0}) - cached.origin);
        const auto bounds = cached.path.boundingRect();
        if (!bounds.adjusted(-10, -10, 10, 10).contains(point))
            return {};
        if ((selected || m.group == 0) && cached.path.contains(point))
            return {m.group, m.shape.id, -1, false};
        if (selected && QLineF(bounds.center(), point).length() <= 10)
            return {m.group, m.shape.id, -1, false};
        if (!cached.pickBand) {
            QPainterPathStroker stroke;
            stroke.setWidth(14);
            cached.pickBand = stroke.createStroke(cached.path);
        }
        if (cached.pickBand->contains(point))
            return {m.group, m.shape.id, -1, true};
        return {};
    };
    for (const auto &m : shapes_)
        if (m.group == group_ && m.shape.id == selected_) {
            const auto h = check(m, true);
            if (h.id)
                return h;
        }
    for (auto it = shapes_.rbegin(); it != shapes_.rend(); ++it) {
        const auto h = check(*it, false);
        if (h.id)
            return h;
    }
    return {};
}
bool MaskOverlay::press(QMouseEvent *e) {
    if (!view_.overlaysVisible() || !enabled_ || !view_.source_width_ || e->button() != Qt::LeftButton)
        return false;
    cursor_ = e->position();
    start_ = cursor_;
    if (!tool_.isEmpty()) {
        if (draft_.points.empty() && geometry_) {
            draft_.anchored = true;
            draft_.space = geometry_->space();
        }
        const auto p = sensor(draft_, cursor_);
        if (tool_ == "polygon") {
            if (draft_.points.size() >= 3 &&
                QLineF(widget(draft_, draft_.points.front()), cursor_).length() <= 14)
                finish();
            else if (draft_.points.size() < 512) {
                draft_.kind = "polygon";
                if (draft_.points.empty() ||
                    QLineF(widget(draft_, draft_.points.back()), cursor_).length() > 2) {
                    undone_.clear();
                    draft_.points.push_back(p);
                }
            }
        } else {
            draft_ = {};
            if (geometry_) {
                draft_.anchored = true;
                draft_.space = geometry_->space();
            }
            draft_.kind = tool_.toStdString();
            draft_.radius = radius_;
            if (tool_ == "brush")
                draft_.feather = radius_ * softness_ / 100;
            draft_.points = {p};
            if (tool_ != "brush")
                draft_.points.push_back(p);
            down_ = true;
        }
        view_.setFocus();
        view_.invalidateGuides();
        return true;
    }
    const auto h = hit(cursor_);
    if (!h.id)
        return false;
    for (const auto &m : shapes_)
        if (m.group == h.group && m.shape.id == h.id)
            original_ = live_ = m.shape;
    group_ = drag_group_ = h.group;
    selected_ = drag_id_ = h.id;
    vertex_ = h.vertex;
    rotation_side_ = h.rotationSide;
    down_ = true;
    emit view_.maskSelected(group_, selected_);
    view_.setFocus();
    view_.setCursor(rotation_side_ >= 0 ? Qt::ClosedHandCursor :
                    vertex_ >= 0 ? Qt::CrossCursor : Qt::SizeAllCursor);
    view_.invalidateGuides();
    return true;
}
bool MaskOverlay::move(QMouseEvent *e) {
    if (!view_.overlaysVisible() || !enabled_)
        return false;
    cursor_ = e->position();
    if (down_) {
        const auto p = sensor(drag_id_ ? original_ : draft_, cursor_);
        if (drag_id_) {
            live_ = original_;
            if (rotation_side_ >= 0) {
                const auto mid = centerOf(original_);
                const auto from = sensor(original_, start_);
                const double ax = from.x - mid.x, ay = from.y - mid.y;
                const double bx = p.x - mid.x, by = p.y - mid.y;
                if (ax*ax + ay*ay > 1e-10 && bx*bx + by*by > 1e-10 && cursor_ != start_) {
                    const double delta = std::atan2(ax*by - ay*bx, ax*bx + ay*by);
                    double degrees = original_.rotation + delta * 180. / std::numbers::pi;
                    const double step = e->modifiers().testFlag(Qt::ShiftModifier) ? 15. : .1;
                    live_.rotation = float(std::remainder(std::round(degrees / step) * step, 360.));
                }
            } else if (vertex_ >= 0 && live_.kind == "linear") {
                if (vertex_ >= 2) {
                    const auto a = original_.points[0], b = original_.points[1];
                    const float dx = b.x - a.x, dy = b.y - a.y;
                    const float t = ((p.x - a.x) * dx + (p.y - a.y) * dy) / std::max(dx*dx + dy*dy, 1e-12f);
                    if (cursor_ != start_) {
                        if (vertex_ == 2)
                            live_.gradient_midpoint = std::clamp(t, .05f, .95f);
                        else {
                            const int k = vertex_-2;
                            auto &v = live_.gradient_stops;
                            if (k>0 && k+1<int(v.size()))
                                v[k].x = std::clamp(t,v[k-1].x+.001f,v[k+1].x-.001f);
                        }
                    }
                } else {
                    live_.points[vertex_] = e->modifiers().testFlag(Qt::ShiftModifier)
                        ? snapped(original_.points[vertex_ ^ 1], p) : p;
                }
            } else if (vertex_ >= 0 && live_.kind == "ellipse") {
                if (cursor_ != start_)
                    resizeEllipse(live_, vertex_, p);
            } else if (vertex_ >= 0) {
                if ((live_.kind == "rectangle" || live_.kind == "raster") &&
                    vertex_ >= 2) {
                    if (vertex_ == 2) {
                        live_.points[0].x = p.x;
                        live_.points[1].y = p.y;
                    } else {
                        live_.points[1].x = p.x;
                        live_.points[0].y = p.y;
                    }
                } else
                    live_.points[size_t(vertex_)] = p;
            } else {
                const auto a = sensor(original_, start_);
                float dx = p.x - a.x, dy = p.y - a.y;
                float loX = 1e9f, loY = 1e9f, hiX = 0, hiY = 0;
                for (const auto &v : original_.points) {
                    loX = std::min(loX, v.x);
                    hiX = std::max(hiX, v.x);
                    loY = std::min(loY, v.y);
                    hiY = std::max(hiY, v.y);
                }
                if (!geometry_) {
                    dx = std::clamp(dx, -loX, float(view_.source_width_) - hiX);
                    dy = std::clamp(dy, -loY, float(view_.source_height_) - hiY);
                }
                for (auto &v : live_.points) {
                    v.x += dx;
                    v.y += dy;
                }
            }
        } else if (draft_.kind == "brush") {
            if (draft_.points.size() < 512 &&
                QLineF(widget(draft_, draft_.points.back()), cursor_).length() >= 3)
                draft_.points.push_back(p);
        } else if (!draft_.points.empty())
            draft_.points.back() = draft_.kind == "linear" && e->modifiers().testFlag(Qt::ShiftModifier)
                                       ? snapped(draft_.points.front(), p) : p;
        view_.invalidateGuides();
        return true;
    }
    if (!tool_.isEmpty()) {
        view_.setCursor(Qt::CrossCursor);
        view_.invalidateGuides();
        return true;
    }
    const auto h = hit(cursor_);
    if (h.id != hover_id_ || h.group != hover_group_) {
        hover_id_ = h.id;
        hover_group_ = h.group;
        view_.invalidateGuides();
    }
    if (h.id) {
        view_.setCursor(h.rotationSide >= 0 ? Qt::OpenHandCursor :
                        h.vertex >= 0 ? Qt::CrossCursor : Qt::SizeAllCursor);
        return true;
    }
    return false;
}
bool MaskOverlay::release(QMouseEvent *e) {
    if (!view_.overlaysVisible() || !enabled_ || e->button() != Qt::LeftButton)
        return false;
    if (!down_)
        return !tool_.isEmpty();
    move(e);
    if (drag_id_) {
        const auto id = drag_id_, group = drag_group_;
        auto shape = live_;
        down_ = false;
        drag_id_ = 0;
        if (rotation_side_ >= 0)
            view_.setCursor(Qt::OpenHandCursor);
        rotation_side_ = -1;
        try {
            validate_mask(shape, view_.source_width_, view_.source_height_);
            if (shape != original_)
                emit view_.maskGeometryChanged(group, id, shape);
        } catch (const std::exception &) {
        }
    } else
        finish();
    down_ = false;
    view_.invalidateGuides();
    return true;
}
bool MaskOverlay::hasOverlay() const {
    return enabled_ && ((fill_ && preview_.whole) || !tool_.isEmpty() || !draft_.points.empty() ||
           std::any_of(shapes_.begin(), shapes_.end(), [](const auto &s) { return s.visible; }));
}
void MaskOverlay::finish() {
    auto s = draft_;
    try {
        validate_mask(s, view_.source_width_, view_.source_height_);
    } catch (const std::exception &) {
        return;
    }
    clear();
    emit view_.maskCreated(s);
    emit view_.maskToolFinished();
}
bool MaskOverlay::key(QKeyEvent *e, bool shortcut) {
    if (!view_.overlaysVisible())
        return false;
    const bool drawing = !tool_.isEmpty() || down_;
    if (!drawing)
        return false;
    const bool undo =
        e->matches(QKeySequence::Undo) || e->key() == Qt::Key_Backspace || e->key() == Qt::Key_Delete;
    const bool finishKey = e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter;
    const bool redo = e->matches(QKeySequence::Redo);
    if (!undo && !redo && !finishKey && e->key() != Qt::Key_Escape)
        return false;
    if (shortcut) {
        e->accept();
        return true;
    }
    if (e->key() == Qt::Key_Escape) {
        clear();
        emit view_.maskToolFinished();
    } else if (undo && draft_.kind == "polygon") {
        if (!draft_.points.empty()) {
            undone_.push_back(draft_.points.back());
            draft_.points.pop_back();
        }
    } else if (redo && draft_.kind == "polygon") {
        if (!undone_.empty()) {
            draft_.points.push_back(undone_.back());
            undone_.pop_back();
        }
    } else if (finishKey && draft_.kind == "polygon" && draft_.points.size() >= 3)
        finish();
    else if (undo && down_) {
        clear();
        emit view_.maskToolFinished();
    }
    e->accept();
    view_.invalidateGuides();
    return true;
}
void MaskOverlay::previewGradient(int group, int id, const std::vector<MaskPoint> &stops) {
    for (auto &m : shapes_)
        if (m.group == group && m.shape.id == id && m.shape.kind == "linear") {
            m.shape.gradient_stops = stops;
            fill_ = true;
            view_.invalidateGuides();
        }
}
std::vector<MaskOverlay::SampleShape> MaskOverlay::previewShapes(const MaskShape *draft) const {
    std::vector<SampleShape> samples;
    const auto add = [&](const MaskShape &s) {
        const bool current = geometry_ ? s.anchored && s.space == geometry_->space()
                                       : view_.flip_ == 0;
        samples.push_back({&s, current});
    };
    if (draft) {
        add(*draft);
        return samples;
    }
    for (const auto &m : shapes_) {
        if (!m.visible || m.group != group_ || (selected_ && m.shape.id != selected_))
            continue;
        const auto &s = down_ && drag_group_ == m.group && drag_id_ == m.shape.id ? live_ : m.shape;
        if (!selected_ && std::any_of(shapes_.begin(),shapes_.end(),[&](const auto &other) {
                return other.group==m.group && other.shape.within==s.id;
            }))
            continue;
        if (!s.enabled && !selected_) continue;
        if (!s.within) {
            add(s);
            continue;
        }
        for (const auto &target : shapes_)
            if (target.group==m.group && target.shape.id==s.within && target.shape.enabled) {
                add(s);
                auto &sample = samples.back();
                sample.clip = &target.shape;
                sample.clipCurrent = geometry_ ? target.shape.anchored && target.shape.space == geometry_->space()
                                               : view_.flip_ == 0;
                break;
            }
    }
    return samples;
}

float MaskOverlay::sample(std::span<const SampleShape> shapes, QPointF imagePoint, bool single) const {
    float result = preview_.whole ? 1.f : 0.f;
    for (auto entry : shapes) {
        const auto &s = *entry.shape;
        const auto coverage = [&](const MaskShape &shape, bool current) {
            const auto q = current ? MaskPoint{float(imagePoint.x()), float(imagePoint.y())}
                                   : sensor(shape, view_.widgetAt(imagePoint));
            return q.x < -1e8f || !std::isfinite(q.x) || !std::isfinite(q.y)
                       ? 0.f : mask_weight(shape, q.x, q.y);
        };
        float w = coverage(s,entry.current);
        if (entry.clip && w > 0)
            w *= coverage(*entry.clip,entry.clipCurrent);
        if (single)
            return w * preview_.strength;
        if (s.operation == "add")
            result = std::max(result, w);
        else if (s.operation == "subtract")
            result *= 1 - w;
        else
            result *= w;
    }
    return (preview_.invert ? 1 - result : result) * preview_.strength;
}

std::optional<float> MaskOverlay::strengthAt(QPointF point, bool hover) const {
    if ((!fill_ && !hover) || !enabled_ || !view_.overlaysVisible() || !view_.frameRect().contains(point))
        return {};
    const auto *draft = draft_.kind == "linear" && draft_.points.size() == 2 ? &draft_ : nullptr;
    const auto shapes = previewShapes(draft);
    if (shapes.empty() && (selected_ || !preview_.whole))
        return {};
    return sample(shapes, view_.imageAt(point), selected_ || draft);
}

void MaskOverlay::paintStrength(QPainter &p, const MaskShape *draft) const {
    const auto shapes = previewShapes(draft);
    if (shapes.empty() && (selected_ || !preview_.whole))
        return;
    // The GPU guide cache includes a margin for panning. Fill that margin too.
    const auto canvas = p.deviceTransform().inverted().mapRect(QRectF(0, 0, p.device()->width(), p.device()->height()));
    const auto area = view_.frameRect().intersected(canvas);
    if (area.isEmpty())
        return;
    // Bound preview cost by the visible area and number of brush segments.
    // Cursor readings always sample the original mask, even while dragging.
    double cost = 0;
    for (auto [s, current, clip, same] : shapes) {
        if (clip) cost += (same ? 1 : 10) + clip->points.size()*.4;
        cost += current ? 1 : 10;
        if (s->kind == "polygon" || s->kind == "brush")
            cost += s->points.size() * .4;
    }
    const double budget = std::clamp(1800000. / std::max(1., cost), 12288., down_ ? 110000. : 720000.);
    const double scale = std::min(view_.devicePixelRatioF(), std::sqrt(budget / (area.width() * area.height())));
    const int width = std::max(1, qRound(area.width() * scale));
    const int height = std::max(1, qRound(area.height() * scale));
    QImage heat(width, height, QImage::Format_ARGB32_Premultiplied);
    if (heat.isNull())
        return;
    const auto origin = view_.imageAt(area.topLeft());
    const auto extent = view_.imageAt(area.bottomRight()) - origin;
    const double dx = extent.x() / width, dy = extent.y() / height;
    for (int y = 0; y < height; ++y) {
        auto *row = reinterpret_cast<QRgb *>(heat.scanLine(y));
        const double iy = origin.y() + (y + .5) * dy;
        for (int x = 0; x < width; ++x) {
            const float w = sample(shapes, {origin.x() + (x + .5) * dx, iy}, selected_ || draft);
            const int v = qRound(255 * w);
            row[x] = preview_.monochrome && fill_ ? qRgb(v, v, v)
                                                   : qPremultiply(qRgba(24, 190, 255, qRound(166 * w)));
        }
    }
    p.save();
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.drawImage(area, heat);
    p.restore();
}

void MaskOverlay::gradientGuides(QPainter &p, const MaskShape &s, float strength) const {
    if (s.points.size() != 2)
        return;
    const auto a = widget(s, s.points.front()), b = widget(s, s.points.back());
    const auto length = QLineF(a, b).length();
    if (length < 1)
        return;
    const auto mid = widget(s, gradientPoint(s, s.gradient_midpoint));
    const QPointF normal = QPointF(a.y() - b.y(), b.x() - a.x()) / length;
    const QRectF area = view_.frameRect().intersected(view_.rect());
    if (area.isEmpty())
        return;
    const auto reach = std::hypot(area.width(), area.height()) + QLineF(area.center(), a).length() + length;
    const QColor accent("#ffba67");
    p.save();
    p.setClipRect(area, Qt::IntersectClip);
    const auto rail = [&](QPointF center, float fraction, bool middle) {
        const QLineF guide(center - normal * reach, center + normal * reach);
        p.setPen(QPen(QColor(0, 0, 0, 125), 2));
        p.drawLine(guide);
        p.setPen(QPen(middle ? accent : QColor(255, 255, 255, 215), 1, middle ? Qt::DashLine : Qt::SolidLine));
        p.drawLine(guide);
        if (length < (middle ? 140 : 55) || !area.contains(center))
            return;
        const int percent = qRound(100 * (s.invert ? 1 - fraction : fraction) * s.opacity * strength);
        const QString label = QString::number(percent) + "%";
        QRectF badge = p.fontMetrics().boundingRect(label).adjusted(-5, -2, 5, 2);
        badge.moveCenter(center + normal * 26);
        if (!area.contains(badge))
            badge.moveCenter(center - normal * 26);
        if (!area.contains(badge))
            return;
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(18, 18, 22, 215));
        p.drawRoundedRect(badge, 4, 4);
        p.setPen(middle ? accent : Qt::white);
        p.drawText(badge, Qt::AlignCenter, label);
    };
    rail(a, gradient_strength(s,0), false);
    rail(b, gradient_strength(s,1), false);
    if (s.gradient_stops.empty())
        rail(mid, .5f, true);
    else {
        float last = 0;
        for (size_t i=1; i+1<s.gradient_stops.size(); ++i) {
            const auto stop = s.gradient_stops[i];
            if ((stop.x-last)*length>52 && (1-stop.x)*length>52) {
                rail(widget(s,gradientPoint(s,stop.x)),stop.y,true);
                last = stop.x;
            }
        }
    }
    p.setPen(QPen(accent, 2));
    p.drawLine(a, b);
    p.setBrush(QColor("#24252a"));
    for (auto v : {a, b})
        p.drawEllipse(v, 5, 5);
    p.setBrush(accent);
    p.setPen(QPen(QColor("#24252a"), 1));
    auto diamond = [&](QPointF pt) {
        p.drawPolygon(QPolygonF{pt+QPointF(0,-7),pt+QPointF(7,0),pt+QPointF(0,7),pt+QPointF(-7,0)});
    };
    if (s.gradient_stops.empty()) diamond(mid);
    else for (size_t i=1; i+1<s.gradient_stops.size(); ++i)
        diamond(widget(s,gradientPoint(s,s.gradient_stops[i].x)));
    p.restore();
}

void MaskOverlay::paint(QPainter &p) {
    if (!view_.overlaysVisible() || !enabled_)
        return;
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    p.save();
    p.setClipRect(view_.frameRect(), Qt::IntersectClip);
    const bool grading = draft_.kind == "linear" && draft_.points.size() == 2 && draft_.points.front() != draft_.points.back();
    if (grading)
        paintStrength(p, &draft_);
    else if (fill_ || (down_ && drag_id_ && live_.kind == "linear"))
        paintStrength(p);
    for (const auto &m : shapes_) {
        if (!m.visible)
            continue;
        const bool selected = m.group == group_ && m.shape.id == selected_;
        const auto &s = down_ && m.group == drag_group_ && m.shape.id == drag_id_ ? live_ : m.shape;
        const auto shape = [&] {
            if (&s != &m.shape)
                return path(s);
            const auto &cached = outline(m);
            return cached.path.translated(view_.widgetAt({0, 0}) - cached.origin);
        }();
        const auto color = selected                                             ? QColor("#ffba67")
                           : m.shape.id == hover_id_ && m.group == hover_group_ ? QColor("#ffe1b3")
                                                                                : QColor("#a9b2bd");
        p.setPen(QPen(color, selected ? 2 : 1, s.enabled ? Qt::SolidLine : Qt::DashLine));
        p.setBrush(Qt::NoBrush);
        p.drawPath(shape);
        if (selected && s.kind == "linear" && !grading)
            gradientGuides(p, s, s.enabled ? preview_.strength : 0);
        if (selected && s.kind == "brush" && s.feather > 0 && s.radius > s.feather) {
            auto core = s;
            core.radius -= s.feather;
            p.setPen(QPen(QColor(255, 186, 103, 130), 1, Qt::DashLine));
            p.setBrush(Qt::NoBrush);
            p.drawPath(path(core));
        }
        if ((selected || (m.shape.id == hover_id_ && m.group == hover_group_)) && tool_.isEmpty() &&
            !view_.white_balance_tool_) {
            p.setBrush(color);
            for (const auto &v : handles(s))
                p.drawEllipse(widget(s, v), 4, 4);
            if (selected && s.kind == "ellipse") {
                const bool rotating = &s == &live_ && rotation_side_ >= 0;
                if (const auto h = rotationHandle(s, rotating ? rotation_side_ : -1)) {
                    const auto tip = h->arm.p2();
                    p.save();
                    p.setPen(QPen(color, 1.5));
                    p.drawLine(h->arm);
                    p.setBrush(QColor(24, 24, 24, 225));
                    p.drawEllipse(tip, 9, 9);
                    p.drawArc(QRectF(tip.x()-5, tip.y()-5, 10, 10), 0, 270*16);
                    p.drawPolyline(QPolygonF{tip + QPointF(2, -1), tip + QPointF(5, 1), tip + QPointF(7, -2)});
                    if (rotating) {
                        const QString value = QString::number(s.rotation, 'f', 1) + "°";
                        QRectF badge = p.fontMetrics().boundingRect(value).adjusted(-7,-4,7,4);
                        badge.moveCenter(tip + QPointF(0, 24));
                        p.setPen(Qt::NoPen);
                        p.drawRoundedRect(badge, 4, 4);
                        p.setPen(color);
                        p.drawText(badge, Qt::AlignCenter, value);
                    }
                    p.restore();
                }
            }
            if (s.kind == "linear")
                continue;
            const auto c = s.kind == "ellipse" ? widget(s, centerOf(s)) : shape.boundingRect().center();
            p.drawLine(c - QPointF(6, 0), c + QPointF(6, 0));
            p.drawLine(c - QPointF(0, 6), c + QPointF(0, 6));
        }
    }
    p.restore();
    if (!draft_.points.empty()) {
        if (grading)
            gradientGuides(p, draft_, preview_.strength);
        const bool repair = draft_.kind == "brush" && view_.repair_color_.isValid();
        p.setPen(QPen(repair ? view_.repair_color_ : QColor("#ffba67"), 2, Qt::DashLine));
        p.setBrush(Qt::NoBrush);
        if (repair) {
            auto tint = view_.repair_color_;
            tint.setAlpha(95);
            p.setBrush(tint);
            p.setClipRect(view_.frameRect(), Qt::IntersectClip);
        }
        if (draft_.kind == "polygon") {
            QPainterPath live;
            live.moveTo(widget(draft_, draft_.points.front()));
            for (size_t i = 1; i < draft_.points.size(); ++i)
                live.lineTo(widget(draft_, draft_.points[i]));
            const bool close = draft_.points.size() >= 3 &&
                               QLineF(widget(draft_, draft_.points.front()), cursor_).length() <= 14;
            live.lineTo(close ? widget(draft_, draft_.points.front()) : cursor_);
            p.drawPath(live);
            p.setPen(QPen(close ? QColor("#85f0aa") : QColor("#ffba67"), 2));
            p.setBrush(QColor(255, 185, 100, 50));
            p.drawEllipse(widget(draft_, draft_.points.front()), close ? 14 : 9, close ? 14 : 9);
            for (const auto &v : draft_.points)
                p.drawEllipse(widget(draft_, v), 3, 3);
        } else
            p.drawPath(path(draft_));
        if (draft_.kind == "polygon") {
            p.setPen(Qt::white);
            p.drawText(QRectF(16, 16, view_.width() - 32, 48), Qt::TextWordWrap,
                       "Click the first point or press Enter to close. Ctrl+Z: remove last point. Esc: cancel. "
                       "Middle-drag: pan.");
        }
    }
    if (tool_ == "brush") {
        const auto color = view_.repair_color_.isValid() ? view_.repair_color_ : QColor("#ffba67");
        p.setPen(QPen(color, 1));
        p.setBrush(Qt::NoBrush);
        const double r = radius_ * view_.zoom_ / view_.devicePixelRatioF();
        p.drawEllipse(cursor_, r, r);
        if (softness_ > 0 && softness_ < 100) {
            auto core = color;
            core.setAlpha(150);
            p.setPen(QPen(core, 1, Qt::DashLine));
            p.drawEllipse(cursor_, r * (1 - softness_ / 100), r * (1 - softness_ / 100));
        }
    }
    p.restore();
}
}

// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "curve_editor.hpp"
#include "control_help.hpp"
#include "gpu_processor.hpp"
#include <QHideEvent>
#include "scopes.hpp"
#include <QButtonGroup>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSignalBlocker>
#include <QScopedValueRollback>
#include <QSplitter>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>

namespace rawdev::gui {
namespace {
double selectiveScale(int index) {
    if (index == HueHue)
        return 360.;
    return luma_output(index) ? 4. : 200.;
}
QString selectiveUnit(int index) {
    if (index == HueHue)
        return QStringLiteral("°");
    return luma_output(index) ? QStringLiteral(" EV") : QStringLiteral(" %");
}
#ifdef Q_OS_MACOS
constexpr auto panHint = "Pinch to zoom. Select Pan or hold Option while dragging to move the graph.";
#else
constexpr auto panHint = "Select Pan or hold Alt while dragging to move the graph.";
#endif
}
class AffectedColorsView : public QWidget {
  public:
    using QWidget::QWidget;
    QImage photo;
    QString status;
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.fillRect(rect(), QColor("#17191d"));
        if (photo.isNull()) {
            painter.setPen(QColor("#bdc6d2"));
            painter.drawText(rect().adjusted(12, 12, -12, -12), Qt::AlignCenter | Qt::TextWordWrap, status);
            return;
        }
        QRect fit(QPoint(), photo.size().scaled(size(), Qt::KeepAspectRatio));
        fit.moveCenter(rect().center());
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(fit, photo);
    }
};
CurveCanvas::CurveCanvas(QWidget *parent, bool regional) : QWidget(parent), regional_(regional) {
    setObjectName("curveCanvas");
    setMinimumSize(420, 260);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
}
QRectF CurveCanvas::graph() const {
    return QRectF(rect()).adjusted(55, 25, -30, -50);
}
QPointF CurveCanvas::normalized(QPointF p) const {
    const auto r = graph();
    return {domain_.left() + domain_.width() * (p.x() - r.left()) / r.width(),
            domain_.top() + domain_.height() * (r.bottom() - p.y()) / r.height()};
}
QPointF CurveCanvas::screenPoint(double x, double y) const {
    const auto r = graph();
    return {r.left() + (x - domain_.left()) / domain_.width() * r.width(),
            r.bottom() - (y - domain_.top()) / domain_.height() * r.height()};
}
QPointF CurveCanvas::pointPosition(int index) const {
    const auto &p = curve_.at(index);
    return screenPoint(p.x, p.y);
}
void CurveCanvas::setView(QPointF origin, double span) {
    domain_ = {std::clamp(origin.x(), 0., 1. - span), std::clamp(origin.y(), 0., 1. - span), span, span};
    update();
    emit zoomChanged();
}
void CurveCanvas::zoomAt(double value, QPointF anchor) {
    const double span = 1. / std::clamp(value, 1., 32.);
    setView(anchor - (anchor - domain_.topLeft()) * (span / domain_.width()), span);
}
void CurveCanvas::zoomBy(double factor) {
    QPointF anchor = domain_.center();
    if (selected_ >= 0) {
        const auto &p = curve_[selected_];
        if (domain_.contains(QPointF(p.x, p.y)))
            anchor = {p.x, p.y};
    }
    zoomAt(zoom() * factor, anchor);
}
void CurveCanvas::fitGraph() {
    setView({}, 1.);
}
void CurveCanvas::setPanMode(bool enabled) {
    pan_mode_ = enabled;
    if (pan_button_ != Qt::NoButton)
        return;
    if (enabled)
        setCursor(Qt::OpenHandCursor);
    else
        unsetCursor();
}
void CurveCanvas::revealSelected() {
    const auto &p = curve_[selected_];
    const QPointF pos(p.x, p.y);
    if (!domain_.contains(pos))
        setView(domain_.topLeft() + pos - domain_.center(), domain_.width());
}
bool CurveCanvas::event(QEvent *event) {
    if (event->type() == QEvent::UngrabMouse && pan_button_ != Qt::NoButton) {
        pan_button_ = Qt::NoButton;
        setPanMode(pan_mode_);
    }
    if (event->type() == QEvent::NativeGesture) {
        auto *gesture = static_cast<QNativeGestureEvent *>(event);
        if (gesture->gestureType() == Qt::ZoomNativeGesture) {
            const auto anchor = mapFromGlobal(gesture->globalPosition());
            const double factor = 1.0 + gesture->value();
            if (graph().contains(anchor) && !dragging_ && pan_button_ == Qt::NoButton &&
                std::isfinite(factor) && factor > 0 && factor != 1)
                zoomAt(zoom() * factor, normalized(anchor));
            event->accept();
            return true;
        }
    }
    return QWidget::event(event);
}
void CurveCanvas::wheelEvent(QWheelEvent *event) {
    if (!graph().contains(event->position()) || dragging_ || pan_button_ != Qt::NoButton) {
        event->ignore();
        return;
    }
    const double steps =
        event->angleDelta().y() ? event->angleDelta().y() / 120. : event->pixelDelta().y() / 80.;
    zoomAt(zoom() * std::exp2(steps), normalized(event->position()));
    event->accept();
}
void CurveCanvas::setCurve(Curve curve, float range, int channel, CurveInterpolation interpolation) {
    if (channel_ != channel || selected_ >= int(curve.size()))
        selected_ = -1;
    curve_ = std::move(curve);
    range_ = range;
    channel_ = channel;
    interpolation_ = interpolation;
    dragging_ = false;
    update();
    emit selectionChanged();
}
void CurveCanvas::setOverlay(const Curves &curves, std::shared_ptr<const Scopes> scopes, bool histogram) {
    overlay_ = curves;
    scopes_ = std::move(scopes);
    histogram_ = histogram;
    update();
}
void CurveCanvas::positionSelected(float x, float y) {
    auto &point = curve_[selected_];
    point.y = std::clamp(y, 0.f, 1.f);
    if (hue_input(channel_ - 4) && (selected_ == 0 || selected_ == int(curve_.size()) - 1))
        curve_.front().y = curve_.back().y = point.y;
    if (x != point.x && selected_ > 0 && selected_ < int(curve_.size()) - 1) {
        // Projects allow closer spacing than the click-to-add hit tolerance.
        const float lo = std::min(point.x, std::nextafter(curve_[selected_ - 1].x + .001f, 1.f));
        const float hi = std::max(point.x, std::nextafter(curve_[selected_ + 1].x - .001f, 0.f));
        point.x = std::clamp(x, lo, hi);
    }
}
void CurveCanvas::setSelectedPoint(float x, float y) {
    if (selected_ < 0)
        return;
    const auto old = curve_[selected_];
    positionSelected(x, y);
    revealSelected();
    update();
    emit selectionChanged();
    if (old != curve_[selected_])
        emit changed(curve_);
}
bool CurveCanvas::addPointAt(float x) {
    if (!std::isfinite(x))
        return false;
    x = std::clamp(x, 0.f, 1.f);
    const auto closest = std::min_element(
        curve_.begin(), curve_.end(), [x](auto a, auto b) { return std::abs(a.x - x) < std::abs(b.x - x); });
    if (std::abs(closest->x - x) < std::max(.001, .004 / zoom())) {
        selected_ = int(closest - curve_.begin());
        revealSelected();
        update();
        emit selectionChanged();
        return true;
    }
    if (curve_.size() >= 32)
        return false;
    const auto slopes =
        interpolation_ == CurveInterpolation::Smooth ? curve_slopes(curve_) : std::vector<float>{};
    const float y = curve_coordinate(curve_, x, slopes, interpolation_);
    const auto it =
        std::lower_bound(curve_.begin(), curve_.end(), x, [](auto p, float value) { return p.x < value; });
    selected_ = int(it - curve_.begin());
    curve_.insert(it, {x, y});
    revealSelected();
    update();
    emit selectionChanged();
    emit changed(curve_);
    return true;
}
// Bound the selected point by its neighbors. On hue curves the two
// endpoints share a value, so a band at red has one anchor at each end.
Curve CurveCanvas::anchoredCurve(float width, int &selected) const {
    Curve result = curve_;
    if (selected < 0 || width <= 0)
        return result;
    const int last = int(curve_.size()) - 1;
    const bool seam = hue_input(channel_ - 4) && (selected == 0 || selected == last);
    const auto center = curve_[selected];
    Curve baseline = curve_;
    if (selected > 0 && selected < last)
        baseline.erase(baseline.begin() + selected);
    else if (seam)
        baseline.front().y = baseline.back().y = .5f;
    else
        baseline[selected].y = channel_ >= 4 ? .5f : center.x;
    const auto slopes = interpolation_ == CurveInterpolation::Smooth ? curve_slopes(baseline)
                                                                      : std::vector<float>{};
    const float lower = curve_[seam ? last - 1 : std::max(0, selected - 1)].x;
    const float upper = curve_[seam ? 1 : std::min(last, selected + 1)].x;
    const auto insert = [&](float x) {
        auto it = std::lower_bound(result.begin(), result.end(), x,
                                   [](CurvePoint p, float v) { return p.x < v; });
        if (it == result.begin() || it == result.end() || x - (it - 1)->x < .001f || it->x - x < .001f)
            return;
        if (x < center.x)
            ++selected;
        result.insert(it, {x, curve_coordinate(baseline, x, slopes, interpolation_)});
    };
    const float left = seam ? 1.f - width : center.x - width;
    const float right = seam ? width : center.x + width;
    if (left > lower)
        insert(left);
    if (right < upper)
        insert(right);
    return result;
}
bool CurveCanvas::anchorBand(float width) {
    int selected = selected_;
    auto anchored = anchoredCurve(width, selected);
    if (anchored.size() > 32 || anchored.size() == curve_.size())
        return false;
    selected_ = selected;
    curve_ = std::move(anchored);
    update();
    emit selectionChanged();
    emit changed(curve_);
    return true;
}
std::vector<float> CurveCanvas::pointInfluence(float width) const {
    if (selected_ < 0)
        return {};
    int selected = selected_;
    auto low = anchoredCurve(width, selected);
    auto high = low;
    // Differentiate the spline so neutral points show their reach too.
    const auto point = low[selected];
    const float a = std::max(0.f, point.y - .002f), b = std::min(1.f, point.y + .002f);
    low[selected].y = a;
    high[selected].y = b;
    if (hue_input(channel_ - 4) && (point.x == 0 || point.x == 1)) {
        low.front().y = low.back().y = a;
        high.front().y = high.back().y = b;
    }
    const auto slopes = [&](const Curve &curve) {
        return interpolation_ == CurveInterpolation::Smooth ? curve_slopes(curve) : std::vector<float>{};
    };
    const auto lo = slopes(low), hi = slopes(high);
    std::vector<float> result(4097);
    for (size_t i = 0; i < result.size(); ++i) {
        const auto x = float(i) / float(result.size() - 1);
        const float delta = curve_coordinate(high, x, hi, interpolation_) - curve_coordinate(low, x, lo, interpolation_);
        result[i] = std::clamp(std::abs(delta) / (b - a), 0.f, 1.f);
    }
    return result;
}
void CurveCanvas::setInfluence(std::vector<float> weights) {
    influence_ = std::move(weights);
    update();
}
void CurveCanvas::deleteSelectedPoint() {
    if (selected_ <= 0 || selected_ >= int(curve_.size()) - 1)
        return;
    curve_.erase(curve_.begin() + selected_);
    dragging_ = false;
    selected_ = -1;
    update();
    emit selectionChanged();
    emit changed(curve_);
}
void CurveCanvas::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.fillRect(rect(), QColor("#17191d"));
    const auto r = graph();
    const QColor colors[]{QColor("#e4e5e8"), QColor("#ff7b83"), QColor("#80d39a"), QColor("#85b8ff")};
    const int index = channel_ - 4;
    const bool selective = index >= 0;
    const bool lumaInput = !selective || index == LumaSat;
    const auto trace = selective ? QColor("#7bdaca") : colors[channel_];
    if (hue_input(index)) {
        QLinearGradient spectrum(r.topLeft(), r.topRight());
        for (int step = 0; step <= 72; ++step) {
            const auto hue = domain_.left() + domain_.width() * step / 72;
            spectrum.setColorAt(step / 72., QColor::fromHsvF(hue - std::floor(hue), .75, .95));
        }
        p.fillRect(QRectF(r.left(), r.top() - 12, r.width(), 7), spectrum);
    }
    if (histogram_ && scopes_ && lumaInput) {
        std::array<std::array<double, 256>, 4> bins{};
        double peak = 1;
        for (int c = 0; c < 4; ++c)
            for (int bin = 0; bin < 256; ++bin) {
                const double low = bin == 0 ? 0 : std::exp2((bin - .5) / 255 * 16 - 10);
                const double high = std::exp2((bin + .5) / 255 * 16 - 10);
                const double a =
                    (std::log1p(low) / std::log1p(range_) - domain_.left()) * 256 / domain_.width();
                const double b =
                    (std::log1p(high) / std::log1p(range_) - domain_.left()) * 256 / domain_.width();
                if (b <= 0 || a >= 256)
                    continue;
                const double count = scopes_->hdr.histogram[c][bin];
                if (b <= a)
                    bins[c][std::clamp(int(a), 0, 255)] += count;
                else
                    // Rebin intervals rather than isolated centers, avoiding artificial gaps/spikes
                    // when projecting log2 scope bins onto the curve's compressed-light axis.
                    for (int x = std::max(0, int(std::floor(a))); x < std::min(256, int(std::ceil(b))); ++x)
                        bins[c][x] += count * (std::min(b, x + 1.0) - std::max(a, double(x))) / (b - a);
            }
        for (const auto &channel : bins)
            peak = std::max(peak, *std::max_element(channel.begin(), channel.end()));
        for (int c = 0; c < 4; ++c) {
            QPainterPath histogram;
            histogram.moveTo(r.bottomLeft());
            for (int x = 0; x < 256; ++x)
                histogram.lineTo(r.left() + x * r.width() / 255,
                                 r.bottom() - std::log1p(bins[c][x]) / std::log1p(peak) * r.height() * .92);
            histogram.lineTo(r.bottomRight());
            auto color = colors[c == 3 ? 0 : c + 1];
            color.setAlpha(c == 3 ? 8 : 28);
            p.fillPath(histogram, color);
            color.setAlpha(c == 3 ? 40 : 95);
            p.setPen(color);
            p.drawPath(histogram);
        }
    }
    if (!influence_.empty()) {
        for (int i = 0; i < int(r.width()); ++i) {
            const auto x = domain_.left() + (i + .5) * domain_.width() / r.width();
            const int index = qRound(std::clamp(x, 0., 1.) * (influence_.size() - 1));
            auto tint = trace;
            tint.setAlpha(qRound(75 * influence_[index]));
            p.fillRect(QRectF(r.left() + i, r.top(), 1, r.height()), tint);
        }
    }
    p.setPen(QColor("#353d47"));
    for (int i = 0; i <= 4; ++i) {
        p.drawLine(QPointF(r.left() + r.width() * i / 4, r.top()),
                   QPointF(r.left() + r.width() * i / 4, r.bottom()));
        p.drawLine(QPointF(r.left(), r.top() + r.height() * i / 4),
                   QPointF(r.right(), r.top() + r.height() * i / 4));
    }
    p.setPen(QColor("#8d98a7"));
    p.save();
    p.setClipRect(r);
    if (selective)
        p.drawLine(screenPoint(0, .5), screenPoint(1, .5));
    else
        p.drawLine(screenPoint(0, 0), screenPoint(1, 1));
    p.restore();
    const auto tick = [this](double v) { return QString::number(100 * v, 'f', zoom() == 1 ? 0 : 2) + "%"; };
    for (int i = 0; i <= 4; ++i) {
        const auto x = domain_.left() + domain_.width() * i / 4;
        const auto y = domain_.top() + domain_.height() * i / 4;
        const auto input = hue_input(index) ? QString::number(360 * x, 'f', zoom() == 1 ? 0 : 1) + "°" : tick(x);
        const auto output = selective
            ? QString::number((y - .5) * selectiveScale(index), 'f', zoom() == 1 ? 0 : 1) : tick(y);
        p.drawText(QRectF(r.left() + r.width() * i / 4 - 32, r.bottom() + 8, 64, 20), Qt::AlignCenter, input);
        p.drawText(QRectF(0, r.bottom() - r.height() * i / 4 - 10, 48, 20), Qt::AlignRight | Qt::AlignVCenter,
                   output);
    }
    if (lumaInput) {
        const double white = std::log(2.0) / std::log1p(double(range_));
        p.setPen(QPen(QColor("#e7bd70"), 1.2, Qt::DashLine));
        const auto location = screenPoint(white, white);
        if (white >= domain_.left() && white <= domain_.right()) {
            p.drawLine(QPointF(location.x(), r.top()), QPointF(location.x(), r.bottom()));
            p.drawText(QRectF(std::min(location.x() + 4, r.right() - 145), r.top() + 4, 145, 18),
                       "0 EV · reference white");
        }
        if (!selective && white >= domain_.top() && white <= domain_.bottom())
            p.drawLine(QPointF(r.left(), location.y()), QPointF(r.right(), location.y()));
    }
    p.save();
    p.setClipRect(r.adjusted(-5, -5, 5, 5));
    // Paint the active trace on top where multiple channel curves coincide.
    for (int layer = 0; layer < (selective ? 1 : 4); ++layer) {
        const int c = selective ? channel_ : (channel_ + layer + 1) % 4;
        const auto &curve = c == channel_ ? curve_ : overlay_.channels[c];
        const auto slopes =
            interpolation_ == CurveInterpolation::Smooth ? curve_slopes(curve) : std::vector<float>{};
        QPainterPath path;
        for (int i = 0; i <= 512; ++i) {
            const float x = float(domain_.left() + domain_.width() * i / 512.);
            const auto point = screenPoint(x, curve_coordinate(curve, x, slopes, interpolation_));
            if (!i)
                path.moveTo(point);
            else
                path.lineTo(point);
        }
        auto color = selective ? trace : colors[c];
        color.setAlpha(c == channel_ ? 255 : 65);
        p.setPen(QPen(color, c == channel_ ? 2 : 1));
        p.drawPath(path);
    }
    for (int i = 0; i < int(curve_.size()); ++i) {
        p.setPen(QPen(QColor("#17191d"), 1));
        p.setBrush(i == selected_ ? Qt::white : trace);
        p.drawEllipse(pointPosition(i), 5, 5);
        if (i == selected_) {
            p.setPen(QPen(QColor("#67bcff"), 1.5));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(pointPosition(i), 8, 8);
        }
    }
    p.restore();
    p.setPen(QColor("#bdc6d2"));
    auto caption = regional_ ? tr("Input tone →   ·   Output tone ↑   ·   Histogram: selected set")
                             : tr("Input tone →   ·   Output tone ↑   ·   Histogram: edited image");
    if (selective) {
        const auto input = hue_input(index) ? tr("Hue") : lumaInput ? tr("Luminance") : tr("Saturation");
        const auto output = index == HueHue ? tr("Hue rotation (°)") :
                            luma_output(index) ? tr("Light change (EV)") : tr("Saturation change (%)");
        caption = tr("%1 →   ·   %2 ↑   ·   0 = neutral").arg(input, output);
    }
    p.drawText(QRectF(r.left(), height() - 25, r.width(), 20), Qt::AlignCenter, caption);
}
void CurveCanvas::mousePressEvent(QMouseEvent *event) {
    if (dragging_ || pan_button_ != Qt::NoButton)
        return;
    if (!graph().adjusted(-10, -10, 10, 10).contains(event->position()))
        return;
    setFocus();
    if (event->button() == Qt::MiddleButton ||
        (event->button() == Qt::LeftButton && (pan_mode_ || event->modifiers().testFlag(Qt::AltModifier)))) {
        pan_button_ = event->button();
        last_mouse_ = event->position();
        setCursor(Qt::ClosedHandCursor);
        return;
    }
    if (event->button() != Qt::LeftButton && event->button() != Qt::RightButton)
        return;
    selected_ = -1;
    double closest = 12;
    for (int i = 0; i < int(curve_.size()); ++i) {
        const double distance = QLineF(event->position(), pointPosition(i)).length();
        if (distance < closest && graph().adjusted(-1, -1, 1, 1).contains(pointPosition(i))) {
            selected_ = i;
            closest = distance;
        }
    }
    if (event->button() == Qt::RightButton) {
        deleteSelectedPoint();
        emit selectionChanged();
        update();
        return;
    }
    inserted_ = false;
    if (selected_ < 0 && curve_.size() < 32) {
        const auto n = normalized(event->position());
        const float x = std::clamp(float(n.x()), 0.f, 1.f);
        auto it = std::lower_bound(curve_.begin(), curve_.end(), x,
                                   [](const CurvePoint &p, float v) { return p.x < v; });
        if (it != curve_.end() && it != curve_.begin() && x - (it - 1)->x >= .001f && it->x - x >= .001f) {
            const auto slopes =
                interpolation_ == CurveInterpolation::Smooth ? curve_slopes(curve_) : std::vector<float>{};
            const float onCurve = curve_coordinate(curve_, x, slopes, interpolation_);
            const float y = std::abs(screenPoint(x, onCurve).y() - event->position().y()) <= 6
                                ? onCurve
                                : std::clamp(float(n.y()), 0.f, 1.f);
            selected_ = int(it - curve_.begin());
            curve_.insert(it, {x, y});
            inserted_ = true;
        }
    }
    dragging_ = selected_ >= 0;
    if (dragging_) {
        last_mouse_ = event->position();
        drag_start_ = curve_[selected_];
        fine_drag_ = event->modifiers().testFlag(Qt::ShiftModifier);
    }
    emit selectionChanged();
    update();
}
void CurveCanvas::movePoint(QPointF point, bool fine) {
    if (selected_ < 0)
        return;
    const auto delta = normalized(point) - normalized(last_mouse_);
    last_mouse_ = point;
    if (delta.isNull())
        return;
    const auto v = curve_[selected_];
    positionSelected(fine ? v.x : float(v.x + delta.x()), float(v.y + delta.y() * (fine ? .1 : 1.)));
    update();
    emit selectionChanged();
}
void CurveCanvas::mouseMoveEvent(QMouseEvent *event) {
    if (pan_button_ != Qt::NoButton) {
        setView(domain_.topLeft() + normalized(last_mouse_) - normalized(event->position()), domain_.width());
        last_mouse_ = event->position();
    } else if (dragging_)
        movePoint(event->position(), fine_drag_ || event->modifiers().testFlag(Qt::ShiftModifier));
}
void CurveCanvas::mouseReleaseEvent(QMouseEvent *event) {
    if (pan_button_ != Qt::NoButton && event->button() == pan_button_) {
        if (event->position() != last_mouse_)
            setView(domain_.topLeft() + normalized(last_mouse_) - normalized(event->position()), domain_.width());
        pan_button_ = Qt::NoButton;
        setPanMode(pan_mode_);
        return;
    }
    if (!dragging_ || event->button() != Qt::LeftButton)
        return;
    movePoint(event->position(), fine_drag_ || event->modifiers().testFlag(Qt::ShiftModifier));
    dragging_ = false;
    if (inserted_ || curve_[selected_] != drag_start_)
        emit changed(curve_);
}
void CurveCanvas::keyPressEvent(QKeyEvent *event) {
    if (event->key() == Qt::Key_Home) {
        fitGraph();
        return;
    }
    if (!dragging_ && selected_ >= 0 && (event->key() == Qt::Key_Up || event->key() == Qt::Key_Down)) {
        const auto v = curve_[selected_];
        const float step = event->modifiers().testFlag(Qt::ShiftModifier) ? .0001f : .001f;
        setSelectedPoint(v.x, v.y + (event->key() == Qt::Key_Up ? step : -step));
        return;
    }
    if ((event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) && selected_ > 0 &&
        selected_ < int(curve_.size()) - 1) {
        deleteSelectedPoint();
        return;
    }
    QWidget::keyPressEvent(event);
}
CurveDialog::CurveDialog(QWidget *parent, bool regional, Viewport *display) : QDialog(parent) {
    setObjectName("curveDialog");
    setWindowTitle("Custom curves and scopes");
    setModal(false);
    resize(1320, 650);
    setMinimumSize(980, 480);
    auto *layout = new QVBoxLayout(this);
    auto *toolbar = new QHBoxLayout;
    mode_ = new QComboBox(this);
    mode_->setObjectName("curveMode");
    mode_->setAccessibleName(tr("Curve type"));
    mode_->addItems({tr("Luma vs Luma / RGB"), tr("Luma vs Sat"), tr("Hue vs Hue"), tr("Hue vs Sat"),
                     tr("Hue vs Luma"), tr("Sat vs Sat"), tr("Sat vs Luma")});
    toolbar->addWidget(mode_);
    connect(mode_, &QComboBox::currentIndexChanged, this, [this] {
        pick_status_->clear();
        canvas_->fitGraph();
        refresh();
    });
    channels_ = new QButtonGroup(this);
    const QStringList names{"Y", "R", "G", "B"}, ids{"curveY", "curveRed", "curveGreen", "curveBlue"};
    for (int i = 0; i < 4; ++i) {
        auto *button = new QToolButton(this);
        button->setObjectName(ids[i]);
        button->setText(names[i]);
        button->setCheckable(true);
        button->setMinimumSize(32, 28);
        button->setToolTip(i == 0 ? "Master luminance: changes brightness while preserving RGB ratios"
                                  : "Shape this color channel");
        channels_->addButton(button, i);
        toolbar->addWidget(button);
    }
    channels_->button(0)->setChecked(true);
    link_ = new QCheckBox("Link RGB", this);
    link_->setObjectName("curveLinkRgb");
    link_->setToolTip(
        "Apply subsequent R/G/B point edits and strengths to all three color curves. Y remains separate.");
    toolbar->addWidget(link_);
    toolbar->addWidget(new QLabel("Strength", this));
    amount_ = new QDoubleSpinBox(this);
    amount_->setObjectName("curveAmount");
    amount_->setRange(0, 100);
    amount_->setDecimals(0);
    amount_->setSuffix(" %");
    amount_->setKeyboardTracking(false);
    toolbar->addWidget(amount_);
    interpolation_ = new QComboBox(this);
    interpolation_->setObjectName("curveInterpolation");
    interpolation_->addItem("Local smooth", int(CurveInterpolation::LocalSmooth));
    interpolation_->addItem("Straight segments", int(CurveInterpolation::Linear));
    interpolation_->addItem("Classic smooth", int(CurveInterpolation::Smooth));
    interpolation_->setToolTip("Local smooth limits a point edit to the two neighboring anchors. Classic "
                               "smooth shares slopes between segments.");
    toolbar->addWidget(interpolation_);
    range_ = new QComboBox(this);
    range_->setObjectName("curveRange");
    range_->addItem("SDR white (1×)", 1.f);
    range_->addItem("HDR +2 stops (4×)", 4.f);
    range_->addItem("HDR +4 stops (16×)", 16.f);
    range_->setToolTip("Sets the light value at the graph's right/top edge. Axes compress light for HDR "
                       "editing; values beyond this range keep their headroom.");
    toolbar->addWidget(range_);
    histogram_ = new QCheckBox("Histogram", this);
    histogram_->setObjectName("curveHistogram");
    histogram_->setChecked(true);
    toolbar->addWidget(histogram_);
    pick_ = new QPushButton("Pick from photo", this);
    pick_->setObjectName("curvePickFromPhoto");
    pick_->setCheckable(true);
    pick_->setToolTip(
        "The curve window hides while you pick a tone in the photograph, then returns. Esc cancels.");
    toolbar->addWidget(pick_);
    connect(pick_, &QPushButton::toggled, this, [this](bool active) {
        pick_status_->setText(
            active
                ? "Click the photograph; the sampled tone places a point on the selected curve. Esc cancels."
                : "");
        emit pickRequested(active);
    });
    toolbar->addStretch();
    layout->addLayout(toolbar);

    auto *splitter = new QSplitter(this);
    splitter->setObjectName("curveScopeSplitter");
    auto *curvePane = new QWidget(this);
    auto *curveLayout = new QVBoxLayout(curvePane);
    curveLayout->setContentsMargins(0, 0, 0, 0);
    canvas_ = new CurveCanvas(this, regional);
    curveLayout->addWidget(canvas_, 1);
    auto *precision = new QHBoxLayout;
    precision->addWidget(new QLabel("Point change", this));
    point_ev_ = new QDoubleSpinBox(this);
    point_ev_->setObjectName("curvePointEV");
    point_ev_->setDecimals(3);
    point_ev_->setRange(-128, 128);
    point_ev_->setSpecialValueText("—");
    point_ev_->setSingleStep(.01);
    point_ev_->setSuffix(" EV");
    point_ev_->setKeyboardTracking(false);
    point_ev_->setToolTip("Output relative to this point’s input at full curve strength. Negative values "
                          "darken the selected tone.");
    precision->addWidget(point_ev_);
    precision->addStretch();
    auto *zoomOut = new QToolButton(this), *zoomIn = new QToolButton(this), *fit = new QToolButton(this);
    auto *pan = new QToolButton(this);
    pan->setObjectName("curvePanMode");
    pan->setText(tr("Pan"));
    pan->setToolTip(tr("Drag the zoomed graph without moving curve points"));
    pan->setCheckable(true);
    zoomOut->setObjectName("curveZoomOut");
    zoomIn->setObjectName("curveZoomIn");
    fit->setObjectName("curveFit");
    zoomOut->setText("−");
    zoomIn->setText("+");
    zoomOut->setToolTip("Zoom out of graph");
    zoomIn->setToolTip("Zoom in around the selected point");
    fit->setToolTip("Show the whole curve (Home)");
    precision->addWidget(zoomOut);
    precision->addWidget(fit);
    precision->addWidget(zoomIn);
    precision->addWidget(pan);
    curveLayout->addLayout(precision);
    connect(zoomOut, &QToolButton::clicked, this, [this] { canvas_->zoomBy(.5); });
    connect(zoomIn, &QToolButton::clicked, this, [this] { canvas_->zoomBy(2); });
    connect(fit, &QToolButton::clicked, canvas_, &CurveCanvas::fitGraph);
    connect(pan, &QToolButton::toggled, canvas_, &CurveCanvas::setPanMode);
    const auto zoomLabel = [this, zoomIn, zoomOut, fit, pan] {
        const double z = canvas_->zoom();
        fit->setText(QString("Fit · %1×").arg(z, 0, 'g', 3));
        zoomIn->setEnabled(z < 32.);
        zoomOut->setEnabled(z > 1.);
        pan->setEnabled(z > 1.);
        if (z == 1.)
            pan->setChecked(false);
    };
    connect(canvas_, &CurveCanvas::zoomChanged, this, zoomLabel);
    zoomLabel();
    pick_status_ = new QLabel(this);
    pick_status_->setObjectName("curvePickStatus");
    pick_status_->setWordWrap(true);
    pick_status_->setMinimumHeight(32);
    curveLayout->addWidget(pick_status_);
    const auto number = [this](const char *name) {
        auto *spin = new QDoubleSpinBox(this);
        spin->setObjectName(name);
        spin->setRange(0, 100);
        spin->setDecimals(3);
        spin->setSingleStep(.01);
        spin->setSuffix(" %");
        spin->setKeyboardTracking(false);
        return spin;
    };
    input_ = number("curvePointInput");
    output_ = number("curvePointOutput");
    delete_ = new QPushButton("Delete point", this);
    delete_->setObjectName("curveDeletePoint");
    auto *hint = new QLabel(tr("Click to add or select a point. Shift-drag for fine vertical changes. "
                               "Scroll to zoom. %1")
                                .arg(panHint),
                            this);
    hint->setWordWrap(true);
    curveLayout->addWidget(hint);
    splitter->addWidget(curvePane);

    auto *scopePane = new QWidget(this);
    auto *scopeLayout = new QVBoxLayout(scopePane);
    scopeLayout->setContentsMargins(8, 0, 0, 0);
    auto *scopeRow = new QHBoxLayout;
    auto *scopeMode = new QComboBox(this);
    scopeMode->setObjectName("curveScopeMode");
    scopeMode->addItems({"RGB histogram", "Luminance waveform", "RGB parade"});
    scopeMode->setCurrentIndex(2);
    auto *scopeDomain = new QComboBox(this);
    scopeDomain->setObjectName("curveScopeDomain");
    addScopeDomains(scopeDomain);
    scopeRow->addWidget(scopeMode);
    scopeRow->addWidget(scopeDomain);
    scopeLayout->addLayout(scopeRow);
    scope_plot_ = new ScopePlot(this, display);
    scope_plot_->setMinimumSize(320, 260);
    scopeLayout->addWidget(scope_plot_, 1);
    affected_ = new AffectedColorsView(scopePane);
    affected_->setObjectName("affectedColorsView");
    affected_->setMinimumSize(320, 260);
    affected_->hide();
    scopeLayout->addWidget(affected_, 1);
    auto *scopeCaption = new QLabel("Live output · whole edited image, independent of zoom", this);
    if (regional)
        scopeCaption->setText(
            "Live output · selected set only, before crop/straighten · independent of zoom");
    scopeCaption->setWordWrap(true);
    scopeLayout->addWidget(scopeCaption);
    scope_caption_ = scopeCaption;
    normal_caption_ = scopeCaption->text();
    auto *bandRow = new QHBoxLayout;
    preview_ = new QCheckBox(tr("Preview affected colors"), scopePane);
    preview_->setObjectName("previewAffectedColors");
    preview_->setToolTip(tr("Keep affected colors visible and dim the rest of the photograph."));
    bandRow->addWidget(preview_);
    band_ = new QDoubleSpinBox(scopePane);
    band_->setObjectName("curveBandWidth");
    band_->setAccessibleName(tr("Band half-width"));
    band_->setSpecialValueText(tr("Auto"));
    band_->setPrefix(tr("± "));
    band_->setToolTip(tr("Auto follows the actual curve. Set a width to preview closer anchors. Existing neighbors limit the band."));
    bandRow->addWidget(band_);
    anchor_ = new QPushButton(tr("Set band"), scopePane);
    anchor_->setObjectName("curveAnchorBand");
    anchor_->setAutoDefault(false);
    anchor_->setToolTip(tr("Insert boundary points in one undo step."));
    bandRow->addWidget(anchor_);
    scopeLayout->insertLayout(0, bandRow);
#if !defined(Q_OS_MACOS) && !defined(Q_OS_WIN)
    preview_->hide();
    band_->hide();
    anchor_->hide();
#endif
    connect(preview_, &QCheckBox::toggled, this, [this, scopeMode, scopeDomain](bool on) {
        scopeMode->setVisible(!on);
        scopeDomain->setVisible(!on);
        scope_plot_->setVisible(!on);
        affected_->setVisible(on);
        setPreviewData({});
        emit previewRequested(on ? channel() : -1);
    });
    connect(band_, &QDoubleSpinBox::valueChanged, this, [this] { updateBand(); });
    connect(link_, &QCheckBox::toggled, this, [this] { updateBand(); });
    connect(anchor_, &QPushButton::clicked, this, [this] {
        const QScopedValueRollback guard(setting_band_, true);
        if (canvas_->anchorBand(bandWidth()))
            band_->setValue(0);
        else
            pick_status_->setText(tr("The neighboring points already bound this interval or the curve has reached 32 points."));
    });
    splitter->addWidget(scopePane);
    splitter->setSizes({760, 520});
    layout->addWidget(splitter, 1);
    const auto scopeModeChanged = [this, scopeMode, scopeDomain] {
        scope_plot_->setMode(scopeMode->currentIndex(), ScopeDomain(scopeDomain->currentIndex()));
    };
    connect(scopeMode, &QComboBox::currentIndexChanged, this, scopeModeChanged);
    connect(scopeDomain, &QComboBox::currentIndexChanged, this, scopeModeChanged);
    scopeModeChanged();

    auto *presets = new QHBoxLayout;
    const std::array<std::pair<QString, Curve>, 4> choices{
        {{"Neutral", {{0, 0}, {1, 1}}},
         {"S contrast", {{0, 0}, {.2f, .14f}, {.5f, .5f}, {.8f, .86f}, {1, 1}}},
         {"Lift shadows", {{0, 0}, {.2f, .28f}, {.5f, .55f}, {1, 1}}},
         {"Soften highlights", {{0, 0}, {.35f, .35f}, {.7f, .65f}, {1, .9f}}}}};
    tone_presets_ = new QWidget(this);
    auto *toneButtons = new QHBoxLayout(tone_presets_);
    toneButtons->setContentsMargins(0, 0, 0, 0);
    presets->addWidget(tone_presets_);
    for (const auto &[name, curve] : choices) {
        auto *button = new QPushButton(name, this);
        button->setObjectName(name == "S contrast" ? "curvePresetContrast" : "curvePreset" + name);
        toneButtons->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, curve] {
            applyCurve(curve);
            refresh();
        });
    }
    auto *resetSelected = new QPushButton(tr("Reset selected curve"), this);
    resetSelected->setObjectName("curveResetSelected");
    presets->addWidget(resetSelected);
    connect(resetSelected, &QPushButton::clicked, this, [this] {
        const int index = channel() - 4;
        if (index >= 0)
            curves_.selective[index] = {};
        else {
            curves_.channels[channel()] = {{0, 0}, {1, 1}};
            curves_.amount[channel()] = 1;
        }
        refresh();
        emit edited(curves_);
    });
    auto *reset = new QPushButton("Reset all curves", this);
    reset->setObjectName("curveResetAll");
    presets->addWidget(reset);
    connect(reset, &QPushButton::clicked, this, [this] {
        curves_ = {};
        refresh();
        emit edited(curves_);
    });
    auto *close = new QPushButton("Close", this);
    presets->addWidget(close);
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    layout->addLayout(presets);

    connect(channels_, &QButtonGroup::idClicked, this, [this] { refresh(); });
    connect(range_, &QComboBox::currentIndexChanged, this, [this] {
        if (syncing_)
            return;
        curves_.range = range_->currentData().toFloat();
        refresh();
        emit edited(curves_);
    });
    connect(interpolation_, &QComboBox::currentIndexChanged, this, [this] {
        if (syncing_)
            return;
        curves_.interpolation = static_cast<CurveInterpolation>(interpolation_->currentData().toInt());
        refresh();
        emit edited(curves_);
    });
    connect(amount_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (syncing_)
            return;
        const int c = channel();
        if (c >= 4)
            curves_.selective[c - 4].amount = float(value / 100);
        else
            curves_.amount[c] = float(value / 100);
        if (c > 0 && c < 4 && link_->isChecked())
            for (int c = 1; c < 4; ++c)
                curves_.amount[c] = float(value / 100);
        updateBand();
        emit edited(curves_);
    });
    connect(histogram_, &QCheckBox::toggled, this,
            [this] { canvas_->setOverlay(curves_, scopes_, histogram_->isChecked()); });
    connect(canvas_, &CurveCanvas::changed, this, &CurveDialog::applyCurve);
    connect(canvas_, &CurveCanvas::selectionChanged, this, &CurveDialog::updateSelection);
    connect(delete_, &QPushButton::clicked, canvas_, &CurveCanvas::deleteSelectedPoint);
    connect(input_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (!syncing_ && canvas_->selectedPoint() >= 0)
            canvas_->setSelectedPoint(float(value / 100), canvas_->curve()[canvas_->selectedPoint()].y);
    });
    connect(output_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (!syncing_ && canvas_->selectedPoint() >= 0)
            canvas_->setSelectedPoint(canvas_->curve()[canvas_->selectedPoint()].x, float(value / 100));
    });
    connect(point_ev_, &QDoubleSpinBox::valueChanged, this, [this](double ev) {
        const int i = canvas_->selectedPoint();
        if (syncing_ || i < 0 || !point_ev_->isEnabled())
            return;
        const float x = canvas_->curve()[i].x;
        if (channel() >= 4) {
            canvas_->setSelectedPoint(x, float(.5 + ev / selectiveScale(channel() - 4)));
            return;
        }
        const double scale = std::log1p(double(curves_.range));
        const float y = float(std::log1p(std::expm1(x * scale) * std::exp2(ev)) / scale);
        canvas_->setSelectedPoint(x, y);
    });
    auto *help = new ControlHelp(
        "Custom curves",
        "<p><b>Preview affected colors</b> shows a selected point’s reach on the photo. Auto follows "
        "the curve shape. Enter a half-width in degrees for hue or percent of the graph for other inputs. "
        "<b>Set band</b> adds anchors where space permits. Undo restores the previous curve.</p>"
        "<p><b>Selective curves</b> read the same pixel after Y and RGB. Choose Luma vs Sat to adjust "
        "color intensity by brightness, or Hue vs Luma to adjust brightness by color. The center line "
        "means no change. Place anchors on both sides of the range you want to edit. "
        "Hue wraps at red. Both ends move together. Pick from photo samples the selected input.</p>"
        "<p><b>Start with Y</b> to shape brightness without separate RGB changes. Add a point in the shadows "
        "and lift it to brighten them; lower a highlight point to soften bright areas. A gentle S adds "
        "contrast.</p>"
        "<table border='1' cellspacing='0'><tr><th>Problem</th><th>Try</th><th>Watch for</th></tr>"
        "<tr><td>Too strong</td><td>Lower Strength</td><td>Points stay stored; the effect is blended "
        "back</td></tr>"
        "<tr><td>Unwanted color cast</td><td>Reset individual R/G/B curves or use Y</td><td>RGB curves "
        "change color balance</td></tr>"
        "<tr><td>Solarized or reversed contrast</td><td>Remove a descending section</td><td>Peaks/dips "
        "intentionally invert local tone order</td></tr>"
        "<tr><td>Bright detail is beyond the graph</td><td>Increase Graph headroom in Detailed "
        "controls</td><td>The same points then target different light levels</td></tr></table>"
        "<p><b>Pick from photo</b> samples the tone entering the selected curve. For R/G/B this is after the "
        "master Y curve, before the color-channel curves. A new point lies on the current curve; a nearby "
        "existing point is selected. Click a tone anywhere; local curves still affect only their mask.</p>"
        "<p>To darken a narrow range, choose <b>Local smooth</b>. Place an anchor on each side of the tone "
        "you want to change. Select the middle point and enter <b>−0.05 EV</b> in Point change. "
        "The effect tapers to zero at the anchors. Point change is measured at full curve strength.</p>"
        "<p>Use the wheel to zoom around the pointer, or + to zoom around the selected point. " + QString::fromLatin1(panHint) +
        " You can also pan with the middle mouse button. Fit restores the full graph. Shift-drag holds the input fixed and moves the output at "
        "one tenth speed. Up/Down nudges output by 0.1 percentage points, or 0.01 with Shift.</p>"
        "<p>Release applies a drag. Right-click/Delete removes an interior point. Link RGB "
        "makes subsequent R/G/B edits shared; Y stays separate. "
        "The histogram and adjacent scopes show the <b>edited output</b>, not a frozen input reference.</p>",
        "<p><b>Input</b> moves the selected point along the tonal range. <b>Output</b> sets its destination. "
        "Endpoints stay at input 0/100%; their output can move. "
        "Select a point on the graph first. Neighboring points cannot cross.</p>"
        "<p><b>Local smooth</b> shapes each interval using its two endpoints. Lowering a point vertically "
        "can only lower the curve between its neighboring anchors. <b>Classic smooth</b> shares a tangent "
        "across each anchor. Its slope can change on the far side of a neighboring anchor. "
        "<b>Straight segments</b> uses linear segments and preserves old project behavior. Neither setting "
        "blurs pixels.</p>"
        "<p><b>Graph headroom</b> sets the linear-light value at 100%: 1×, 4× (+2 stops), or 16× (+4 stops). "
        "The tone coordinate is log(1 + light) / log(1 + headroom). "
        "The dashed lines mark 0 EV, linear 1.0: the configured reference white on both axes. Negative "
        "values and highlights beyond the range retain their "
        "offsets; this is not a clipping limit. Changing headroom changes where all points act.</p>"
        "<p><b>Strength</b> blends each channel's mapped linear light with its input. Y scales RGB together "
        "to retain ratios; separate RGB curves can change saturation and hue. "
        "SDR viewing/export can clip even when the float curve output still contains the values. Inspect HDR "
        "scopes when adjusting highlights.</p>",
        this);
    help->setObjectName("curveHelp");
    connect(help, &ControlHelp::undoRequested, this, &CurveDialog::undoRequested);
    connect(help, &ControlHelp::redoRequested, this, &CurveDialog::redoRequested);
    help->controls()->addRow("Graph headroom", range_);
    help->controls()->addRow("Selected point input", input_);
    help->controls()->addRow("Selected point output", output_);
    help->controls()->addRow(delete_);
    auto *helpButton = new QToolButton(this);
    helpButton->setObjectName("curveHelpButton");
    helpButton->setText("?");
    helpButton->setMinimumSize(28, 28);
    helpButton->setToolTip("Help and detailed curve controls");
    toolbar->insertWidget(toolbar->count() - 1, helpButton);
    connect(helpButton, &QToolButton::clicked, this, [help] {
        help->show();
        help->raise();
        help->activateWindow();
    });
    refresh();
}
int CurveDialog::channel() const {
    return mode_->currentIndex() == 0 ? channels_->checkedId() : 3 + mode_->currentIndex();
}
void CurveDialog::setPicking(bool active) {
    const QSignalBlocker block(pick_);
    pick_->setChecked(active);
}
void CurveDialog::setPhotoToolsVisible(bool visible) {
    pick_->setVisible(visible);
    histogram_->setVisible(visible);
    scope_plot_->parentWidget()->setVisible(visible);
    pick_status_->setVisible(visible);
}
void CurveDialog::pickError(const QString &message) {
    setPicking(false);
    pick_status_->setText(message);
}
void CurveDialog::picked(float input) {
    setPicking(false);
    if (!std::isfinite(input)) {
        pickError("This tone cannot be sampled.");
        return;
    }
    const int index = channel() - 4;
    const bool light = index < 0 || index == LumaSat;
    if (light && input > curves_.range) {
        pickError(QString("Tone %1 is beyond this graph. Increase Graph headroom in ? and pick again.")
                      .arg(input, 0, 'g', 4));
        return;
    }
    const float x = light ? std::log1p(std::max(0.f, input)) / std::log1p(curves_.range) : input;
    if (!canvas_->addPointAt(x)) {
        pickError("This curve already has 32 points. Remove a point first.");
        return;
    }
    if (!light) {
        pick_status_->setText(hue_input(index) ? tr("Input hue %1°").arg(input * 360, 0, 'f', 1)
                                               : tr("Input saturation %1%").arg(input * 100, 0, 'f', 1));
        return;
    }
    const auto ev =
        input > 0 ? QString::number(std::log2(input), 'f', 2) + " EV" : QString("black / negative");
    auto status = tr("Input %1 · %2").arg(input, 0, 'g', 4).arg(ev);
    if (index == LumaSat)
        status += tr(". Adjust Point change to vary saturation at this brightness.");
    else
        status += tr(". Adjust Point change to move this tone in stops.");
    pick_status_->setText(status);
}
float CurveDialog::bandWidth() const {
    return float(band_->value() / (hue_input(channel() - 4) ? 360. : 100.));
}
void CurveDialog::stopPreview() {
    preview_->setChecked(false);
}
void CurveDialog::hideEvent(QHideEvent *event) {
    if (!pick_->isChecked())
        stopPreview();
    QDialog::hideEvent(event);
}
void CurveDialog::setPreviewData(std::shared_ptr<const CurvePreview> data, const QString &error) {
    inputs_ = std::move(data);
    affected_->status = error.isEmpty() ? tr("Sampling curve inputs…") : error;
    updateBand();
}
void CurveDialog::updateBand() {
    const bool enabled = preview_->isChecked();
    const bool selected = canvas_->selectedPoint() >= 0;
    band_->setEnabled(enabled && selected);
    anchor_->setEnabled(enabled && selected && band_->value() > 0);
    if (!enabled) {
        scope_caption_->setText(normal_caption_);
        canvas_->setInfluence({});
        affected_->photo = {};
        return;
    }
    auto weights = canvas_->pointInfluence(bandWidth());
    const float strength = float(amount_->value() / 100);
    for (auto &weight : weights)
        weight *= strength;
    if (!selected || !inputs_) {
        affected_->photo = {};
        if (!selected)
            affected_->status = tr("Select a point or pick a color from the photo.");
    } else {
        auto photo = inputs_->photo.convertToFormat(QImage::Format_RGB32);
        const bool linked = channel() >= 1 && channel() <= 3 && link_->isChecked();
        const auto weightAt = [&](float x) {
            return weights[qRound(std::clamp(x, 0.f, 1.f) * (weights.size() - 1))];
        };
        for (int y = 0; y < photo.height(); ++y) {
            auto *row = reinterpret_cast<QRgb *>(photo.scanLine(y));
            for (int x = 0; x < photo.width(); ++x) {
                const auto &sample = inputs_->samples[size_t(y) * photo.width() + x];
                float weight = weightAt(sample.input);
                if (linked)
                    for (float coordinate : sample.rgb)
                        weight = std::max(weight, weightAt(coordinate));
                const float amount = sample.coverage * weight;
                const auto rgb = row[x];
                const float dim = 14 + .21f * qGray(rgb);
                row[x] = qRgb(qRound(std::lerp(dim, float(qRed(rgb)), amount)),
                              qRound(std::lerp(dim, float(qGreen(rgb)), amount)),
                              qRound(std::lerp(dim, float(qBlue(rgb)), amount)));
            }
        }
        affected_->photo = std::move(photo);
    }
    canvas_->setInfluence(std::move(weights));
    affected_->update();
    scope_caption_->setText(bandWidth() > 0
        ? tr("Proposed band · Set band adds anchors up to the nearest existing points.")
        : tr("Point influence · Stronger areas retain more color. Other areas fade to gray."));
}
void CurveDialog::closeEvent(QCloseEvent *event) {
    setPicking(false);
    stopPreview();
    emit pickRequested(false);
    QDialog::closeEvent(event);
}
void CurveDialog::applyCurve(const Curve &curve) {
    const int selected = channel();
    if (selected >= 4)
        curves_.selective[selected - 4].points = curve;
    else
        curves_.channels[selected] = curve;
    if (selected > 0 && selected < 4 && link_->isChecked())
        for (int c = 1; c < 4; ++c)
            curves_.channels[c] = curve;
    canvas_->setOverlay(curves_, scopes_, histogram_->isChecked());
    emit edited(curves_);
}
void CurveDialog::updateSelection() {
    const QSignalBlocker a(input_), b(output_), c(point_ev_);
    updateBand();
    const int index = canvas_->selectedPoint();
    const bool interior = index > 0 && index < int(canvas_->curve().size()) - 1;
    input_->setEnabled(interior);
    output_->setEnabled(index >= 0);
    delete_->setEnabled(interior);
    const bool evDefined = index >= 0 && canvas_->curve()[index].x > 0 && canvas_->curve()[index].y > 0;
    const int mode = channel() - 4;
    point_ev_->setEnabled(mode >= 0 ? index >= 0 : evDefined);
    if (mode >= 0 && index >= 0)
        point_ev_->setValue((canvas_->curve()[index].y - .5) * selectiveScale(mode));
    else if (evDefined) {
        const auto point = canvas_->curve()[index];
        const double scale = std::log1p(double(curves_.range));
        point_ev_->setValue(std::log2(std::expm1(point.y * scale) / std::expm1(point.x * scale)));
    } else
        point_ev_->setValue(mode >= 0 ? 0 : point_ev_->minimum());
    if (index >= 0) {
        input_->setValue(canvas_->curve()[index].x * 100);
        output_->setValue(canvas_->curve()[index].y * 100);
    }
}
void CurveDialog::setScopes(std::shared_ptr<const Scopes> scopes) {
    scopes_ = std::move(scopes);
    canvas_->setOverlay(curves_, scopes_, histogram_->isChecked());
    scope_plot_->setData(scopes_);
}
void CurveDialog::setCurves(const Curves &curves) {
    if (curves_ == curves)
        return;
    curves_ = curves;
    refresh();
}
void CurveDialog::refresh() {
    syncing_ = true;
    range_->setCurrentIndex(range_->findData(curves_.range));
    interpolation_->setCurrentIndex(interpolation_->findData(int(curves_.interpolation)));
    const int selected = channel(), index = selected - 4;
    const bool newDomain = preview_channel_ != selected;
    preview_channel_ = selected;
    if (newDomain) {
        band_->setValue(0);
        inputs_.reset();
    }
    band_->setDecimals(hue_input(index) ? 1 : 2);
    band_->setRange(0, hue_input(index) ? 180 : 100);
    band_->setSingleStep(hue_input(index) ? 2. : .5);
    band_->setSuffix(hue_input(index) ? tr("°") : tr(" %"));
    const bool selective = index >= 0;
    for (auto *button : channels_->buttons())
        button->setVisible(!selective);
    link_->setVisible(!selective);
    tone_presets_->setVisible(!selective);
    const bool light = !selective || index == LumaSat;
    histogram_->setEnabled(light);
    range_->setEnabled(light);
    const auto scale = selectiveScale(index);
    point_ev_->setRange(selective ? -.5 * scale : -128, selective ? .5 * scale : 128);
    point_ev_->setSpecialValueText(selective ? QString{} : tr("—"));
    point_ev_->setSingleStep(selective && !luma_output(index) ? 1 : .01);
    point_ev_->setSuffix(selective ? selectiveUnit(index) : tr(" EV"));
    point_ev_->setToolTip(selective ? tr("Change at this input. Zero leaves it unchanged.")
                                    : tr("Output relative to the selected input at full curve strength."));
    const auto &curve = selective ? curves_.selective[index].points : curves_.channels[selected];
    const float strength = selective ? curves_.selective[index].amount : curves_.amount[selected];
    amount_->setValue(strength * 100);
    canvas_->setCurve(curve, curves_.range, selected, curves_.interpolation);
    canvas_->setOverlay(curves_, scopes_, histogram_->isChecked());
    updateSelection();
    syncing_ = false;
    if (newDomain && preview_->isChecked())
        emit previewRequested(selected);
}
void CurveDialog::keyPressEvent(QKeyEvent *event) {
    if (event->matches(QKeySequence::Undo)) {
        emit undoRequested();
        event->accept();
        return;
    }
    if (event->matches(QKeySequence::Redo)) {
        emit redoRequested();
        event->accept();
        return;
    }
    QDialog::keyPressEvent(event);
}
}

// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "mask_edge_controls.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QThreadPool>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtConcurrent>
#include <algorithm>
#include <cmath>

namespace rawdev::gui {
QThreadPool *mask_refinement_pool() {
    static QThreadPool pool;
    static const bool configured = (pool.setMaxThreadCount(1), pool.setExpiryTimeout(-1), true);
    (void)configured;
    return &pool;
}
namespace {
const std::array<std::string, 4> profiles{"smooth", "linear", "hold", "taper"};
QDoubleSpinBox *number(QWidget *parent, const char *name, double min, double max, const QString &suffix) {
    auto *n = new QDoubleSpinBox(parent);
    n->setObjectName(name);
    n->setRange(min, max);
    n->setDecimals(1);
    n->setSuffix(suffix);
    n->setKeyboardTracking(false);
    return n;
}
class FeatherPlot : public QWidget {
  public:
    MaskFeather value;
    explicit FeatherPlot(QWidget *parent) : QWidget(parent) {
        setObjectName("featherCurvePreview");
        setMinimumSize(320, 220);
        setAccessibleName("Feather falloff: distance from outline versus mask strength");
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF plot(54, 28, width() - 75, height() - 80);
        const double lo = std::min(0.f, value.start), hi = std::max(0.f, value.end),
                     pad = std::max(2., (hi - lo) * .22), a = lo - pad, b = hi + pad;
        const auto x = [&](double d) { return plot.left() + (d - a) / (b - a) * plot.width(); };
        const auto y = [&](double v) { return plot.bottom() - v * plot.height(); };
        p.setPen(palette().mid().color());
        p.drawRect(plot);
        for (float v : {0.f, .5f, 1.f}) {
            p.setPen(palette().mid().color());
            p.drawLine(QPointF(plot.left(), y(v)), QPointF(plot.right(), y(v)));
            p.setPen(palette().text().color());
            p.drawText(QRectF(0, y(v) - 10, 45, 20), Qt::AlignRight | Qt::AlignVCenter,
                       QString::number(v * 100) + "%");
        }
        p.setPen(QPen(palette().text().color(), 1, Qt::DashLine));
        p.drawLine(QPointF(x(0), plot.top()), QPointF(x(0), plot.bottom()));
        p.setPen(palette().text().color());
        p.drawText(QRectF(x(0) - 36, 2, 72, 22), Qt::AlignCenter, "Outline");
        const std::array<double, 3> ticks{a, 0, b};
        for (const auto d : ticks) {
            const double cx = std::clamp(x(d), plot.left() + 24, plot.right() - 24);
            p.drawText(QRectF(cx - 25, plot.bottom() + 5, 50, 20), Qt::AlignCenter,
                       QString::number(d, 'f', 1));
        }
        p.drawText(QRectF(plot.left(), height() - 25, plot.width(), 22), Qt::AlignCenter,
                   "Inside (−)   ·   Image pixels   ·   Outside (+)");
        QPainterPath path;
        for (int i = 0; i <= 300; ++i) {
            const double d = a + (b - a) * i / 300.;
            const float w = value.enabled ? feather_weight(float(d), value) : float(d <= 0);
            const QPointF point(x(d), y(w));
            if (!i)
                path.moveTo(point);
            else
                path.lineTo(point);
        }
        p.setClipRect(plot.adjusted(-1, -1, 1, 1));
        p.setPen(QPen(palette().highlight().color().lighter(145), 2.5));
        p.drawPath(path);
    }
};
}
MaskEdgeControls::MaskEdgeControls(QWidget *parent) : QWidget(parent) {
    setObjectName("maskEdgeControls");
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    cleanup_ = new QGroupBox("1 · Hole cleanup", this);
    matte_ = new QCheckBox(this);
    matte_->setObjectName("edgeUseMatte");
    matte_->setToolTip(tr("Use saved fractional coverage. Uncheck for standard cleanup, refinement and feathering."));
    layout->addWidget(matte_);
    auto *clean = new QFormLayout(cleanup_);
    holes_ = new QCheckBox("Fill small enclosed holes", cleanup_);
    holes_->setObjectName("edgeHoles");
    hole_size_ = number(this, "edgeHoleSize", 0, 2000, " px");
    hole_size_->setToolTip("Fill enclosed holes up to the area of a circle with this diameter, in original "
                           "image pixels. Border-connected gaps remain open.");
    clean->addRow(holes_);
    clean->addRow("Maximum hole size", hole_size_);
    layout->addWidget(cleanup_);
    refinement_ = new QGroupBox("2 · Edge refinement", this);
    auto *refine = new QFormLayout(refinement_);
    refine_ = new QCheckBox("Follow photograph edges", refinement_);
    refine_->setObjectName("edgeRefine");
    radius_ = number(this, "edgeRadius", 1, 128, " px");
    amount_ = number(this, "edgeAmount", 0, 100, " %");
    refine->addRow(refine_);
    refine->addRow("Search radius", radius_);
    refine->addRow("Amount", amount_);
    layout->addWidget(refinement_);
    auto *feather = new QGroupBox("Feather", this);
    feather_group_ = feather;
    connect(matte_, &QCheckBox::toggled, this, [this](bool enabled) {
        for (auto *section : {cleanup_, refinement_, feather_group_})
            section->setEnabled(!enabled);
        notify();
    });
    auto *form = new QFormLayout(feather);
    enabled_ = new QCheckBox("Enable feather", feather);
    enabled_->setObjectName("edgeFeatherEnabled");
    width_ = number(this, "edgeFeatherWidth", 0, 4000, " px");
    placement_ = new QComboBox(this);
    placement_->setObjectName("edgeFeatherPlacement");
    placement_->addItems({"Inside", "Centered", "Outside", "Custom"});
    curve_ = new QComboBox(this);
    curve_->setObjectName("edgeFeatherCurve");
    curve_->addItems({"Smooth S-curve", "Linear", "Hold, then fall", "Quick fall, long tail"});
    form->addRow(enabled_);
    form->addRow("Transition width", width_);
    form->addRow("Placement", placement_);
    form->addRow("Falloff", curve_);
    auto *toggle = new QToolButton(this);
    toggle->setObjectName("edgeAdvanced");
    toggle->setText("Advanced: exact start / end");
    toggle->setCheckable(true);
    toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    toggle->setArrowType(Qt::RightArrow);
    form->addRow(toggle);
    advanced_ = new QWidget(this);
    auto *advanced = new QFormLayout(advanced_);
    advanced->setContentsMargins(0, 0, 0, 0);
    start_ = number(this, "edgeFeatherStart", -2000, 2000, " px");
    end_ = number(this, "edgeFeatherEnd", -2000, 2000, " px");
    advanced->addRow("Start · 100% strength", start_);
    advanced->addRow("End · 0% strength", end_);
    auto *units = new QLabel("0 = outline before feathering · negative = inside · positive = outside", this);
    units->setWordWrap(true);
    advanced->addRow(units);
    form->addRow(advanced_);
    advanced_->hide();
    connect(toggle, &QToolButton::toggled, this, [this, toggle](bool on) {
        advanced_->setVisible(on);
        toggle->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
    });
    layout->addWidget(feather);
    auto *help = new QPushButton("?  How these settings affect the mask", this);
    help->setObjectName("edgeHelp");
    help->setAutoDefault(false);
    layout->addWidget(help);
    connect(help, &QPushButton::clicked, this, &MaskEdgeControls::showHelp);
    for (auto *n : {hole_size_, radius_, amount_})
        connect(n, &QDoubleSpinBox::valueChanged, this, [this] { notify(); });
    for (auto *box : {holes_, refine_, enabled_})
        connect(box, &QCheckBox::toggled, this, [this] { notify(); });
    connect(curve_, &QComboBox::currentIndexChanged, this, [this] { notify(); });
    const auto simple = [this] {
        if (syncing_)
            return;
        const QScopedValueRollback guard(syncing_, true);
        const float w = float(width_->value());
        float a = float(start_->value()), b = float(end_->value());
        switch (placement_->currentIndex()) {
        case 0:
            a = -w;
            b = 0;
            break;
        case 1:
            a = -w / 2;
            b = w / 2;
            break;
        case 2:
            a = 0;
            b = w;
            break;
        default: {
            const float center = (a + b) / 2;
            a = center - w / 2;
            b = center + w / 2;
            break;
        }
        }
        a = std::clamp(a, -2000.f, 2000.f);
        b = std::clamp(b, a, 2000.f);
        start_->setValue(a);
        end_->setValue(b);
    };
    connect(width_, &QDoubleSpinBox::valueChanged, this, [this, simple] {
        if (syncing_)
            return;
        simple();
        syncSimple();
        notify();
    });
    connect(placement_, &QComboBox::currentIndexChanged, this, [this, simple] {
        if (syncing_)
            return;
        simple();
        syncSimple();
        notify();
    });
    connect(start_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        if (syncing_)
            return;
        {
            const QScopedValueRollback g(syncing_, true);
            if (v > end_->value())
                end_->setValue(v);
        }
        syncSimple();
        notify();
    });
    connect(end_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        if (syncing_)
            return;
        {
            const QScopedValueRollback g(syncing_, true);
            if (v < start_->value())
                start_->setValue(v);
        }
        syncSimple();
        notify();
    });
    setSettings({}, {}, true);
}
MaskFeather MaskEdgeControls::feather() const {
    return {enabled_->isChecked(), float(start_->value()), float(end_->value()),
            profiles[curve_->currentIndex()], true};
}
MaskEdgeSettings MaskEdgeControls::edges() const {
    return {holes_->isChecked(), refine_->isChecked(), float(hole_size_->value()), float(radius_->value()),
            float(amount_->value() / 100), matte_->isChecked()};
}
void MaskEdgeControls::syncSimple() {
    const QScopedValueRollback guard(syncing_, true);
    const double a = start_->value(), b = end_->value();
    width_->setValue(b - a);
    placement_->setCurrentIndex(std::abs(b) < .01       ? 0
                                : std::abs(a + b) < .01 ? 1
                                : std::abs(a) < .01     ? 2
                                                        : 3);
}
void MaskEdgeControls::setSettings(const MaskFeather &f, const MaskEdgeSettings &e, bool raster,
                                   bool reference, int matteRadius) {
    const QScopedValueRollback guard(syncing_, true);
    matte_->setVisible(raster && matteRadius > 0);
    matte_->setText(tr("Use ViTMatte edges (±%1 px)").arg(matteRadius));
    matte_->setChecked(raster && matteRadius > 0 && e.use_matte);
    cleanup_->setVisible(raster);
    refinement_->setVisible(raster);
    refine_->setEnabled(reference);
    refine_->setToolTip(
        reference ? "Use the saved photograph to refine boundaries. This is not hair/transparency matting."
                  : "This older mask has no saved reference image. Reselect the object to enable "
                    "image-guided refinement.");
    holes_->setChecked(e.holes);
    hole_size_->setValue(e.hole_size);
    refine_->setChecked(e.refine && reference);
    radius_->setValue(e.radius);
    amount_->setValue(e.amount * 100);
    enabled_->setChecked(f.enabled);
    start_->setValue(f.start);
    end_->setValue(f.end);
    curve_->setCurrentIndex(int(std::find(profiles.begin(), profiles.end(), f.curve) - profiles.begin()));
    syncSimple();
    hole_size_->setEnabled(e.holes);
    radius_->setEnabled(e.refine && reference);
    amount_->setEnabled(e.refine && reference);
    for (auto *w : std::array<QWidget *, 5>{width_, placement_, curve_, start_, end_})
        w->setEnabled(f.enabled);
}
void MaskEdgeControls::notify() {
    if (syncing_)
        return;
    const auto f = feather();
    const auto e = edges();
    hole_size_->setEnabled(e.holes);
    radius_->setEnabled(e.refine);
    amount_->setEnabled(e.refine);
    for (auto *w : std::array<QWidget *, 5>{width_, placement_, curve_, start_, end_})
        w->setEnabled(f.enabled);
    emit changed(f, e);
}
void MaskEdgeControls::showHelp() {
    if (help_) {
        help_->show();
        help_->raise();
        return;
    }
    auto *dialog = new QDialog(this);
    help_ = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName("maskEdgeHelp");
    dialog->setWindowTitle("Mask edges · live falloff preview");
    dialog->resize(620, 560);
    auto *layout = new QVBoxLayout(dialog);
    auto *text = new QLabel(
        "<b>ViTMatte-B</b> in Select object or Repair selection estimates partial coverage directly. "
        "Use a narrow band for frames and a wide band for stray hairs. Switch off AI edges to use the "
        "three standard stages instead.<br><br>"
        "Hole cleanup fills enclosed gaps up to the area of a circle of the chosen diameter; it does not "
        "fill notches connected to the "
        "outside. "
        "Edge refinement follows brightness boundaries within the search radius using the saved photograph. "
        "Large radii can follow the wrong nearby detail; reduce Amount to keep more of the original "
        "selection. Cleanup, edge refinement and feathering act on the painted mask.<br><br>"
        "<b>Feather controls adjustment strength.</b> Start is 100%, End is 0%; negative distances are "
        "inside the cleaned/refined outline, before feathering. "
        "Inside, Centered and Outside are presets for those same endpoints. A zero-width transition is a "
        "hard edge. "
        "Linear falls at a constant rate; Smooth eases both ends; Hold retains more strength; Quick fall "
        "tapers sooner. "
        "The curve below follows the controls while this window is open. It does not estimate physical "
        "transparency.",
        dialog);
    text->setWordWrap(true);
    layout->addWidget(text);
    auto *plot = new FeatherPlot(dialog);
    plot->value = feather();
    layout->addWidget(plot, 1);
    auto *detail = new QLabel(dialog);
    detail->setObjectName("featherCurveDetail");
    detail->setWordWrap(true);
    layout->addWidget(detail);
    const auto update = [plot, detail](const MaskFeather &f) {
        plot->value = f;
        plot->update();
        detail->setText(QString("Start %1 px · End %2 px · Outline strength %3% · %4")
                            .arg(f.start)
                            .arg(f.end)
                            .arg(f.enabled ? feather_weight(0, f) * 100 : 100, 0, 'f', 1)
                            .arg(f.enabled ? QString::fromStdString(f.curve) : "Feather disabled"));
    };
    update(feather());
    connect(this, &MaskEdgeControls::changed, dialog, [update](const auto &f, const auto &) { update(f); });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
    layout->addWidget(buttons);
    dialog->show();
}
MaskEdgeDialog::MaskEdgeDialog(const MaskShape &shape, QWidget *parent)
    : QDialog(parent), shape_(shape), committed_(shape), generation_(std::make_shared<std::atomic_int>(0)) {
    setAttribute(Qt::WA_DeleteOnClose);
    setObjectName("maskEdgeDialog");
    setWindowTitle("Refine mask edges");
    resize(430, 610);
    auto *layout = new QVBoxLayout(this);
    controls_ = new MaskEdgeControls(this);
    layout->addWidget(controls_);
    if (shape_.kind == "raster" && !shape_.source.logits) {
        auto &s = shape_.source;
        s.width = shape_.raster.width;
        s.height = shape_.raster.height;
        s.has_reference = false;
        // Legacy masks have coverage only. Keep that source so feather/cleanup are reversible.
        if (s.width <= 1024 && s.height <= 1024) {
            auto scores = std::make_shared<std::vector<float>>(shape_.raster.pixels->size());
            for (size_t i = 0; i < scores->size(); ++i)
                (*scores)[i] = ((*shape_.raster.pixels)[i] / 255.f - .5f) * 20;
            s.logits = scores;
            const int w = std::max(1, int(std::abs(shape_.points[1].x - shape_.points[0].x))),
                      h = std::max(1, int(std::abs(shape_.points[1].y - shape_.points[0].y)));
            if (w <= 16384 && h <= 16384 && size_t(w) * h <= 64u * 1024 * 1024)
                s.guide = {w, h, std::make_shared<const std::vector<unsigned char>>(size_t(w) * h, 128)};
            else
                s = {};
        }
    }
    if (!shape_.feathering.configured && !shape_.feathering.enabled && shape_.kind != "raster")
        shape_.feathering = {true, -shape_.feather, 0, "smooth"};
    if (!shape.source.logits)
        legacy_source_ = shape_.source;
    controls_->setSettings(shape_.feathering, shape_.edges, shape_.kind == "raster",
                           shape_.source.has_reference, shape_.source.matte_radius);
    status_ = new QLabel(this);
    status_->setWordWrap(true);
    layout->addWidget(status_);
    timer_ = new QTimer(this);
    timer_->setSingleShot(true);
    timer_->setInterval(120);
    connect(timer_, &QTimer::timeout, this, &MaskEdgeDialog::start);
    connect(controls_, &MaskEdgeControls::changed, this, [this](const auto &f, const auto &e) {
        shape_.feathering = f;
        shape_.edges = e;
        pending_ = true;
        ++*generation_;
        timer_->start();
        status_->setText("Updating mask…");
    });
    connect(&watcher_, &QFutureWatcher<Work>::finished, this, [this] {
        // isRunning() can go false on the worker before the UI has committed
        // the result. Keep this generation busy until its queued callback runs.
        running_generation_ = 0;
        const auto result = watcher_.result();
        if (result.generation != generation_->load()) {
            if (pending_)
                timer_->start();
            return;
        }
        if (!result.error.isEmpty()) {
            closing_.reset();
            controls_->setEnabled(true);
            status_->setText(result.error);
            return;
        }
        shape_ = result.shape;
        committed_ = shape_;
        status_->setText("Updated · settings and original selection are saved with the project");
        emit edited(shape_);
        if (closing_)
            QDialog::done(*closing_);
    });
    connect(this, &QDialog::finished, this, [this] {
        pending_ = false;
        timer_->stop();
        ++*generation_;
    });
    auto *close = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(close, &QDialogButtonBox::rejected, this, &QDialog::close);
    layout->addWidget(close);
}
MaskEdgeDialog::~MaskEdgeDialog() {
    ++*generation_;
}
void MaskEdgeDialog::done(int result) {
    // A user can close immediately after typing, before the debounce timer or
    // the worker has delivered the final mask. Finish that generation first.
    if (auto *spin = qobject_cast<QAbstractSpinBox *>(focusWidget()))
        spin->interpretText();
    if (!busy()) {
        QDialog::done(result);
        return;
    }
    closing_ = result;
    controls_->setEnabled(false);
    timer_->stop();
    start();
}
void MaskEdgeDialog::discard() {
    // Called when the document or the edited target is no longer available.
    closing_.reset();
    QDialog::done(QDialog::Rejected);
}
bool MaskEdgeDialog::busy() const {
    return pending_ || timer_->isActive() || running_generation_ != 0;
}
void MaskEdgeDialog::setShape(const MaskShape &s) {
    if (s.feathering == committed_.feathering && s.edges == committed_.edges &&
        s.source == committed_.source && s.feather == committed_.feather)
        return;
    ++*generation_;
    pending_ = false;
    timer_->stop();
    if (closing_) {
        discard();
        return;
    }
    shape_ = committed_ = s;
    if (!shape_.source.logits && legacy_source_.logits)
        shape_.source = legacy_source_;
    if (!shape_.feathering.configured && !shape_.feathering.enabled && shape_.kind != "raster")
        shape_.feathering = {true, -shape_.feather, 0, "smooth"};
    controls_->setSettings(shape_.feathering, shape_.edges, shape_.kind == "raster",
                           shape_.source.has_reference, shape_.source.matte_radius);
}
void MaskEdgeDialog::start() {
    if (running_generation_ || !pending_)
        return;
    pending_ = false;
    const int id = generation_->load();
    running_generation_ = id;
    const auto token = generation_;
    const auto shape = shape_;
    watcher_.setFuture(
        QtConcurrent::run(mask_refinement_pool(), [id, token, shape, refinement = refinement_] {
            Work result{shape, {}, id};
            try {
                if (shape.kind == "raster")
                    result.shape.raster = refinement->refine(shape.source, shape.edges, shape.feathering,
                                                             [&] { return token->load() != id; });
                else if (!shape.feathering.enabled)
                    result.shape.feather = 0;
            } catch (const std::exception &e) {
                result.error = QString::fromUtf8(e.what());
            }
            return result;
        }));
}
}

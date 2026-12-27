// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "viewport.hpp"
#include <QHelpEvent>
#include <QToolTip>
#include <QColorSpace>
#include <QColorDialog>
#include <QActionGroup>
#include <QContextMenuEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QScreen>
#include <QSettings>
#include <QShowEvent>
#include <QTimer>
#include <QWheelEvent>
#include <QtConcurrentRun>
#include <algorithm>
#include <cmath>

namespace rawdev::gui {
Viewport::Viewport(QWidget *parent) : QWidget(parent) {
    QSettings settings;
    const QColor saved(settings.value("view/backgroundColor").toString());
    canvas_color_ = saved.isValid() ? QColor::fromRgb(saved.rgb())
                                    : QColor(settings.value("view/whiteBackground", false).toBool() ? Qt::white : Qt::black);
    masks_ = std::make_unique<MaskOverlay>(*this);
    crop_ = std::make_unique<CropOverlay>(*this);
    setObjectName("viewport");
    setMinimumSize(320, 240);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::OpenHandCursor);
    frame_retry_.setSingleShot(true);
    frame_retry_.setTimerType(Qt::PreciseTimer);
    connect(&frame_retry_, &QTimer::timeout, this, [this] { update(); });
    probe_timer_.setSingleShot(true);
    connect(&probe_timer_, &QTimer::timeout, this, &Viewport::readHoverPixel);
    display_pool_.setMaxThreadCount(1);
    connect(&display_watcher_, &QFutureWatcher<DisplayQuery>::finished, this, [this] {
        const auto result = display_watcher_.result();
        if (result.window != std::uintptr_t(winId()))
            return;
        const bool changed = !display_checked_ || display_ != result.info;
        const bool hadRenderer = gpuActive();
        const auto previousError = hdr_error_;
        display_checked_ = true;
        display_ = result.info;
        if (!result.error.isEmpty())
            hdr_error_ = result.error;
        ensureRenderer();
        if (changed || hadRenderer != gpuActive() || previousError != hdr_error_) {
            update();
            emit displayChanged();
        }
    });
    configure_presenter_widget(*this, false);
    auto *displayTimer = new QTimer(this);
    #ifdef Q_OS_MACOS
    displayTimer->setInterval(2000);
#else
    displayTimer->setInterval(1000);
#endif
    connect(displayTimer, &QTimer::timeout, this, [this] {
        if (isVisible())
            refreshDisplay();
    });
    displayTimer->start();
}
Viewport::~Viewport() {
    disconnect(&display_watcher_, nullptr, this, nullptr);
    display_pool_.waitForDone();
}
void Viewport::useNativePainting(bool enabled) {
    configure_presenter_widget(*this, enabled);
}
QPaintEngine *Viewport::paintEngine() const {
#ifdef Q_OS_MACOS
    return QWidget::paintEngine();
#else
    return hdr_ ? nullptr : QWidget::paintEngine();
#endif
}
void Viewport::setHdrEnabled(bool enabled) {
    hdr_enabled_ = enabled;
    // Keep one flip-model surface for the lifetime of the native window. GDI
    // updates to a window previously presented through DXGI may be ignored.
    update();
    emit displayChanged();
}
void Viewport::setCanvasColor(QColor color) {
    if (!color.isValid())
        return;
    canvas_color_ = QColor::fromRgb(color.rgb());
    QSettings().setValue("view/backgroundColor", canvas_color_.name());
    update();
}
void Viewport::contextMenuEvent(QContextMenuEvent *event) {
    const auto size = imageSize();
    if (event->reason() == QContextMenuEvent::Mouse && source_width_ &&
        QRectF(0, 0, size.width, size.height).contains(imageAt(event->pos()))) {
        event->ignore();
        return;
    }
    auto *menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addSection(tr("Canvas background"));
    auto *group = new QActionGroup(menu);
    for (int black : {0, 25, 50, 75, 100}) {
        const int level = qRound(255 * (100 - black) / 100.);
        const QColor color(level, level, level);
        const QString label = black == 0 ? tr("White") : black == 100 ? tr("100% black") : tr("%1% black").arg(black);
        auto *action = menu->addAction(label);
        action->setObjectName(QString("backgroundBlack%1").arg(black));
        group->addAction(action);
        action->setCheckable(true);
        action->setChecked(canvas_color_ == color);
        connect(action, &QAction::triggered, this, [this, color] { setCanvasColor(color); });
    }
    auto *custom = menu->addAction(tr("Custom color…"));
    custom->setObjectName("backgroundCustom");
    custom->setCheckable(true);
    group->addAction(custom);
    custom->setChecked(!group->checkedAction());
    connect(custom, &QAction::triggered, this, [this] {
        const QColor previous(QSettings().value("view/customBackgroundColor").toString());
        auto *picker = new QColorDialog(previous.isValid() ? previous : canvas_color_, this);
        picker->setWindowTitle(tr("Custom canvas color"));
        picker->setAttribute(Qt::WA_DeleteOnClose);
        connect(picker, &QColorDialog::colorSelected, this, [this](const QColor &color) {
            setCanvasColor(color);
            QSettings().setValue("view/customBackgroundColor", canvas_color_.name());
        });
        picker->open();
    });
    menu->popup(event->globalPos());
    event->accept();
}
void Viewport::setWhiteMode(WhiteMode mode) {
    white_mode_ = mode;
    update();
    emit displayChanged();
}
void Viewport::setExportWhite(float nits) {
    if (!std::isfinite(nits) || nits < 80 || nits > 500)
        throw std::invalid_argument("HDR export white must be 80–500 nits");
    export_white_ = nits;
    update();
    emit displayChanged();
}
void Viewport::setCustomWhite(float nits) {
    if (!std::isfinite(nits) || nits < 80 || nits > 500)
        throw std::invalid_argument("HDR preview white must be 80–500 nits");
    custom_white_ = nits;
    update();
    emit displayChanged();
}
float Viewport::photoWhiteNits() const {
    if (!hdr_enabled_ || !display_.hdr)
        return display_.hdr ? display_.white_nits : 80.f;
    return hdrReferenceWhiteNits();
}
float Viewport::hdrReferenceWhiteNits() const {
    if (white_mode_ == WhiteMode::System)
        return display_.hdr ? display_.white_nits : 80.f;
    return white_mode_ == WhiteMode::Export ? export_white_ : custom_white_;
}
QString Viewport::displayStatus() const {
#ifdef Q_OS_MACOS
    if (hdrActive()) {
        if (!display_.white_known)
            return tr("HDR · Relative white · %1× headroom").arg(display_.current_headroom, 0, 'f', 2);
        return tr("HDR · Photo white %1 nits · System white ≈%2 nits · Current peak ≈%3 nits (%4×)")
            .arg(photoWhiteNits(),0,'f',0).arg(display_.white_nits,0,'f',0)
            .arg(display_.peak_nits,0,'f',0).arg(display_.current_headroom,0,'f',2);
    }
#endif
    if (hdrActive())
        return QString("HDR · Photo white %1 nits · System white %2 nits%3")
            .arg(photoWhiteNits(), 0, 'f', 0)
            .arg(display_.white_nits, 0, 'f', 0)
            .arg(display_.peak_nits > 0
                     ? QString(" · Display peak %1 nits").arg(display_.peak_nits, 0, 'f', 0)
                     : QString());
    if (!hdr_enabled_)
        return "SDR sRGB preview";
    if (!display_checked_)
        return "Checking HDR display…";
    return hdr_error_.isEmpty() ? "SDR fallback · HDR is not active on this display"
                                : "SDR fallback · HDR renderer unavailable";
}
QString Viewport::displayDetails() const {
    auto details =
        QString("%1\n%2\nHDR is the default. Switch to SDR to compare highlight and gamut clipping.\n"
                "The HDR/SDR toggle affects only the preview. Edits and exports are unchanged.")
            .arg(display_.name, display_.adapter);
#ifdef Q_OS_MACOS
    if (const auto *preset = display_.activePreset())
        details += tr("\nmacOS preset: %1. Changing the preset affects every app on this display.").arg(preset->name);
#endif
    if (hdrActive()) {
        details +=
            "\nPhoto white can match HDR export, follow system white, or use a custom value. Highlights can "
            "exceed white."
            "\nSystem white is read from the system's SDR-content brightness setting; UI brightness follows "
            "it."
            "\nThe reported display peak comes from the system, not a measurement. Display limits still apply.";
#ifdef Q_OS_MACOS
        if (!display_.white_known)
            details += tr("\nAbsolute system white is unavailable. Photo white follows ordinary display white.");
        if (display_.reference_headroom>0)
            details += tr("\nReference rendering range: %1× SDR white.").arg(display_.reference_headroom);
#else
        if (!display_.white_known)
            details += "\nSystem reference white could not be read; using 80 nits.";
#endif
    }
    if (!hdr_error_.isEmpty())
        details += "\n" + hdr_error_;
    return details;
}
void Viewport::refreshDisplay() {
    if (!isVisible() || display_watcher_.isRunning())
        return;
    if (!native_presentation_available()) {
        if (!display_checked_) {
            display_checked_ = true;
            hdr_error_ = "HDR presentation requires the native window system.";
            emit displayChanged();
        }
        return;
    }
    const auto handle = std::uintptr_t(winId());
    // Driver/display enumeration must not block clicks or photo navigation.
    #ifdef Q_OS_MACOS
    auto info = query_display(handle);
    display_watcher_.setFuture(QtConcurrent::run(&display_pool_, [handle, info] {
#else
    display_watcher_.setFuture(QtConcurrent::run(&display_pool_, [handle] {
#endif
        DisplayQuery query;
        query.window = handle;
        try {
#ifdef Q_OS_MACOS
            query.info = mac_display_luminance(info);
#else
            query.info = query_display(handle);
#endif
        } catch (const std::exception &error) {
            query.error = QString::fromUtf8(error.what());
        }
        return query;
    }));
}
void Viewport::ensureRenderer() {
    try {
        const auto handle = std::uintptr_t(winId());
        if (hdr_ && hdr_window_ != handle)
            hdr_.reset();
        if (!hdr_ && (!hdr_retry_.isValid() || hdr_retry_.elapsed() >= 5000)) {
            hdr_ = std::make_unique<HdrRenderer>(handle);
            hdr_window_ = handle;
            ++renderer_creations_;
            hdr_error_.clear();
            hdr_retry_.invalidate();
            useNativePainting(true);
            update();
        }
    } catch (const std::exception &error) {
        hdr_.reset();
        hdr_error_ = QString::fromUtf8(error.what());
        hdr_retry_.start();
        useNativePainting(false);
        update();
    }
}
void Viewport::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    QTimer::singleShot(0, this, &Viewport::refreshDisplay);
}
View Viewport::view() const {
    return {std::max(1, qRound(width() * devicePixelRatioF())),
            std::max(1, qRound(height() * devicePixelRatioF())), center_x_, center_y_, zoom_};
}
void Viewport::frameNext(View view, bool fit) {
    next_view_ = NextView{view, fit};
}
View Viewport::requestedView() const {
    auto v = view();
    if (next_view_ && !next_view_->fit) {
        v.center_x = next_view_->view.center_x;
        v.center_y = next_view_->view.center_y;
        v.zoom = next_view_->view.zoom;
    }
    return v;
}
void Viewport::setFrame(const QImage &image, const View &resolved, int w, int h, int flip,
                        const QImage &linear_image) {
    guide_view_.reset();
    fit_ = requestedFit();
    next_view_.reset();
    cancelHoverProbe();
    gpu_frame_.reset();
    if (hdr_) {
#ifdef Q_OS_MACOS
        hdr_->setExposureGain(1);
#endif
        hdr_->setGpuFrame({});
    }
    image_ = image;
    linear_image_ = linear_image;
    rendered_view_ = resolved;
    center_x_ = resolved.center_x;
    center_y_ = resolved.center_y;
    zoom_ = resolved.zoom;
    source_width_ = w;
    source_height_ = h;
    flip_ = flip;
    update();
}
#ifdef Q_OS_MACOS
void Viewport::setExposureGain(float gain) {
    if (hdr_ && hdr_->setExposureGain(gain))
        update();
}
#endif
void Viewport::setGpuFrame(std::shared_ptr<const GpuFrame> frame) {
#ifdef Q_OS_MACOS
    if (hdr_) hdr_->setExposureGain(1);
#endif
    if (!frame)
        return;
    if (gpu_frame_ != frame) {
        guide_view_.reset();
        cancelHoverProbe();
    }
    gpu_frame_ = std::move(frame);
    image_ = {};
    linear_image_ = {};
    source_width_ = gpu_frame_->width;
    source_height_ = gpu_frame_->height;
    flip_ = gpu_frame_->orientation;
    if (next_view_) {
        const auto target = *next_view_;
        restoreView(target.view.center_x, target.view.center_y, target.view.zoom, target.fit);
    }
    // Navigation continues while processing. Never restore a stale requested view here.
    if (fit_)
        fit();
    else {
        clampCenter();
        update();
    }
}
void Viewport::cancelHoverProbe() {
    probe_timer_.stop();
    probe_in_flight_.reset();
}
void Viewport::requestPixelValue(QPointF position) {
    if (!directGpuActive() || panning_)
        return;
    probe_position_ = widgetAt(position);
    if (!probe_timer_.isActive())
        probe_timer_.start(40);
}
void Viewport::readHoverPixel() {
    if (!isVisible() || !directGpuActive() || panning_)
        return;
    // Reproject the latest cursor position if the view changed while the probe was queued.
    const auto p = imageAt(probe_position_);
    const QPoint latest(int(std::floor(p.x())), int(std::floor(p.y())));
    const auto size = imageSize();
    if (!QRect(0, 0, size.width, size.height).contains(latest)) {
        cancelHoverProbe();
        return;
    }
    // Finish one tagged sample even during continuous pointer motion.
    const auto display = probe_in_flight_.value_or(latest);
    const auto sensor = display_to_sensor({display.x() + .5, display.y() + .5}, source_width_, source_height_, flip_);
    try {
        if (const auto rgb = hdr_->trySamplePixel(*gpu_frame_, int(std::floor(sensor.x)), int(std::floor(sensor.y)))) {
            probe_in_flight_.reset();
            if (display != latest)
                probe_timer_.start(32);
            emit gpuPixelSampled(display, *rgb);
        } else {
            probe_in_flight_ = display;
            probe_timer_.start(8);
        }
    } catch (const std::exception &) {
        cancelHoverProbe();
        update(); // Painting handles device fallback.
    }
}
void Viewport::clear() {
    cancelHoverProbe();
    pixel_mode_ = false;
    selected_pixel_.reset();
    next_view_.reset();
    masks_->clear();
    crop_->end();
    photo_pick_tool_ = false;
    panning_ = false;
    white_balance_tool_ = false;
    image_ = {};
    linear_image_ = {};
    gpu_frame_.reset();
    if (hdr_) {
#ifdef Q_OS_MACOS
        hdr_->setExposureGain(1);
#endif
        hdr_->setGpuFrame({});
    }
    source_width_ = source_height_ = 0;
    flip_ = 0;
    center_x_ = center_y_ = 0;
    zoom_ = 1;
    fit_ = true;
    placeholder_.clear();
    update();
}
void Viewport::setPlaceholder(const QString &text) {
    placeholder_ = text;
    if (image_.isNull())
        update();
}
void Viewport::fit() {
    next_view_.reset();
    fit_ = true;
    if (source_width_) {
        auto size = imageSize();
        const auto v = view();
        center_x_ = size.width / 2.0;
        center_y_ = size.height / 2.0;
        zoom_ = std::clamp(0.95 * std::min(double(v.width) / size.width, double(v.height) / size.height),
                           0.005, 16.0);
    }
    emit viewChanged();
    update();
}
void Viewport::setZoom(double zoom) {
    next_view_.reset();
    fit_ = false;
    zoom_ = std::clamp(zoom, 0.005, max_pixel_zoom);
    const auto v = view();
    // Align image edges to physical pixels at exact inspection scales.
    if (zoom_ == 1 || zoom_ == 2) {
        center_x_ = std::round(center_x_ - v.width / (2 * zoom_)) + v.width / (2 * zoom_);
        center_y_ = std::round(center_y_ - v.height / (2 * zoom_)) + v.height / (2 * zoom_);
    }
    clampCenter();
    emit viewChanged();
    update();
}
void Viewport::centerOn(double x, double y) {
    next_view_.reset();
    center_x_ = x;
    center_y_ = y;
    fit_ = false;
    clampCenter();
    emit viewChanged();
    update();
}
void Viewport::restoreView(double x, double y, double zoom, bool isFit) {
    next_view_.reset();
    center_x_ = x;
    center_y_ = y;
    zoom_ = std::clamp(zoom, 0.005, max_pixel_zoom);
    fit_ = isFit;
    update();
}
void Viewport::beginCrop(QRectF normalized) {
    panning_ = false;
    masks_->pauseInteraction();
    white_balance_tool_ = photo_pick_tool_ = false;
    crop_->begin(normalized);
    setFocus();
    update();
}
void Viewport::endCrop() {
    crop_->end();
    panning_ = false;
    setCursor(Qt::OpenHandCursor);
}
void Viewport::setPixelMode(bool enabled) {
    pixel_mode_ = enabled;
    selected_pixel_.reset();
    if (enabled) {
        panning_ = false;
        white_balance_tool_ = photo_pick_tool_ = false;
        masks_->pauseInteraction();
    }
    updateCursor();
    update();
}
void Viewport::setPhotoPickTool(bool enabled) {
    photo_pick_tool_ = enabled;
    panning_ = false;
    if (enabled) {
        white_balance_tool_ = false;
        masks_->pauseInteraction();
    }
    setCursor(enabled || pixel_mode_ ? Qt::CrossCursor : Qt::OpenHandCursor);
}
void Viewport::setWhiteBalanceTool(bool enabled) {
    if (enabled)
        masks_->clear();
    white_balance_tool_ = enabled;
    panning_ = false;
    setCursor(enabled ? Qt::CrossCursor : Qt::OpenHandCursor);
}
QPointF Viewport::imageAt(const QPointF &p) const {
    const auto v = view();
    return {center_x_ + (p.x() * devicePixelRatioF() - v.width / 2.0) / zoom_,
            center_y_ + (p.y() * devicePixelRatioF() - v.height / 2.0) / zoom_};
}
QPointF Viewport::widgetAt(const QPointF &p) const {
    const auto v = view();
    return {((p.x() - center_x_) * zoom_ + v.width / 2.0) / devicePixelRatioF(),
            ((p.y() - center_y_) * zoom_ + v.height / 2.0) / devicePixelRatioF()};
}
void Viewport::clampCenter() {
    if (!source_width_)
        return;
    const auto size = imageSize();
    center_x_ = std::clamp(center_x_, 0.0, double(size.width));
    center_y_ = std::clamp(center_y_, 0.0, double(size.height));
}
QRectF Viewport::frameRect() const {
    if (gpu_frame_) {
        const auto v = view();
        const auto size = imageSize();
        const double dpr = devicePixelRatioF();
        return {(v.width * .5 - center_x_ * zoom_) / dpr, (v.height * .5 - center_y_ * zoom_) / dpr,
                size.width * zoom_ / dpr, size.height * zoom_ / dpr};
    }
    if (image_.isNull())
        return {};
    const auto current = view();
    const double ratio = zoom_ / rendered_view_.zoom, dpr = devicePixelRatioF();
    const double x =
        ((rendered_view_.center_x - center_x_) * zoom_ + current.width / 2.0 - image_.width() * ratio / 2) /
        dpr;
    const double y =
        ((rendered_view_.center_y - center_y_) * zoom_ + current.height / 2.0 - image_.height() * ratio / 2) /
        dpr;
    return {x, y, image_.width() * ratio / dpr, image_.height() * ratio / dpr};
}
QPoint Viewport::prepareOverlay(const View &v, bool cacheGuides) {
    // Keep nearby guides on the GPU so panning usually only changes a texture offset.
    const auto guard = [cacheGuides](int extent) {
        return cacheGuides ? std::clamp((16384 - extent) / 2, 0, std::clamp(extent / 5, 128, 512)) : 0;
    };
    const QPoint margin(guard(v.width), guard(v.height));
    const QSize pixels(v.width + 2 * margin.x(), v.height + 2 * margin.y());
    const auto dpr = devicePixelRatioF();
    if (cacheGuides && guide_view_ && guide_view_->zoom == v.zoom &&
        hdr_overlay_.size() == pixels && hdr_overlay_.devicePixelRatio() == dpr) {
        const QPointF shift((v.center_x - guide_view_->center_x) * v.zoom,
                            (v.center_y - guide_view_->center_y) * v.zoom);
        const auto pixelShift = shift.toPoint();
        // A stationary frame always gets the exact subpixel placement of the vector paths.
        if (std::abs(shift.x()) <= margin.x() && std::abs(shift.y()) <= margin.y() &&
            (panning_ || QLineF(shift, pixelShift).length() < 1e-5))
            return pixelShift + margin;
    }
    guide_view_.reset();
    if (hdr_overlay_.size() != pixels)
        hdr_overlay_ = QImage(pixels, QImage::Format_RGBA8888);
    if (hdr_overlay_.isNull())
        throw std::bad_alloc();
    hdr_overlay_.setDevicePixelRatio(dpr);
    hdr_overlay_.fill(Qt::transparent);
    QPainter painter(&hdr_overlay_);
    painter.translate(margin.x() / dpr, margin.y() / dpr);
    paintOverlay(painter);
    if (cacheGuides)
        guide_view_ = v;
    return margin;
}
void Viewport::renderHdr(bool snapshot, bool wait) {
    if (!snapshot && !wait && frame_retry_.isActive())
        return; // The retry will paint the latest view, including any intervening pointer moves.
    if (gpu_frame_ && !hdr_->setGpuFrame(gpu_frame_, snapshot || wait ? 1000 : 0)) {
        if (snapshot || wait)
            throw std::runtime_error("GPU frame publication timed out");
        if (!frame_retry_.isActive())
            frame_retry_.start(8);
        return;
    }
    const auto v = view();
    const bool drawOverlay = (image_.isNull() && !gpu_frame_) ||
                             (overlays_visible_ && (photo_grid_ || pixel_mode_ || crop_->active() ||
                                                    masks_->hasOverlay() || !segmentation_overlay_.isNull() ||
                                                    !segmentation_points_.empty()));
    QPoint overlayOffset;
    const bool cacheGuides = gpu_frame_ && !crop_->active() && !pixel_mode_ && masks_->staticGuides() &&
                             segmentation_overlay_.isNull() && segmentation_points_.empty();
    if (drawOverlay)
        overlayOffset = prepareOverlay(v, cacheGuides);
    const auto bounds = frameRect();
    const auto dpr = devicePixelRatioF();
    const bool hdrOutput = !snapshot && hdrActive();
    float ratio = 0;
    if (output_peak_nits_ > 0) {
#ifdef Q_OS_MACOS
        // Request highlights through the available range while the compositor ramps up.
        const float displayLimit = display_.available_peak_nits;
#else
        const float displayLimit = display_.peak_nits;
#endif
        const float peak = displayLimit > 0 ? std::min(output_peak_nits_, displayLimit) : output_peak_nits_;
        if (hdrOutput && photoWhiteNits() > 0)
            ratio = peak / photoWhiteNits();
        else if (!hdrOutput)
            ratio = 1.f;
#ifdef Q_OS_MACOS
        else
            ratio = display_.available_headroom;
#endif
    }
    const auto pan = !snapshot && !wait && (!drawOverlay || cacheGuides)
                         ? (panning_ ? PanReuse::Drag : PanReuse::Exact) : PanReuse::Off;
    const bool presented =
        hdr_->render(linear_image_, drawOverlay ? hdr_overlay_ : QImage(),
                     {bounds.x() * dpr, bounds.y() * dpr, bounds.width() * dpr, bounds.height() * dpr},
                     snapshot ? 80.f : photoWhiteNits(), zoom_ < 1, hdrOutput,
                     snapshot ? 80.f : (display_.hdr ? display_.white_nits : 80.f),
                     gpu_frame_ ? float(std::max(0.0, std::log2(1 / zoom_))) : 0.f, !snapshot,
                     {v.width, v.height}, canvas_color_, !snapshot && !wait, ratio, overlayOffset, pan);
    if (!presented)
        frame_retry_.start(2);
    else if (!snapshot)
        last_present_.start();
}
QImage Viewport::hdrReadback() {
    if (!hdr_)
        return {};
    renderHdr(false, true);
    return hdr_->readback();
}
std::optional<Rgb> Viewport::sampleForAgent(QPoint photo, const std::shared_ptr<const Image> &processed, int orientation) {
    const int width = gpu_frame_ ? gpu_frame_->width : processed ? processed->width : 0;
    const int height = gpu_frame_ ? gpu_frame_->height : processed ? processed->height : 0;
    if (!width || !height)
        throw std::invalid_argument("Full-resolution sample unavailable.");
    const auto pos = display_to_sensor({photo.x()+.5,photo.y()+.5},width,height,gpu_frame_ ? flip_ : orientation);
    const int x = int(std::floor(pos.x)), y = int(std::floor(pos.y));
    if (x<0 || x>=width || y<0 || y>=height)
        throw std::invalid_argument("Pixel outside the current image.");
#ifdef Q_OS_WIN
    // A hidden or minimized editor can finish developing without presenting a frame.
    // Bind the current shared texture before requesting its asynchronous pixel probe.
    if (gpu_frame_ && hdr_ && !hdr_->setGpuFrame(gpu_frame_, 0))
        return {};
#endif
    if (gpu_frame_ && hdr_)
        return hdr_->trySamplePixel(*gpu_frame_,x,y);
    if (gpu_frame_ && !gpu_frame_->levels.empty())
        return gpu_frame_->sample(0,y*width+x);
    if (processed && processed->width==width && processed->height==height)
        return processed->pixels[size_t(y)*width+x];
    throw std::invalid_argument("No developed image.");
}
QImage Viewport::sdrSnapshot() {
    if (directGpuActive()) {
        renderHdr(true);
        auto linear = hdr_->readback();
        linear.setColorSpace(QColorSpace(QColorSpace::SRgbLinear));
        auto output = linear.convertedToColorSpace(QColorSpace(QColorSpace::SRgb), QImage::Format_ARGB32);
        output.setDevicePixelRatio(devicePixelRatioF());
        return output;
    }
    const auto v = view();
    QImage output(v.width, v.height, QImage::Format_ARGB32);
    output.setDevicePixelRatio(devicePixelRatioF());
    output.fill(canvas_color_);
    QPainter painter(&output);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, zoom_ < 1);
    if (!image_.isNull())
        painter.drawImage(frameRect(), image_);
    paintOverlay(painter);
    painter.end();
    return output;
}
void Viewport::paintEvent(QPaintEvent *) {
    if (hdr_ && hdr_window_ != std::uintptr_t(winId()))
        ensureRenderer();
    if (hdr_) {
        try {
            renderHdr();
        } catch (const std::exception &error) {
            hdr_error_ = QString::fromUtf8(error.what());
            hdr_retry_.start();
            hdr_.reset();
            useNativePainting(false);
            emit displayChanged();
            QTimer::singleShot(0, this, [this] { update(); });
        }
        return;
    }
    QPainter painter(this);
    painter.fillRect(rect(), canvas_color_);
    if (!image_.isNull()) {
        painter.setRenderHint(QPainter::SmoothPixmapTransform, zoom_ < 1);
        painter.drawImage(frameRect(), image_);
    }
    paintOverlay(painter);
}
void Viewport::setGridDivisions(bool crop, int divisions) {
    (crop ? crop_grid_ : photo_grid_) = divisions;
    invalidateGuides();
}
void Viewport::paintGrid(QPainter &painter, const QRectF &bounds, int divisions) const {
    if (divisions < 2 || bounds.isEmpty())
        return;
    QList<QLineF> lines;
    for (int i = 1; i < divisions; ++i) {
        const double x = bounds.left() + bounds.width() * i / divisions;
        const double y = bounds.top() + bounds.height() * i / divisions;
        lines.append(QLineF(x, bounds.top(), x, bounds.bottom()));
        lines.append(QLineF(bounds.left(), y, bounds.right(), y));
    }
    painter.save();
    painter.setClipRect(bounds, Qt::IntersectClip);
    painter.setPen(QPen(QColor(0, 0, 0, 95), 2));
    painter.drawLines(lines);
    painter.setPen(QPen(QColor(255, 255, 255, 160), 1));
    painter.drawLines(lines);
    painter.restore();
}
void Viewport::paintOverlay(QPainter &painter) {
    if (image_.isNull() && !gpu_frame_) {
        painter.setPen(QColor("#aab1bd"));
        painter.drawText(
            rect(), Qt::AlignCenter,
            placeholder_.isEmpty()
                ? "Open a RAW photograph\n\nDrag to pan  ·  Wheel to zoom  ·  100% for pixel inspection"
                : placeholder_);
        return;
    }
    if (!overlays_visible_)
        return;
    if (crop_->active()) {
        crop_->paint(painter);
        return;
    }
    if (photo_grid_) {
        const auto size = imageSize();
        paintGrid(painter, QRectF(widgetAt({0, 0}), widgetAt({double(size.width), double(size.height)})), photo_grid_);
    }
    if (!segmentation_overlay_.isNull()) {
        painter.save();
        painter.setClipRect(frameRect(), Qt::IntersectClip);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(frameRect(), segmentation_overlay_);
        painter.restore();
    }
    for (const auto &[point, include] : segmentation_points_) {
        const auto p = widgetAt(point);
        painter.setPen(QPen(Qt::white, 1.5));
        painter.setBrush(include ? QColor("#30ba79") : QColor("#e75a68"));
        painter.drawEllipse(p, 6, 6);
        painter.drawLine(p - QPointF(3, 0), p + QPointF(3, 0));
        if (include)
            painter.drawLine(p - QPointF(0, 3), p + QPointF(0, 3));
    }
    masks_->paint(painter);
    if (pixel_mode_) {
        const auto size = imageSize();
        const QRectF photo(widgetAt({0, 0}), widgetAt({double(size.width), double(size.height)}));
        const auto visible = photo.intersected(rect());
        painter.save();
        painter.setClipRect(visible);
        if (zoom_ / devicePixelRatioF() >= 8 && !visible.isEmpty()) {
            const auto a = imageAt(visible.topLeft()), b = imageAt(visible.bottomRight());
            painter.setPen(QPen(QColor(155, 158, 162, 120), 0));
            for (int x = int(std::ceil(a.x())); x <= int(std::floor(b.x())); ++x) {
                const double sx = widgetAt({double(x), 0}).x();
                painter.drawLine(QPointF(sx, visible.top()), QPointF(sx, visible.bottom()));
            }
            for (int y = int(std::ceil(a.y())); y <= int(std::floor(b.y())); ++y) {
                const double sy = widgetAt({0, double(y)}).y();
                painter.drawLine(QPointF(visible.left(), sy), QPointF(visible.right(), sy));
            }
        }
        if (selected_pixel_) {
            const QPointF pt = *selected_pixel_;
            painter.setPen(QPen(QColor("#ffce72"), 2));
            painter.setBrush(Qt::NoBrush);
            painter.drawRect(QRectF(widgetAt(pt), widgetAt(pt + QPointF(1, 1))));
        }
        painter.restore();
    }
}
void Viewport::resizeEvent(QResizeEvent *) {
    if (fit_ && !next_view_)
        fit();
    else
        emit viewChanged();
}
void Viewport::wheelEvent(QWheelEvent *event) {
    if (!source_width_)
        return;
    // Some devices deliver the wheel gesture's momentum or end after the mouse press.
    if (panning_ || event->angleDelta().y() == 0) {
        event->accept();
        return;
    }
#ifdef Q_OS_WIN
    panning_ = false;
#endif
    zoomByAt(std::pow(1.25, event->angleDelta().y() / 120.0), event->position());
    event->accept();
}
void Viewport::zoomByAt(double factor, QPointF anchor) {
    const auto before = imageAt(anchor);
    next_view_.reset();
    zoom_ = std::clamp(zoom_ * factor, 0.005, max_pixel_zoom);
    fit_ = false;
    const auto after = imageAt(anchor);
    center_x_ += before.x() - after.x();
    center_y_ += before.y() - after.y();
    clampCenter();
    emit viewChanged();
    update();
}
void Viewport::mousePressEvent(QMouseEvent *event) {
    if (!source_width_ || (event->button() != Qt::LeftButton && event->button() != Qt::MiddleButton))
        return;
    cancelHoverProbe();
    setFocus();
    if (pixel_mode_ && event->button() == Qt::LeftButton) {
        const auto pos = imageAt(event->position());
        const QPoint target(int(std::floor(pos.x())), int(std::floor(pos.y())));
        const auto size = imageSize();
        if (QRect(0, 0, size.width, size.height).contains(target)) {
            if (event->modifiers().testFlag(Qt::ControlModifier)) {
                restoreView(target.x() + .5, target.y() + .5, 32., false);
                emit viewChanged();
            } else {
                selected_pixel_ = target;
                update();
                emit pixelSelected(target);
            }
        }
        return;
    }
    if (photo_pick_tool_ && event->button() == Qt::LeftButton) {
        const auto p = imageAt(event->position());
        const auto size = imageSize();
        if (QRectF(0, 0, size.width, size.height).contains(p)) {
            emit photoPointPicked(p);
        }
        return;
    }
    if (white_balance_tool_ && event->button() == Qt::LeftButton) {
        const auto point = imageAt(event->position());
        setWhiteBalanceTool(false);
        emit whiteBalancePicked(point);
        return;
    }
    if (crop_->press(event))
        return;
    if (!crop_->active() && masks_->press(event))
        return;
    panning_ = true;
    last_mouse_ = event->position();
    setCursor(Qt::ClosedHandCursor);
}
void Viewport::panTo(QPointF position) {
    const auto delta = position - last_mouse_;
    if (delta.isNull())
        return;
    next_view_.reset();
    fit_ = false;
    center_x_ -= delta.x() * devicePixelRatioF() / zoom_;
    center_y_ -= delta.y() * devicePixelRatioF() / zoom_;
    last_mouse_ = position;
    clampCenter();
    // Pointer messages can arrive in a batch before Qt services a queued paint.
    // Submit a due frame during input and coalesce the remaining moves normally.
    const auto *display = screen();
    const auto hz = display ? display->refreshRate() : 60.;
    const auto interval = qRound64(1.e9 / (hz > 0 ? hz : 60.));
    if (directGpuActive() && !frame_retry_.isActive() &&
        (!last_present_.isValid() || last_present_.nsecsElapsed() >= interval))
        repaint();
    else
        update();
    emit viewChanged();
}
void Viewport::mouseMoveEvent(QMouseEvent *event) {
    if (!panning_ && crop_->move(event)) {
        emit hovered(imageAt(event->position()));
        return;
    }
    if (!crop_->active() && !panning_ && !white_balance_tool_ && !photo_pick_tool_ && !pixel_mode_ &&
        masks_->move(event)) {
        emit hovered(imageAt(event->position()));
        return;
    }
    if (panning_)
        panTo(event->position());
    else
        updateCursor();
    emit hovered(imageAt(event->position()));
}
void Viewport::mouseReleaseEvent(QMouseEvent *event) {
    if (crop_->release(event))
        return;
    if (!crop_->active() && !panning_ && masks_->release(event))
        return;
    if (!panning_)
        return;
    panTo(event->position()); // The final move can be coalesced into the button release.
    panning_ = false;
    update(); // Settle fractional-DPI drags at their exact subpixel coordinate.
    updateCursor();
    emit hovered(imageAt(event->position()));
}
void Viewport::updateCursor() {
    setCursor(panning_ ? Qt::ClosedHandCursor :
              white_balance_tool_ || photo_pick_tool_ || pixel_mode_ ? Qt::CrossCursor : Qt::OpenHandCursor);
}
void Viewport::keyPressEvent(QKeyEvent *event) {
    if (pixel_mode_ && event->key() == Qt::Key_Escape) {
        emit pixelModeCancelled();
        event->accept();
        return;
    }
    if (crop_->key(event))
        return;
    if (photo_pick_tool_ && event->key() == Qt::Key_Escape) {
        setPhotoPickTool(false);
        emit photoPickCancelled();
        event->accept();
        return;
    }
    if (masks_->key(event))
        return;
    if (event->key() == Qt::Key_Escape && white_balance_tool_) {
        setWhiteBalanceTool(false);
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Escape && panning_) {
        panning_ = false;
        updateCursor();
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}
bool Viewport::event(QEvent *event) {
    if (event->type() == QEvent::NativeGesture) {
        auto *gesture = static_cast<QNativeGestureEvent *>(event);
        if (gesture->gestureType() == Qt::ZoomNativeGesture) {
            const double factor = 1.0 + gesture->value();
            if (source_width_ && !panning_ && std::isfinite(factor) && factor > 0 && factor != 1)
                zoomByAt(factor, mapFromGlobal(gesture->globalPosition()));
            event->accept();
            return true;
        }
    }
    if (event->type() == QEvent::ToolTip && !panning_ && !crop_->active() && !pixel_mode_ &&
        !white_balance_tool_ && !photo_pick_tool_ && masks_->staticGuides()) {
        const auto *help = static_cast<QHelpEvent *>(event);
        if (auto strength = masks_->strengthAt(help->pos(),true); strength && *strength > 0) {
            QToolTip::showText(help->globalPos(),tr("Mask strength  %1%").arg(*strength*100,0,'f',1),this);
            return true;
        }
    }
    if (event->type() == QEvent::Leave || event->type() == QEvent::Hide)
        cancelHoverProbe();
    if (event->type() == QEvent::ShortcutOverride && crop_->key(static_cast<QKeyEvent *>(event), true))
        return true;
    if (event->type() == QEvent::ShortcutOverride && masks_->key(static_cast<QKeyEvent *>(event), true))
        return true;
    return QWidget::event(event);
}
void Viewport::setMasks(std::vector<CanvasMask> shapes, int group, int selected, bool enabled, bool fill, MaskPreview preview) {
    masks_->set(std::move(shapes), group, selected, enabled, fill, preview);
}
void Viewport::setOverlaysVisible(bool visible) {
    if (overlays_visible_ == visible)
        return;
    overlays_visible_ = visible;
    if (!visible) {
        panning_ = false;
        masks_->pauseInteraction();
        crop_->pause();
    }
    updateCursor();
    update();
    emit overlaysVisibilityChanged(visible);
}
void Viewport::setMaskTool(const QString &kind, float radius, float softness) {
    panning_ = false;
    white_balance_tool_ = false;
    masks_->tool(kind, radius, softness);
    setFocus();
    update();
}
}

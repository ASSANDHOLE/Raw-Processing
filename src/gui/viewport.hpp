// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "crop_overlay.hpp"
#include "hdr_renderer.hpp"
#include "mask_overlay.hpp"
#include "rawdev/editor.hpp"
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QImage>
#include <QThreadPool>
#include <QTimer>
#include <QWidget>

namespace rawdev::gui {
class Viewport : public QWidget {
    Q_OBJECT
  public:
    explicit Viewport(QWidget *parent = nullptr);
    ~Viewport() override;
    View view() const;
    View requestedView() const;
    bool requestedFit() const { return next_view_ ? next_view_->fit : fit_; }
    void frameNext(View view, bool fit);
    bool isFit() const {
        return fit_;
    }
    void setFrame(const QImage &image, const View &view, int width, int height, int flip,
                  const QImage &linear_image = {});
    void setGpuFrame(std::shared_ptr<const GpuFrame> frame);
#ifdef Q_OS_MACOS
    void setExposureGain(float gain);
#endif
    bool directGpuActive() const {
        return gpu_frame_ && hdr_;
    }
    void requestPixelValue(QPointF position);
    enum class WhiteMode { Export, System, Custom };
    void setWhiteMode(WhiteMode mode);
    WhiteMode whiteMode() const {
        return white_mode_;
    }
    void setExportWhite(float nits);
    void setOutputPeak(float nits) { if (output_peak_nits_ != nits) {output_peak_nits_=nits; update();} }
    void setCustomWhite(float nits);
    float customWhite() const {
        return custom_white_;
    }
    float exportWhite() const {
        return export_white_;
    }
    float photoWhiteNits() const;
    float hdrReferenceWhiteNits() const;
    void setCanvasColor(QColor color);
    QColor canvasColor() const { return canvas_color_; }
    void setHdrEnabled(bool enabled);
    bool hdrEnabled() const {
        return hdr_enabled_;
    }
    bool hdrActive() const {
        return hdr_ && hdr_enabled_ && display_.hdr;
    }
    bool gpuActive() const {
        return bool(hdr_);
    }
    bool displayChecked() const {
        return display_checked_;
    }
    unsigned rendererCreations() const {
        return renderer_creations_;
    }
    const DisplayInfo &displayInfo() const {
        return display_;
    }
    QString displayStatus() const;
    QString displayDetails() const;
    void refreshDisplay();
    std::optional<std::uint32_t> displayedRefresh() const { return hdr_ ? hdr_->displayedRefresh() : std::nullopt; }
    QImage hdrReadback();
    QImage sdrSnapshot();
    std::optional<Rgb> sampleForAgent(QPoint photo, const std::shared_ptr<const Image> &processed, int orientation);
    std::uint64_t hdrFrames() const {
        return hdr_ ? hdr_->frames() : 0;
    }
    void clear();
    void setPlaceholder(const QString &text);
    void fit();
    void setZoom(double zoom);
    void centerOn(double x, double y);
    void restoreView(double x, double y, double zoom, bool fit);
    void setWhiteBalanceTool(bool enabled);
    void setPhotoPickTool(bool enabled);
    void setPixelMode(bool enabled);
    void beginCrop(QRectF normalized);
    void endCrop();
    bool cropping() const {
        return crop_->active();
    }
    void setGridDivisions(bool crop, int divisions);
    int gridDivisions(bool crop) const { return crop ? crop_grid_ : photo_grid_; }
    void paintGrid(QPainter &painter, const QRectF &bounds, int divisions) const;
    QRectF cropRectangle() const {
        return crop_->rectangle();
    }
    void setCropRectangle(QRectF value) {
        crop_->setRectangle(value);
    }
    void setCropAspect(double value) {
        crop_->setAspect(value);
    }
    bool handleCropKey(QKeyEvent *event, bool shortcut) {
        return crop_->key(event, shortcut);
    }
    void setMasks(std::vector<CanvasMask> masks, int group, int selected, bool enabled, bool fill, MaskPreview preview = {});
    void previewGradient(int group, int id, const std::vector<MaskPoint> &points) {
        masks_->previewGradient(group, id, points);
    }
    void setMaskTool(const QString &kind, float radius = 48, float softness = 50);
    void setRepairColor(QColor color) { repair_color_ = color; }
    void setOverlaysVisible(bool visible);
    bool overlaysVisible() const {
        return overlays_visible_;
    }
    void setSegmentationOverlay(QImage image, std::vector<std::pair<QPointF, bool>> points = {}) {
        segmentation_overlay_ = std::move(image);
        segmentation_points_ = std::move(points);
        update();
    }
    void setMaskGeometry(std::shared_ptr<MaskGeometry> value) {
        masks_->geometry(std::move(value));
        invalidateGuides();
    }
    int draftMaskPoints() const {
        return masks_->draftPoints();
    }
    std::optional<float> maskStrengthAt(const QPointF &point, bool hover = false) const { return masks_->strengthAt(point, hover); }
    QPointF imageAt(const QPointF &widgetPoint) const;
    QPointF widgetAt(const QPointF &imagePoint) const;
    Size imageSize() const {
        return oriented_size(source_width_, source_height_, flip_);
    }
  signals:
    void viewChanged();
    void hovered(const QPointF &point);
    void gpuPixelSampled(QPoint position, const Rgb &value);
    void displayChanged();
    void whiteBalancePicked(const QPointF &point);
    void photoPointPicked(const QPointF &point);
    void photoPickCancelled();
    void pixelSelected(QPoint target);
    void pixelModeCancelled();
    void cropChanged(const QRectF &normalized);
    void cropAccepted();
    void cropCancelled();
    void maskCreated(const MaskShape &shape);
    void maskSelected(int group, int id);
    void maskGeometryChanged(int group, int id, const MaskShape &shape);
    void maskToolFinished();
    void overlaysVisibilityChanged(bool visible);

  private:
    friend class MaskOverlay;
    std::unique_ptr<MaskOverlay> masks_;
    std::unique_ptr<CropOverlay> crop_;
    bool event(QEvent *event) override;
    QImage image_, linear_image_, hdr_overlay_;
    std::optional<View> guide_view_;
    void invalidateGuides() { guide_view_.reset(); update(); }
    QPoint prepareOverlay(const View &view, bool cacheGuides);
    QImage segmentation_overlay_;
    QColor repair_color_;
    std::vector<std::pair<QPointF, bool>> segmentation_points_;
    std::shared_ptr<const GpuFrame> gpu_frame_;
    QTimer probe_timer_, frame_retry_;
    QPointF probe_position_;
    std::optional<QPoint> probe_in_flight_;
    void cancelHoverProbe();
    WhiteMode white_mode_{WhiteMode::System};
    float export_white_{203}, custom_white_{203}, output_peak_nits_{};
    std::unique_ptr<HdrRenderer> hdr_;
    DisplayInfo display_;
    struct DisplayQuery {
        DisplayInfo info;
        QString error;
        std::uintptr_t window{};
    };
    QThreadPool display_pool_;
    QFutureWatcher<DisplayQuery> display_watcher_;
    bool display_checked_{};
    unsigned renderer_creations_{};
    QString hdr_error_;
    QElapsedTimer hdr_retry_, last_present_;
    std::uintptr_t hdr_window_{};
    bool hdr_enabled_{true};
    QColor canvas_color_{Qt::black};
    QString placeholder_;
    View rendered_view_;
    struct NextView { View view; bool fit; };
    std::optional<NextView> next_view_;
    double center_x_{}, center_y_{}, zoom_{1};
    int source_width_{}, source_height_{}, flip_{};
    bool fit_{true}, panning_{}, white_balance_tool_{};
    bool overlays_visible_{true};
    int photo_grid_{}, crop_grid_{3};
    bool photo_pick_tool_{};
    bool pixel_mode_{};
    std::optional<QPoint> selected_pixel_;
    QPointF last_mouse_;
    void updateCursor();
    void zoomByAt(double factor, QPointF anchor);
    void panTo(QPointF position);
    void readHoverPixel();
    void clampCenter();
    QRectF frameRect() const;
    void paintOverlay(QPainter &painter);
    void renderHdr(bool snapshot = false, bool wait = false);
    void useNativePainting(bool enabled);
    void ensureRenderer();
    QPaintEngine *paintEngine() const override;
    void paintEvent(QPaintEvent *) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void showEvent(QShowEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    void wheelEvent(QWheelEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
};
}
Q_DECLARE_METATYPE(rawdev::MaskShape)

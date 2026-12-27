// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/masks.hpp"
#include <QPainterPath>
#include <QLineF>
#include <QPointF>
#include <map>
class QPainter;
class QMouseEvent;
class QKeyEvent;
namespace rawdev::gui {
class Viewport;
struct CanvasMask {
    int group{};
    MaskShape shape;
    bool visible{true};
};
struct MaskPreview {
    float strength{1};
    bool invert{}, whole{}, monochrome{};
};
class MaskOverlay {
  public:
    explicit MaskOverlay(Viewport &view) : view_(view) {}
    void set(std::vector<CanvasMask> shapes, int group, int selected, bool enabled, bool fill, MaskPreview preview = {});
    void tool(const QString &kind, float radius = 48, float softness = 50);
    void geometry(std::shared_ptr<MaskGeometry> value) {
        if (geometry_ != value)
            outlines_.clear();
        geometry_ = std::move(value);
    }
    bool press(QMouseEvent *event);
    bool move(QMouseEvent *event);
    bool release(QMouseEvent *event);
    bool key(QKeyEvent *event, bool shortcut = false);
    void paint(QPainter &painter);
    bool hasOverlay() const;
    void previewGradient(int group, int id, const std::vector<MaskPoint> &stops);
    std::optional<float> strengthAt(QPointF widgetPoint, bool hover = false) const;
    bool staticGuides() const { return !down_ && tool_.isEmpty() && draft_.points.empty(); }
    void clear();
    void pauseInteraction();
    bool drafting() const {
        return !draft_.points.empty();
    }
    int draftPoints() const {
        return int(draft_.points.size());
    }

  private:
    Viewport &view_;
    std::vector<CanvasMask> shapes_;
    mutable std::map<std::shared_ptr<const std::vector<unsigned char>>, QPainterPath> raster_paths_;
    struct Outline {
        QPainterPath path;
        std::optional<QPainterPath> pickBand;
        QPointF origin;
        double scale{};
        QSize sensorSize;
        int flip{};
    };
    mutable std::map<std::pair<int, int>, Outline> outlines_;
    Outline &outline(const CanvasMask &mask) const;
    int group_{}, selected_{};
    bool enabled_{}, fill_{}, down_{};
    MaskPreview preview_;
    struct SampleShape {
        const MaskShape *shape;
        bool current;
        const MaskShape *clip{};
        bool clipCurrent{};
    };
    std::vector<SampleShape> previewShapes(const MaskShape *draft) const;
    float sample(std::span<const SampleShape> shapes, QPointF imagePoint, bool single) const;
    void paintStrength(QPainter &, const MaskShape *draft = nullptr) const;
    void gradientGuides(QPainter &, const MaskShape &, float strength) const;
    QString tool_;
    float radius_{48}, softness_{50};
    std::shared_ptr<MaskGeometry> geometry_;
    MaskShape draft_, original_, live_;
    std::vector<MaskPoint> undone_;
    QPointF cursor_, start_;
    int drag_group_{}, drag_id_{}, vertex_{-1}, hover_group_{}, hover_id_{};
    struct Hit {
        int group{}, id{}, vertex{-1};
        bool edge{};
        int rotationSide{-1};
    };
    struct RotationHandle {
        QLineF arm;
        int side;
    };
    int rotation_side_{-1};
    std::optional<RotationHandle> rotationHandle(const MaskShape &, int side = -1) const;
    MaskPoint sensor(const MaskShape &shape, QPointF point) const;
    QPointF widget(const MaskShape &shape, MaskPoint point) const;
    QPainterPath path(const MaskShape &shape) const;
    Hit hit(QPointF point) const;
    void finish();
};
}

// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "gpu_frame.hpp"
#include "rawdev/masks.hpp"
#include <QImage>
#include <QPointF>
#include <QString>
namespace rawdev::gui {
struct SamPoint {
    QPointF position;
    bool include{true};
    bool operator==(const SamPoint &) const = default;
};
struct SamPrediction {
    std::vector<RasterMask> masks;
    std::vector<float> scores;
    std::vector<MaskSource> sources;
};
QImage segmentation_preview(std::shared_ptr<const GpuFrame> gpu, const Image *cpu, int orientation,
                            QSize target = {1024, 1024});
class SamInference;
class SamEngine {
  public:
    explicit SamEngine(const QString &weights);
    ~SamEngine();
    void encode(const QImage &image);
    SamPrediction predict(const std::vector<SamPoint> &points, QSizeF photo_size);
    QString device() const;

  private:
    std::unique_ptr<SamInference> backend_;
    bool encoded_{};
};
}

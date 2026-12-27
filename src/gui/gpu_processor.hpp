// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "gpu_frame.hpp"
#include "rawdev/editor.hpp"
#include <QImage>
#include <QString>

namespace rawdev::gui {
struct GpuRequestError : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct GpuCounters {
    unsigned uploads{}, color_passes{}, geometry_passes{}, previews{};
    unsigned noise_passes{}, sharp_passes{};
    unsigned mask_passes{}, local_passes{};
};
struct CurvePreview {
    struct Sample {
        float input{}, coverage{};
        Rgb rgb{}; // Per-channel coordinates when Link RGB is enabled.
    };
    QImage photo;
    std::vector<Sample> samples;
};
struct GpuPreview {
    QImage linear;
    std::shared_ptr<const Scopes> scopes;
    View view;
    Size storage_size;
    int orientation{};
    GpuCounters counters;
    std::shared_ptr<const GpuFrame> frame;
    std::shared_ptr<const Scopes> local_scopes;
    std::vector<StageTiming> timings;
    std::shared_ptr<const Image> host_image;
    std::shared_ptr<const Image> layer_input;
};
// Worker-owned hardware GPU pipeline. Pixel-shift and large frames stream signed FLOAT
// tiles to host memory. Smaller images can share a resident native texture.
class GpuProcessor {
  public:
    GpuProcessor();
    ~GpuProcessor();
    std::shared_ptr<const Image> correctOptics(std::shared_ptr<const Image>, const OpticalMap &,
                                               const RawFrame &, float strength, const CancelCheck & = {});
    GpuPreview process(std::shared_ptr<const Image> input, const Edits &edits, const RawFrame &frame,
                       View view, bool fit, const CancelCheck &cancel = {}, bool direct = false,
                       bool full_resolution = false, int mask_scope_id = 0, bool validated = false,
                       bool accept_host_image = false, int edit_layer = 0);
    float sampleCurve(const Edits &, const RawFrame &, int group, int channel, int x, int y,
                      const CancelCheck & = {});
    Rgb sampleGlobal(const Edits &, const RawFrame &, int x, int y, const CancelCheck & = {});
#ifdef Q_OS_WIN
    std::shared_ptr<CurvePreview> curvePreview(const Edits &, const RawFrame &, const GpuPreview &output,
                                               int group, int channel, const CancelCheck &cancel);
#elif defined(Q_OS_MACOS)
    std::shared_ptr<CurvePreview> curvePreview(const Edits &, const RawFrame &, const GpuFrame &output,
                                               int group, int channel, const CancelCheck &cancel);
#endif
    QString adapter() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    // Reuse a single worker for all passes outside the editing layer.
    std::unique_ptr<GpuProcessor> other_;
#ifdef Q_OS_WIN
    bool output_in_other_{};
#endif
    std::weak_ptr<const Image> prefix_source_;
    std::shared_ptr<const Image> prefix_result_;
    std::optional<Edits> prefix_key_;
    GpuPreview processStage(std::shared_ptr<const Image>, const Edits &, const RawFrame &, View, bool,
                            const CancelCheck &, bool, bool, int, bool, bool);
};
}

// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "gpu_frame.hpp"
#include <QImage>
#include <QColor>
#include <QRectF>
#include <QString>
#include <QList>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>

class QWidget;
namespace rawdev::gui {
#ifdef Q_OS_MACOS
struct ReferencePreset {
    int slot{};
    QString name, description;
    double fixed_white_nits{}, hdr_peak_nits{}, ambient_lux{};
    bool adjustable_white{};
    QByteArray uid;
    bool custom{};
    bool operator==(const ReferencePreset &) const = default;
};
#endif
struct DisplayInfo {
    bool hdr{}, white_known{};
    float white_nits{80}, peak_nits{};
    unsigned bits_per_color{};
    QString name, adapter;
#ifdef Q_OS_MACOS
    std::uint32_t display_id{};
    QString display_uuid;
    QList<ReferencePreset> reference_presets;
    int active_preset_slot{-1};
    float current_headroom{1}, reference_headroom{}, available_headroom{1}, available_peak_nits{};
    bool preset_help{}, preset_switching{};
    const ReferencePreset *presetAtSlot(int slot) const {
        for (const auto &preset : reference_presets)
            if (preset.slot == slot)
                return &preset;
        return nullptr;
    }
    const ReferencePreset *activePreset() const { return presetAtSlot(active_preset_slot); }
#endif
    bool operator==(const DisplayInfo &) const = default;
};

// Platform hooks for an on-screen native surface and its current display.
bool native_presentation_available();
void configure_presenter_widget(QWidget &widget, bool painting);
DisplayInfo query_display(std::uintptr_t window);
#ifdef Q_OS_MACOS
DisplayInfo mac_display_luminance(DisplayInfo info);
#endif

enum class PanReuse { Off, Exact, Drag };

class HdrRenderer {
  public:
    explicit HdrRenderer(std::uintptr_t window);
    ~HdrRenderer();
    HdrRenderer(const HdrRenderer &) = delete;
    HdrRenderer &operator=(const HdrRenderer &) = delete;
    // Photo is linear Rec.2020 RGBA32F, overlay is straight-alpha RGBA8888 sRGB.
    // image_rect is in physical output pixels. Only presentation is transformed.
    // A nonblocking present returns false when the display queue is full.
    bool render(const QImage &photo, const QImage &overlay, const QRectF &image_rect, float white_nits,
                bool smooth, bool hdr = true, float ui_white_nits = 0, float mip_level = 0,
                bool present = true, QSize output_size = {}, QColor canvas_color = Qt::black, bool nonblocking = false, float peak_ratio = 0, QPoint overlay_offset = {}, PanReuse pan = PanReuse::Off);
    bool setGpuFrame(std::shared_ptr<const GpuFrame> frame, unsigned timeout_ms = 0);
    std::optional<std::array<float, 3>> trySamplePixel(const GpuFrame &frame, int x, int y);
    // Last rendered FP16 surface, expanded to RGBA32F scRGB for numeric validation.
    QImage readback() const;
#ifdef Q_OS_MACOS
    bool setExposureGain(float gain);
#endif
    std::uint64_t frames() const;
    // Refresh index of the most recently displayed frame, when the OS reports it.
    std::optional<std::uint32_t> displayedRefresh() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}

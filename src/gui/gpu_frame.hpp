// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/image.hpp"
#include <QImage>
#include <cstdint>
#include <functional>
#include <memory>

namespace rawdev {
struct View;
}

namespace rawdev::gui {
// The selected backend owns the native resource and its synchronization. Tiled images publish
// host-backed levels so the presenter only uploads the visible area.
struct NativeGpuImage;
struct GpuFrame {
    int width{}, height{}, orientation{};
    std::shared_ptr<const NativeGpuImage> native;
    std::vector<std::shared_ptr<const Image>> levels;
    // Sorted storage-space overrides. Base levels stay immutable and can be
    // shared by previews, undo and a concurrently running export.
    struct Patch {
        uint32_t index;
        Rgb rgb;
    };
    std::vector<std::vector<Patch>> patches;
    Rgb sample(size_t level, uint32_t index) const;
    std::vector<uint32_t> setPatches(std::vector<Patch> changes, const std::function<bool()> &cancel,
                                     const GpuFrame *previous = nullptr);
    std::shared_ptr<const Image> materialize(size_t level) const;
    using LevelAllocator = std::function<std::shared_ptr<Image>(size_t, int, int)>;
    void buildLevels(std::shared_ptr<const Image> full, const std::function<bool()> &cancel,
                     const LevelAllocator &allocate = {});
    QImage renderView(const View &view, const std::function<bool()> &cancel) const;
};
}

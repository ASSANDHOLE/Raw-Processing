// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/raw.hpp"
#include <functional>
#include <memory>

namespace rawdev {
using PixelShiftCancel = std::function<bool()>;
using PixelShiftProgress = std::function<void(const std::string &)>;
struct PixelShiftSettings {
    bool enabled{true};
    int scale{1}, reference{0};
    std::string method{"cubic"}; // cubic, adaptive, detail
    float motion{.5f}, detail{.65f}, chroma{1};
    bool operator==(const PixelShiftSettings &) const = default;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(PixelShiftSettings, enabled, scale, reference, method, motion,
                                                detail, chroma)
void validate_pixel_shift(const PixelShiftSettings &, std::size_t count = 0);
struct PixelShiftOrder {
    std::vector<std::filesystem::path> paths;
    std::vector<std::size_t> input_indices;
    nlohmann::json group;
};
PixelShiftOrder order_pixel_shift_sources(const std::vector<std::filesystem::path> &,
                                          const PixelShiftCancel & = {});
struct PixelShiftPosition {
    double dy{}, dx{}, correlation{}, spread{};
    bool reliable{true};
    int matched_patches{-1}; // Unknown for externally supplied positions and the identity frame.
    bool texture_search{};
};
struct PixelShiftResult {
    std::shared_ptr<const Image> image;
    nlohmann::json report;
};
// Immutable normalized CFA storage. Large file imports use a private file-backed
// mapping; reconstruction/registration scratch is tiled, not sixteen full RGBs.
class PixelShiftData {
  public:
    static std::shared_ptr<PixelShiftData> load(const std::vector<std::filesystem::path> &,
                                                const std::filesystem::path &cache_root,
                                                const PixelShiftCancel & = {},
                                                const PixelShiftProgress & = {});
    static std::shared_ptr<PixelShiftData> from_frames(std::vector<RawFrame>);
    ~PixelShiftData();
    std::size_t size() const;
    const RawFrame &source(std::size_t i) const;
    RawFrame canvas(int scale) const;
    std::vector<PixelShiftPosition> align(const PixelShiftCancel & = {}, const PixelShiftProgress & = {});
    PixelShiftResult reconstruct(const PixelShiftSettings &, const PixelShiftCancel & = {},
                                 const PixelShiftProgress & = {},
                                 const std::vector<PixelShiftPosition> *known_positions = nullptr,
                                 const std::array<std::array<float, 2>, 3> *known_noise = nullptr,
                                 std::array<int, 4> native_roi = {}, int tile_side = 128);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    PixelShiftData();
};
}

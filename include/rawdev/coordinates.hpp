// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/adjustments.hpp"
#include <memory>

namespace rawdev {
// The view in which a shape was authored. Its points and this snapshot are never
// rewritten by later lens/crop/rotation edits; only display/coverage is projected.
struct MaskSpace {
    LensCorrection lens;
    ChromaticAberration ca;
    Geometry geometry;
    int orientation{};
    int sampling_scale{1}; // Immutable grid in which the points were authored.
    MaskSpace() = default;
    MaskSpace(const LensCorrection &optics, const ChromaticAberration &aberration, const Geometry &view,
              int rotation, int scale = 1)
        : lens(optics), ca(aberration), geometry(view), orientation(rotation), sampling_scale(scale) {
        lens.vignetting_strength = 1; // Shading intensity has no bearing on a mask's coordinates.
    }
    bool operator==(const MaskSpace &) const = default;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MaskSpace, lens, ca, geometry, orientation, sampling_scale)
int sampling_scale(const RawFrame &frame);
using Coordinate = std::array<double, 2>;
// All coordinates are pixel centers in the unrotated reconstruction. Profile callbacks
// are evaluated by Lensfun; embedded radial tables can be evaluated directly by a backend.
struct OpticalCalibration {
    bool warp{}, camera_channels{}, replicate_border{}, profile_map{}, profile_gain{};
    int sampling{1};
    float center_x{}, center_y{}, half_diagonal{1}, scale{1};
    EmbeddedCurve distortion, red, blue, transmission;
    Matrix3 to_camera{}, to_working{};
};
class OpticalMap {
  public:
    struct Impl;
    std::shared_ptr<Impl> impl;
    OpticalMap(const LensCorrection &, const ChromaticAberration &, const RawFrame &,
               const std::function<bool()> &cancel = {});
    Image correct(const Image &, const RawFrame &, float shading_strength, bool retain_remap,
                  const std::function<bool()> &cancel = {});
    OpticalCalibration sampling_calibration(const RawFrame &) const;
    void coordinate_rows(int top, int rows, std::span<float> rgb_xy) const;
    void profile_gain_row(int y, std::span<Rgb> gains) const;
    Coordinate to_sensor(Coordinate point) const;
    Coordinate from_sensor(Coordinate point) const;
};
struct CoordinateField {
    int side{}, width{}, height{};
    std::vector<std::array<float, 2>> points;
    std::array<float, 2> at(float x, float y) const;
};
class MaskGeometry {
  public:
    MaskGeometry(const RawFrame &, MaskSpace current);
    ~MaskGeometry();
    const MaskSpace &space() const;
    Coordinate into(const MaskSpace &target, Coordinate point) const;
    Coordinate outof(const MaskSpace &origin, Coordinate point) const;
    // For processing: current coordinates must be the full, corrected sensor plane.
    // A null field means exact identity. Fields are regenerated from the snapshots.
    std::shared_ptr<const CoordinateField> field(const MaskSpace &target,
                                                 const std::function<bool()> &cancel = {});

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
RawFrame spatial_frame(const nlohmann::json &metadata);
}

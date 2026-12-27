// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/adjustments.hpp"
#include "rawdev/coordinates.hpp"
#include <optional>

namespace rawdev {
struct MaskPoint {
    float x{}, y{};
    bool operator==(const MaskPoint &) const = default;
};
struct RasterMask {
    int width{}, height{};
    std::shared_ptr<const std::vector<unsigned char>> pixels;
    bool operator==(const RasterMask &other) const {
        return width == other.width && height == other.height &&
               (pixels == other.pixels || (pixels && other.pixels && *pixels == *other.pixels));
    }
};
void to_json(nlohmann::json &j, const RasterMask &mask);
void from_json(const nlohmann::json &j, RasterMask &mask);
float raster_weight(const RasterMask &mask, float u, float v);
// Signed distances are measured in authoring-image pixels: negative is inside.
struct MaskFeather {
    bool enabled{};
    float start{-7}, end{};
    std::string curve{"smooth"};
    bool configured{};
    bool operator==(const MaskFeather &) const = default;
};
struct MaskEdgeSettings {
    bool holes{}, refine{};
    float hole_size{12}, radius{8}, amount{.7f};
    bool use_matte{};
    bool operator==(const MaskEdgeSettings &) const = default;
};
struct MaskRepair {
    std::vector<MaskPoint> points;
    float radius_x{}, radius_y{}, softness{};
    bool erase{};
    bool operator==(const MaskRepair &) const = default;
};
void validate_repairs(std::span<const MaskRepair> repairs);
RasterMask apply_repairs(const RasterMask &base, std::span<const MaskRepair> repairs,
                         const std::function<bool()> &cancel = {});
struct MaskSource {
    int width{}, height{};
    bool has_reference{true};
    std::shared_ptr<const std::vector<float>> logits;
    RasterMask guide;
    std::vector<MaskRepair> repairs;
    RasterMask matte;
    int matte_radius{};
    // New paint edits the SAM input. Absent on legacy post-refinement repairs.
    bool paint_input{};
    // Hard corrections on the finished matte are independent of SAM input paint.
    std::vector<MaskRepair> matte_repairs;
    bool operator==(const MaskSource &s) const {
        return width == s.width && height == s.height && has_reference == s.has_reference &&
               guide == s.guide && repairs == s.repairs && paint_input == s.paint_input &&
               matte_radius == s.matte_radius && matte == s.matte && matte_repairs == s.matte_repairs &&
               (logits == s.logits || (logits && s.logits && *logits == *s.logits));
    }
};
// 0 removes coverage, 255 adds coverage and 127 leaves the SAM value alone.
RasterMask paint_stencil(const MaskSource &, const std::function<bool()> &cancel = {});
void to_json(nlohmann::json &, const MaskSource &);
void from_json(const nlohmann::json &, MaskSource &);
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MaskFeather, enabled, start, end, curve, configured)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MaskEdgeSettings, holes, refine, hole_size, radius, amount, use_matte)
float feather_weight(float outward_distance, const MaskFeather &feather);
void validate_feather(const MaskFeather &feather);
RasterMask refine_mask(const MaskSource &source, const MaskEdgeSettings &edges, const MaskFeather &feather,
                       const std::function<bool()> &cancel = {});
// Dialog-owned, single-worker cache. Destruction releases the native-sized distance map.
class MaskRefinement {
  public:
    MaskRefinement();
    ~MaskRefinement();
    RasterMask refine(const MaskSource &, const MaskEdgeSettings &, const MaskFeather &,
                      const std::function<bool()> &cancel = {});

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
std::string compress_mask_bytes(std::span<const unsigned char> bytes);
std::vector<unsigned char> decompress_mask_bytes(const std::string &encoded, size_t expected);
struct MaskShape {
    int id{1};
    std::string kind{"rectangle"}, operation{"add"};
    std::vector<MaskPoint> points; // Corrected sensor coordinates, before output geometry.
    float feather{32}, radius{48}, opacity{1};
    bool enabled{true}, invert{};
    bool anchored{};
    MaskSpace space;
    RasterMask raster;
    MaskFeather feathering;
    MaskEdgeSettings edges;
    MaskSource source;
    // Clockwise degrees in the authored plane. The two corners remain unrotated.
    float rotation{};
    // Fraction of the start-to-end vector where the gradient reaches half strength.
    float gradient_midpoint{.5f};
    bool gradient_linear{};
    // Optional ordered (position, strength) stops. Empty keeps the original midpoint curve.
    std::vector<MaskPoint> gradient_stops;
    int within{}; // ID of a sibling used as a clipping mask, zero for none.
    bool operator==(const MaskShape &) const = default;
};
struct MaskRange {
    bool luminance{}, color{};
    float low{-16}, high{16}, softness{1}; // Stops relative to linear 18% gray, including HDR.
    float hue{}, width{30};
    bool operator==(const MaskRange &) const = default;
};
struct MaskGroup {
    int id{1};
    std::string name{"Local adjustment"};
    bool enabled{true}, invert{};
    float opacity{1};
    std::vector<MaskShape> shapes;
    MaskRange range;
    Grade grade;
    WhiteBalance white_balance{false};
    Defringe defringe;
    bool ignore_global{}, exclusive{};
    bool whole_image{}, protect{};
    bool hasCoverage() const { return whole_image || !shapes.empty(); }
    bool operator==(const MaskGroup &) const = default;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MaskPoint, x, y)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(MaskRepair, points, radius_x, radius_y, softness, erase)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MaskShape, id, kind, operation, points, feather, radius,
                                                opacity, enabled, invert, anchored, space, raster, feathering,
                                                edges, source, rotation, gradient_midpoint, gradient_linear,
                                                gradient_stops, within)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MaskRange, luminance, color, low, high, softness, hue, width)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MaskGroup, id, name, enabled, invert, opacity, shapes, range,
                                                grade, white_balance, defringe, ignore_global, exclusive,
                                                whole_image, protect)
void validate_mask(const MaskShape &shape, int width, int height);
void validate_masks(const std::vector<MaskGroup> &groups, int width, int height);
// Exclusive sets reserve geometric coverage, including feathered portions.
// Range restrictions do not allow two sets to claim the same region.
void validate_mask_exclusivity(const std::vector<MaskGroup> &groups, int width, int height,
                               const std::function<bool()> &cancel = {}, const RawFrame *frame = nullptr);
MaskPoint ellipse_axis(float degrees);
float gradient_strength(const MaskShape &shape, float position);
float mask_weight(const MaskShape &shape, float x, float y);
struct MaskLinks {
    std::array<int,64> parent{};
    std::array<bool,64> stencil{};
    explicit MaskLinks(const MaskGroup &);
};
float polygon_weight(std::span<const MaskPoint> points, float x, float y, float feather);
using MaskFields = std::vector<std::shared_ptr<const CoordinateField>>;
MaskFields mask_fields(const MaskGroup &group, MaskGeometry &geometry,
                       const std::function<bool()> &cancel = {});
float projected_mask_weight(const MaskShape &shape, float x, float y, const CoordinateField *field);
float mask_brightness_ev(Rgb reference);
float mask_group_weight(const MaskGroup &group, float x, float y, Rgb reference,
                        std::span<const std::shared_ptr<const CoordinateField>> fields = {},
                        const MaskLinks *links = nullptr);
std::vector<MaskGroup> mask_reservations(const std::vector<MaskGroup> &groups);
struct MaskCoverage {
    std::array<int, 4> bounds{}; // left, top, right, bottom; current corrected plane.
    std::vector<float> weights;  // Geometry only, before ranges, group inversion and opacity.
};
// Single-worker cache with a bounded amount of retained mask coverage.
class MaskCoverageCache {
  public:
    MaskCoverageCache(const RawFrame &, const LensCorrection & = {}, const ChromaticAberration & = {},
                      size_t budget = 128u * 1024 * 1024);
    ~MaskCoverageCache();
    // With a tile specified, compute only its intersection when retaining the full
    // mask would evict another mask needed by neighboring tiles.
    std::shared_ptr<const MaskCoverage> coverage(const MaskGroup &, const std::function<bool()> & = {},
                                                 std::optional<std::array<int, 4>> tile = {});
    bool validate(const std::vector<MaskGroup> &, const std::function<bool()> & = {});
    void prune(const std::vector<MaskGroup> &);
    size_t bytes() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
struct MaskCurveProbe {
    int group{}, channel{}, x{}, y{};
    float value{};
    bool sampled{};
};
Image apply_masks(const Image &image, const std::vector<MaskGroup> &groups, const RawFrame &frame,
                  const std::function<bool()> &cancel = {}, const Image *unadjusted = nullptr,
                  const LensCorrection &lens = {}, const ChromaticAberration &ca = {},
                  MaskCoverageCache *cache = nullptr, MaskCurveProbe *probe = nullptr);
}

// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/adjustments.hpp"
#include "rawdev/bracket.hpp"
#include "rawdev/pixelshift.hpp"
#include "rawdev/masks.hpp"
#include "rawdev/timing.hpp"
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <tuple>

namespace rawdev {
struct Region {
    int id{1};
    int x{}, y{}, width{}, height{}; // Sensor-space, right/bottom exclusive.
    std::string algorithm{"lmmse"};
    float strength{1};
    float feather{32};
    bool enabled{true};
    std::vector<MaskPoint> polygon; // Empty retains the original rectangular region.
    std::string mode{"rgb"};        // rgb, chroma, cleanup; separate from normal local masks.
    float chroma_scale{2};          // Gaussian scale in image pixels for local cleanup.
    MaskShape mask;                 // Nonempty: authored shape plus its original view geometry.
    bool operator==(const Region &) const = default;
};
struct PixelEdit {
    int x{}, y{}; // Displayed pixel in the geometry and sampling grid in which it was selected.
    MaskSpace space;
    Rgb rgb{};
    bool operator==(const PixelEdit &) const = default;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(PixelEdit, x, y, space, rgb)
struct RawDenoising {
    bool enabled{}, model{true}, separate_color{};
    bool operator==(const RawDenoising &) const = default;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(RawDenoising, enabled, model, separate_color)
// Each pass takes the preceding pass's scene-linear pixels. RAW decoding,
// lens geometry and final crop/pixel overrides belong to the photograph.
struct LayerAdjustments {
    Grade grade;
    WhiteBalance white_balance;
    NoiseReduction noise;
    Sharpening sharpening;
    Defringe defringe;
    Vignette vignette;
    std::vector<MaskGroup> masks;
    bool operator==(const LayerAdjustments &) const = default;
};
struct EditLayer {
    int id{1};
    std::string name;
    bool enabled{true}, locked{};
    LayerAdjustments adjustments;
    bool operator==(const EditLayer &) const = default;
};
struct Edits : LayerAdjustments {
    std::string algorithm{"amaze"};
    HighlightMode highlights{HighlightMode::None};
    RawDetail raw_detail;
    RawDenoising raw_denoising;
    const std::string &primary_algorithm() const {
        static const std::string learned = "rawnind";
        return raw_denoising.enabled && raw_denoising.model ? learned : algorithm;
    }
    RawDetail active_raw_detail() const {
        auto detail = raw_detail;
        if (!raw_denoising.enabled)
            detail.mosaic_strength = 0;
        return detail;
    }
    void copy_raw_denoising(const Edits &from) {
        raw_denoising = from.raw_denoising;
        raw_detail.mosaic_strength = from.raw_detail.mosaic_strength;
        raw_detail.rawnind_strength = from.raw_detail.rawnind_strength;
        raw_detail.rawnind_color = from.raw_detail.rawnind_color;
        raw_detail.rawnind_texture = from.raw_detail.rawnind_texture;
    }
    DualDemosaic dual;
    LensCorrection lens;
    ChromaticAberration ca;
    Geometry geometry;
    BracketSettings bracket;
    PixelShiftSettings pixel_shift;
    bool output_rolloff{};
    float output_peak_nits{1000};
    float effective_output_peak() const { return output_rolloff ? output_peak_nits : 0.f; }
    bool local_enabled{true};
    std::vector<Region> regions;  // Ordered: later regions blend over earlier ones.
    std::vector<EditLayer> layers; // Stored in application order, immediately after the base grade.
    const EditLayer *findLayer(int id) const;
    Edits stage(int id) const;
    void setStage(int id, const LayerAdjustments &adjustments);
    std::vector<PixelEdit> pixels;
    bool operator==(const Edits &) const = default;
};
struct Point {
    double x{}, y{};
};
struct Size {
    int width{}, height{};
};
struct View {
    int width{}, height{};         // Physical display pixels, not logical widget pixels.
    double center_x{}, center_y{}; // Oriented image-edge coordinates.
    double zoom{1};                // Physical display pixels per image pixel. 1 == actual 100%.
};
inline constexpr double max_pixel_zoom = 64.;
struct LocatedPixel {
    int x, y, index; // Storage coordinates in the final developed image.
};
MaskSpace pixel_space(const Edits &edits, const RawFrame &frame);
std::vector<LocatedPixel> locate_pixels(const Edits &edits, const RawFrame &frame, Size storage, int orientation);
std::shared_ptr<const Image> apply_pixel_edits(std::shared_ptr<const Image> image, const Edits &edits,
                                              const RawFrame &frame, int orientation);
struct Preview {
    Image image;
    std::vector<unsigned char> alpha;
    Preview(int width, int height) : image(width, height), alpha(pixel_count(width, height)) {}
};
struct Counters {
    unsigned decodes{}, reconstructions{}, compositions{}, optical_corrections{}, detail_passes{},
        color_passes{}, geometry_passes{}, bracket_merges{}, pixel_shift_merges{};
};
using CancelCheck = std::function<bool()>;
struct Cancelled : std::runtime_error {
    Cancelled() : std::runtime_error("Cancelled") {}
};

void check_cancelled(const CancelCheck &cancel);
Size oriented_size(int width, int height, int flip);
Point display_to_sensor(Point point, int width, int height, int flip);
Point sensor_to_display(Point point, int width, int height, int flip);
// Resolve per-camera defaults after header identification, without changing the user's Bayer preferences.
void adapt_raw_controls(Edits &edits, RawLayout layout);
void validate_edits(const Edits &edits, int width = 30000, int height = 30000);
float region_weight(const Region &region, double x, double y);
Rgb grade_pixel(Rgb value, const Grade &grade);
// When supplied, the image table spans Base and all editing layers. Projects
// share immutable raster storage without merging any editable mask settings.
nlohmann::json edits_to_json(const Edits &edits, bool omit_mask_payloads = false,
                             std::vector<RasterMask> *planes = nullptr);
Edits edits_from_json(const nlohmann::json &value, std::span<const RasterMask> planes = {});

// Single-worker ownership. Results are immutable shared buffers, safe to retain
// in the UI while the worker computes later revisions. Grades never enter the
// reconstruction/composition cache key.
class Session {
  public:
    using HardwareOptics = std::function<std::shared_ptr<const Image>(
        std::shared_ptr<const Image>, const OpticalMap &, const RawFrame &, float, const CancelCheck &)>;
    Session() = default;
    explicit Session(HardwareOptics optics) : hardware_optics_(std::move(optics)) {}
    explicit Session(RawFrame frame);
    void load(const std::filesystem::path &path, const CancelCheck &cancel = {});
    void load_bracket(const std::vector<std::filesystem::path> &paths, const CancelCheck &cancel = {});
    void load_pixel_shift(const std::vector<std::filesystem::path> &paths,
                          const std::filesystem::path &cache_root, const CancelCheck &cancel = {},
                          const PixelShiftProgress &progress = {});
    PixelShiftProgress pixel_shift_progress;
    const RawFrame &frame() const;
    std::shared_ptr<const RawFrame> single_raw() const {
        return bracket_frames_.empty() && !pixel_shift_data_ ? frame_ : nullptr;
    }
    std::vector<StageTiming> timings;
    Counters counters() const {
        return counters_;
    }
    std::shared_ptr<const Image> compose(const Edits &edits, const CancelCheck &cancel = {});
    // Reconstructed, optically corrected, composed and filtered; before color/geometry.
    std::shared_ptr<const Image> prepare(const Edits &edits, const CancelCheck &cancel = {});
    std::shared_ptr<const Image> develop(const Edits &edits, const CancelCheck &cancel = {});
    std::shared_ptr<const Image> before_geometry() const {
        return layered_ ? layered_ : (masked_ ? masked_ : color_);
    }
    std::shared_ptr<const Image> global_color() const {
        return color_;
    }
    std::shared_ptr<const Image> before_color() const {
        return color_input_;
    }
    float sample_curve(const Edits &, int group, int channel, int x, int y, const CancelCheck & = {});
    int output_orientation(const Edits &edits) const;
    Preview preview(const Image &composed, const Grade &grade, const View &view,
                    const CancelCheck &cancel = {}, int orientation = -1) const;
    Image export_image(const Image &composed, const Grade &grade, const CancelCheck &cancel = {},
                       int orientation = -1) const;

  private:
    std::shared_ptr<RawFrame> frame_;
    std::shared_ptr<PixelShiftData> pixel_shift_data_;
    std::optional<PixelShiftSettings> pixel_shift_key_;
    std::vector<std::shared_ptr<RawFrame>> bracket_frames_;
    std::vector<std::shared_ptr<const Image>> bracket_inputs_;
    std::string bracket_algorithm_;
    RawDetail raw_detail_key_;
    std::shared_ptr<const RawNindBasis> rawnind_basis_;
    std::weak_ptr<const Image> dual_detail_, dual_smooth_;
    std::shared_ptr<const Image> dual_base_;
    float dual_threshold_{};
    std::optional<BracketSettings> bracket_key_;
    std::map<std::string, nlohmann::json> bracket_reports_;
    struct CachedImage {
        std::string key;
        bool corrected;
        std::shared_ptr<const Image> image;
    };
    std::list<CachedImage> reconstruction_cache_; // Most recently used first, across both stages.
    std::vector<std::string> working_keys_;       // Primary first, then enabled alternatives.
    bool working_optics_{};
    std::string reconstruction_key(const std::string &algorithm, HighlightMode mode) const;
    std::shared_ptr<const Image> cached_image(const std::string &key, bool corrected);
    void cache_image(const std::string &key, bool corrected, const std::shared_ptr<const Image> &image);
    std::optional<Edits> composition_key_;
    std::shared_ptr<const Image> composed_;
    std::shared_ptr<const Image> cleanup_;
    std::weak_ptr<const Image> cleanup_base_;
    std::vector<Region> cleanup_prefix_;
    float cleanup_scale_{};
    std::optional<std::pair<LensCorrection, ChromaticAberration>> optical_key_;
    std::optional<OpticalMap> optical_map_;
    HardwareOptics hardware_optics_;
    std::shared_ptr<const Image> details_, color_, geometry_, details_input_, color_input_, geometry_input_;
    std::optional<std::pair<NoiseReduction, Sharpening>> details_key_;
    std::optional<std::tuple<Grade, WhiteBalance, Vignette, Defringe>> color_key_;
    std::optional<Geometry> geometry_key_;
    std::shared_ptr<const Image> pixel_input_, pixel_output_;
    std::vector<PixelEdit> pixel_key_;
    MaskSpace pixel_space_;
    std::shared_ptr<const Image> masked_, mask_input_, layered_;
    std::optional<std::vector<MaskGroup>> mask_key_;
    Counters counters_;
    std::unique_ptr<MaskCoverageCache> mask_cache_;
    std::optional<std::pair<LensCorrection, ChromaticAberration>> mask_space_;
    void reset_processing(bool keep_rawnind = false);
    std::shared_ptr<const Image> reconstruction(const std::string &algorithm, HighlightMode mode,
                                                const CancelCheck &cancel);
};
}

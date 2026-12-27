// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/raw.hpp"
#include <functional>
#include <memory>
#include <span>

namespace rawdev {
struct CurvePoint {
    float x{}, y{};
    bool operator==(const CurvePoint &) const = default;
};
using Curve = std::vector<CurvePoint>;
enum class CurveInterpolation { Linear, Smooth, LocalSmooth };
// All selective curves use the same post-RGB sample. The horizontal center line
// is neutral. Saturation spans 0–200%, light ±2 EV, and hue ±180 degrees.
enum SelectiveCurve { LumaSat, HueHue, HueSat, HueLuma, SatSat, SatLuma, SelectiveCount };
constexpr bool hue_input(int index) { return index == HueHue || index == HueSat || index == HueLuma; }
constexpr bool luma_output(int index) { return index == HueLuma || index == SatLuma; }
struct SelectiveAdjustment {
    Curve points{{0, .5f}, {1, .5f}};
    float amount{1};
    bool active() const;
    bool operator==(const SelectiveAdjustment &) const = default;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(SelectiveAdjustment, points, amount)
struct Curves {
    // Master luminance and R/G/B, in log1p coordinates over 0..range.
    float range{4};
    CurveInterpolation interpolation{CurveInterpolation::LocalSmooth};
    std::array<float, 4> amount{1, 1, 1, 1};
    std::array<Curve, 4> channels{{{{0, 0}, {1, 1}}, {{0, 0}, {1, 1}}, {{0, 0}, {1, 1}}, {{0, 0}, {1, 1}}}};
    std::array<SelectiveAdjustment, SelectiveCount> selective{};
    bool hasSelectiveEdits() const;
    bool operator==(const Curves &) const = default;
};
struct Grade {
    float exposure{}, saturation{1}; // First fields retain the v1 aggregate API.
    bool exposure_enabled{true}, tone_enabled{true}, contrast_enabled{true}, color_enabled{true},
        curves_enabled{};
    float highlights{}, shadows{}, whites{}, blacks{}, contrast{}, vibrance{}, hue{};
    Curves curves;
    bool operator==(const Grade &) const = default;
};
struct WhiteBalance {
    bool enabled{true};
    float temperature{}, tint{};  // Legacy v2 relative adjustments, retained for exact project migration.
    Rgb neutral_gains{1, 1, 1};   // Camera-channel multipliers, green normalized.
    float kelvin{}, tint_shift{}; // kelvin=0 retains exact as-shot/picked/legacy gains.
    bool operator==(const WhiteBalance &) const = default;
};
enum class NoiseMethod { Bilateral, Wavelet, Patch };
struct NoiseReduction {
    bool enabled{};
    float luminance{0.25f}, chroma{0.5f};
    int radius{3};
    float detail{0.5f}; // Higher values protect smaller brightness/color differences.
    NoiseMethod method{NoiseMethod::Bilateral};
    float coarse{.5f}, chroma_detail{.5f};
    float blotches{}; // Additional chroma-only smoothing over progressively wider neighborhoods.
    bool active() const { return enabled && (luminance > 0 || chroma > 0 || blotches > 0 || (method == NoiseMethod::Patch && coarse > 0)); }
    static NoiseReduction portrait() {
        NoiseReduction n;
        n.enabled = true;
        n.method = NoiseMethod::Wavelet;
        n.luminance = .04f;
        n.chroma = .8f;
        n.detail = .6f;
        n.coarse = .65f;
        n.chroma_detail = .35f;
        n.blotches = .85f;
        return n;
    }
    static NoiseReduction high_quality(bool strong = false) {
        NoiseReduction n;
        n.enabled = true;
        n.method = NoiseMethod::Patch;
        n.luminance = strong ? .80f : .42f;
        n.chroma = strong ? .94f : .85f;
        n.coarse = strong ? .70f : .42f;
        n.detail = strong ? .50f : .70f;
        n.chroma_detail = strong ? .42f : .5f;
        n.blotches = strong ? .72f : .55f;
        return n;
    }
    static NoiseReduction portrait_reference() {
        auto n = high_quality();
        n.luminance = .26f;
        n.coarse = .40f;
        return n;
    }
    bool operator==(const NoiseReduction &) const = default;
};
struct Sharpening {
    bool enabled{};
    float amount{0.5f}, radius{1}, threshold{0.005f}, clarity{};
    float halo_limit{};
    bool operator==(const Sharpening &) const = default;
};
struct LensCorrection {
    bool enabled{}, distortion{true}, vignetting{}, auto_scale{true};
    std::string profile{"auto"};
    std::string source{"auto"}; // auto: embedded first; embedded / profiles / manual
    float manual_distortion{}, scale{1}, crop_factor{}, focal{}, aperture{}, distance{1000};
    float vignetting_strength{1};
    bool operator==(const LensCorrection &) const = default;
};
struct ChromaticAberration {
    bool enabled{}, profile{true};
    float red_scale{1}, blue_scale{1};
    bool operator==(const ChromaticAberration &) const = default;
};
struct Defringe {
    bool enabled{};
    float purple{0.5f}, green{0.5f};
    float purple_hue{300}, green_hue{120}, purple_width{45}, green_width{40};
    float sensitivity{0.5f}, protection{0.5f};
    int radius{2};
    bool operator==(const Defringe &) const = default;
};
struct Vignette {
    bool enabled{};
    float amount{-0.5f}, midpoint{0.5f};
    bool operator==(const Vignette &) const = default;
};
struct Geometry {
    bool enabled{}, flip_horizontal{}, flip_vertical{}, fill{true};
    int quarter_turns{};
    float straighten{};
    float left{}, top{}, right{1}, bottom{1};
    bool operator==(const Geometry &) const = default;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(CurvePoint, x, y)
void to_json(nlohmann::json &value, const Curves &curves);
void from_json(const nlohmann::json &value, Curves &curves);
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Grade, exposure, saturation, exposure_enabled, tone_enabled,
                                                contrast_enabled, color_enabled, curves_enabled, highlights,
                                                shadows, whites, blacks, contrast, vibrance, hue, curves)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(WhiteBalance, enabled, temperature, tint, neutral_gains,
                                                kelvin, tint_shift)
inline void to_json(nlohmann::json &j, const NoiseReduction &n) {
    j = {{"enabled", n.enabled}, {"luminance", n.luminance}, {"chroma", n.chroma}, {"radius", n.radius},
         {"detail", n.detail}, {"wavelet", n.method == NoiseMethod::Wavelet}, {"coarse", n.coarse},
         {"chroma_detail", n.chroma_detail}, {"blotches", n.blotches}};
    if (n.method == NoiseMethod::Patch)
        j["method"] = "patch";
}
inline void from_json(const nlohmann::json &j, NoiseReduction &n) {
    n = {};
    n.enabled = j.value("enabled", n.enabled);
    n.luminance = j.value("luminance", n.luminance);
    n.chroma = j.value("chroma", n.chroma);
    n.radius = j.value("radius", n.radius);
    n.detail = j.value("detail", n.detail);
    n.coarse = j.value("coarse", n.coarse);
    n.chroma_detail = j.value("chroma_detail", n.chroma_detail);
    n.blotches = j.value("blotches", n.blotches);
    n.method = j.value("wavelet", false) ? NoiseMethod::Wavelet : NoiseMethod::Bilateral;
    if (j.contains("method")) {
        if (j.at("method") != "patch")
            throw std::invalid_argument("Unknown noise reduction method");
        n.method = NoiseMethod::Patch;
    }
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Sharpening, enabled, amount, radius, threshold, clarity, halo_limit)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(LensCorrection, enabled, distortion, vignetting, auto_scale,
                                                profile, source, manual_distortion, scale, crop_factor, focal,
                                                aperture, distance, vignetting_strength)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ChromaticAberration, enabled, profile, red_scale, blue_scale)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Defringe, enabled, purple, green, purple_hue, green_hue,
                                                purple_width, green_width, sensitivity, protection, radius)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Vignette, enabled, amount, midpoint)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Geometry, enabled, flip_horizontal, flip_vertical, fill,
                                                quarter_turns, straighten, left, top, right, bottom)
struct LensProfile {
    std::string id, label;
    bool distortion{}, vignetting{}, ca{};
};
struct LensStatus {
    std::string description, profile_id;
    std::string distortion_source, vignetting_source, ca_source;
    bool distortion{}, vignetting{}, ca{};
};
struct ScopePlane {
    static constexpr int bins = 256, columns = 256;
    std::array<std::array<std::uint32_t, bins>, 4> histogram{}; // R G B Y
    std::array<std::vector<std::uint32_t>, 4> waveform;
    ScopePlane();
};
struct Scopes {
    ScopePlane sdr, hdr;
    std::size_t samples{}, negative_samples{}, above_white_samples{};
    float minimum{}, maximum{};
};

// Channels 4 and up address the selective curves in enum order.
float curve_input_value(const Rgb &pixel, int channel, float *hueWeight = nullptr);
Grade grade_before_curve(Grade grade, int channel);
float curve_input_at(const Image &, const Grade &, const WhiteBalance &, const Vignette &, const Defringe &,
                     const RawFrame &, int x, int y, int channel, const std::function<bool()> &cancel = {});
bool geometry_active(const Geometry &geometry);
bool grade_identity(const Grade &grade);
std::vector<float> curve_slopes(const Curve &curve);
float curve_coordinate(const Curve &curve, float x, std::span<const float> slopes = {},
                       CurveInterpolation interpolation = CurveInterpolation::Smooth);
float evaluate_curve(const Curve &curve, float value, float range, std::span<const float> slopes = {},
                     CurveInterpolation interpolation = CurveInterpolation::Smooth);
float defringe_amount(const Rgb &value, float neighbor_min, float neighbor_max, const Defringe &settings);
void validate_defringe(const Defringe &settings);
Matrix3 white_balance_matrix(const WhiteBalance &wb, const RawFrame &frame);
Rgb white_balance_gains(const WhiteBalance &wb, const RawFrame &frame);
std::array<float, 2> white_balance_temperature(const WhiteBalance &wb, const RawFrame &frame);
Rgb neutral_white_balance(const Rgb &sample, const RawFrame &frame);
std::vector<LensProfile> lens_profiles();
LensStatus lens_status(const LensCorrection &lens, const ChromaticAberration &ca, const RawFrame &frame);
Image correct_optics(const Image &image, const LensCorrection &lens, const ChromaticAberration &ca,
                     const RawFrame &frame, const std::function<bool()> &cancel = {});
void grade_samples(std::span<Rgb> values, const Grade &grade);
Image apply_details(const Image &image, const NoiseReduction &noise, const Sharpening &sharp,
                    const std::function<bool()> &cancel = {});
std::vector<float> detail_gaussian_kernel(float sigma);
Image apply_color(const Image &image, const Grade &grade, const WhiteBalance &wb, const Vignette &vignette,
                  const RawFrame &frame, const std::function<bool()> &cancel = {},
                  const Defringe &defringe = {}, std::array<int, 4> bounds = {},
                  std::span<const float> coverage = {});
Image apply_geometry(const Image &image, const Geometry &geometry, int orientation,
                     const std::function<bool()> &cancel = {});
std::shared_ptr<Scopes> calculate_scopes(const Image &image, int orientation,
                                         const std::function<bool()> &cancel = {},
                                         const std::function<bool(int, int)> &include = {},
                                         bool sdr_rolloff = false,
                                         const std::function<Rgb(size_t)> &sample = {});
void validate_adjustments(const Grade &grade, const WhiteBalance &wb, const NoiseReduction &noise,
                          const Sharpening &sharp, const LensCorrection &lens, const ChromaticAberration &ca,
                          const Vignette &vignette, const Geometry &geometry);
}

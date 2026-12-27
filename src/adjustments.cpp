// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "rawdev/editor.hpp"
#include "temperature_table.hpp"
#include "rawdev/patch_denoise.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <mutex>
#include <numbers>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

namespace rawdev {
namespace {
constexpr Matrix3 identity{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
constexpr float gray = 0.18f;
void processing_threads() {
    static std::once_flag once;
    std::call_once(once, [] { cv::setNumThreads(8); });
}
float luminance(const Rgb &v) {
    return 0.2627f * v[0] + 0.6780f * v[1] + 0.0593f * v[2];
}
bool valid(float v, float lo, float hi) {
    return std::isfinite(v) && v >= lo && v <= hi;
}
bool neutral_wb(const WhiteBalance &w) {
    return !w.enabled ||
           (w.kelvin == 0 && w.temperature == 0 && w.tint == 0 && w.neutral_gains == Rgb{1, 1, 1});
}
Matrix3 multiply(const Matrix3 &a, const Matrix3 &b) {
    Matrix3 out{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            for (int k = 0; k < 3; ++k)
                out[r][c] += a[r][k] * b[k][c];
    return out;
}
Matrix3 inverse(const Matrix3 &a) {
    const double d = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) -
                     a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                     a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    if (!std::isfinite(d) || std::abs(d) < 1e-10)
        throw std::invalid_argument("Camera matrix cannot support white balance");
    Matrix3 out{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            out[c][r] = (a[(r + 1) % 3][(c + 1) % 3] * a[(r + 2) % 3][(c + 2) % 3] -
                         a[(r + 1) % 3][(c + 2) % 3] * a[(r + 2) % 3][(c + 1) % 3]) /
                        d;
    return out;
}
Matrix3 camera_to_working(const RawFrame &frame) {
    Matrix3 result{};
    for (int c = 0; c < 3; ++c) {
        Rgb v{};
        v[c] = 1;
        const auto converted = srgb_to_rec2020(transform(frame.camera_to_srgb, v));
        for (int r = 0; r < 3; ++r)
            result[r][c] = converted[r];
    }
    return result;
}
constexpr Matrix3 srgb_xyz{
    {{.4124564, .3575761, .1804375}, {.2126729, .7151522, .0721750}, {.0193339, .1191920, .9503041}}};
Rgb metadata_gains(const RawFrame &frame, const char *key) {
    Rgb result{1, 1, 1};
    if (frame.metadata.contains(key)) {
        const auto &values = frame.metadata.at(key);
        for (int c = 0; c < 3; ++c) {
            result[c] = values.at(c).get<float>();
            if (!std::isfinite(result[c]) || result[c] <= 0)
                throw std::invalid_argument("Invalid camera white-balance calibration");
        }
    }
    return result;
}
struct WhiteUV {
    double u, v, du, dv;
};
WhiteUV temperature_uv(double mired) {
    using namespace temperature_detail;
    for (int i = 0; i < 30; ++i) {
        const auto &a = table[i], &b = table[i + 1];
        if (mired > b.mired && i < 29)
            continue;
        const auto f = (mired - a.mired) / (b.mired - a.mired);
        const auto na = std::hypot(1.0, a.slope), nb = std::hypot(1.0, b.slope);
        const auto du = std::lerp(1 / na, 1 / nb, f);
        const auto dv = std::lerp(a.slope / na, b.slope / nb, f);
        const auto n = std::hypot(du, dv);
        return {std::lerp(a.u, b.u, f), std::lerp(a.v, b.v, f), du / n, dv / n};
    }
    throw std::invalid_argument("Temperature outside the supported range");
}
Rgb temperature_xyz(float kelvin, float tint) {
    auto p = temperature_uv(1e6 / kelvin);
    p.u -= p.du * tint / 3000;
    p.v -= p.dv * tint / 3000;
    return {float(1.5 * p.u / p.v), 1, float((2 - .5 * p.u - 5 * p.v) / p.v)};
}
std::array<float, 2> xyz_temperature(const Rgb &xyz) {
    using namespace temperature_detail;
    const double denominator = xyz[0] + 15 * xyz[1] + 3 * xyz[2];
    if (!(denominator > 0))
        return {6500, 0};
    const double u = 4 * xyz[0] / denominator, v = 6 * xyz[1] / denominator;
    double previous = 0, mired = 500;
    for (int i = 0; i < 31; ++i) {
        const auto &p = table[i];
        const double distance = ((v - p.v) - p.slope * (u - p.u)) / std::hypot(1.0, p.slope);
        if (i && (distance <= 0 || i == 30)) {
            const auto f = std::clamp(previous / (previous - distance), 0.0, 1.0);
            mired = std::lerp(table[i - 1].mired, p.mired, f);
            break;
        }
        previous = distance;
    }
    mired = std::clamp(mired, 40.0, 500.0);
    const auto p = temperature_uv(mired);
    return {float(1e6 / mired),
            float(std::clamp(-3000 * ((u - p.u) * p.du + (v - p.v) * p.dv), -150.0, 150.0))};
}
bool identity_curve(const Curve &curve) {
    return std::all_of(curve.begin(), curve.end(), [](const CurvePoint &p) { return p.x == p.y; });
}
struct CurveSample {
    float hue{}, saturation{}, chroma{};
};
CurveSample sample_color(const Rgb &value) {
    auto rgb = rec2020_to_srgb(value);
    for (auto &v : rgb)
        v = std::max(0.f, v);
    const auto [lo, hi] = std::minmax_element(rgb.begin(), rgb.end());
    const auto delta = *hi - *lo;
    if (delta <= 1e-6f)
        return {};
    float sector = *hi == rgb[0]   ? (rgb[1] - rgb[2]) / delta
                   : *hi == rgb[1] ? 2 + (rgb[2] - rgb[0]) / delta
                                   : 4 + (rgb[0] - rgb[1]) / delta;
    if (sector < 0)
        sector += 6;
    return {sector / 6, delta / *hi, delta};
}
// Linear sRGB hue wheel. Rotate only the chromatic difference so signed
// components and the original Rec.2020 luminance survive the rotation.
Rgb hue_wheel(float turns) {
    const float h = 6 * (turns - std::floor(turns));
    return {std::clamp(std::abs(h - 3) - 1, 0.f, 1.f),
            std::clamp(2 - std::abs(h - 2), 0.f, 1.f),
            std::clamp(2 - std::abs(h - 4), 0.f, 1.f)};
}
struct ColorOperator {
    const Grade &g;
    float exposure, contrast, hue_cos, hue_sin;
    bool tone, color, curves;
    std::array<bool, 4> curve_active{};
    std::array<std::vector<float>, 4> slopes;
    std::array<std::vector<float>, SelectiveCount> selective_slopes;
    std::array<bool, SelectiveCount> selective_active{};
    bool selective{};
    explicit ColorOperator(const Grade &grade)
        : g(grade), exposure(g.exposure_enabled ? std::exp2(g.exposure) : 1),
          contrast(g.contrast_enabled ? std::exp2(g.contrast) : 1),
          hue_cos(std::cos(g.hue * std::numbers::pi_v<float> / 180)),
          hue_sin(std::sin(g.hue * std::numbers::pi_v<float> / 180)),
          tone(g.tone_enabled && (g.highlights != 0 || g.shadows != 0 || g.whites != 0 || g.blacks != 0)),
          color(g.color_enabled), curves(g.curves_enabled) {
        for (int c = 0; c < 4; ++c) {
            curve_active[c] = curves && g.curves.amount[c] != 0 && !identity_curve(g.curves.channels[c]);
            if (curve_active[c] && g.curves.interpolation == CurveInterpolation::Smooth)
                slopes[c] = curve_slopes(g.curves.channels[c]);
        }
        for (int i = 0; i < SelectiveCount; ++i) {
            const auto &adjustment = g.curves.selective[i];
            selective_active[i] = curves && adjustment.active();
            selective |= selective_active[i];
            if (selective_active[i] && g.curves.interpolation == CurveInterpolation::Smooth)
                selective_slopes[i] = curve_slopes(adjustment.points);
        }
    }
    Rgb apply_selective(Rgb value) const {
        const float y = luminance(value);
        const auto sample = sample_color(value);
        const auto change = [&](int index, float input) {
            if (!selective_active[index])
                return 0.f;
            const auto &adjustment = g.curves.selective[index];
            return (curve_coordinate(adjustment.points, input, selective_slopes[index],
                                     g.curves.interpolation) - .5f) * adjustment.amount;
        };
        const float tone = std::log1p(std::max(0.f, y)) / std::log1p(g.curves.range);
        // Hue has no meaning at gray. Fade the correction over the first 5% of saturation.
        const float hueWeight = std::min(1.f, sample.saturation * 20);
        const float shift = change(HueHue, sample.hue) * hueWeight;
        const float gain = std::exp2(4 * (change(HueLuma, sample.hue) * hueWeight +
                                           change(SatLuma, sample.saturation)));
        const float sat = (1 + 2 * change(LumaSat, tone)) * (1 + 2 * change(HueSat, sample.hue) * hueWeight) *
                          (1 + 2 * change(SatSat, sample.saturation));
        if (shift != 0) {
            const auto original = hue_wheel(sample.hue);
            auto delta = hue_wheel(sample.hue + shift);
            for (int c = 0; c < 3; ++c)
                delta[c] = (delta[c] - original[c]) * sample.chroma;
            delta = srgb_to_rec2020(delta);
            const float dy = luminance(delta);
            for (int c = 0; c < 3; ++c)
                value[c] += delta[c] - dy;
        }
        for (auto &v : value)
            v = (sat == 1 ? v : y + (v - y) * sat) * gain;
        return value;
    }
    Rgb operator()(Rgb value, float local_exposure = 1) const {
        for (auto &v : value)
            v *= exposure * local_exposure;
        // Chromatic adjustments preserve luminance. Retain the tone target
        // instead of recomputing a near-zero sum from large signed channels.
        float curve_luma = luminance(value);
        if (tone || contrast != 1) {
            const float y = curve_luma, positive = std::max(y, 0.0f);
            float target = y;
            if (tone) {
                const float s = positive / gray, h = positive / 0.6f, w = positive / 1.2f;
                const float stops = 2 * g.shadows / (1 + s * s) + 2 * g.highlights * (h * h / (1 + h * h)) +
                                    g.whites * (w * w / (1 + w * w));
                target = y * std::exp2(stops) + 0.025f * g.blacks / (1 + s * s);
            }
            if (contrast != 1 && target > 0)
                target = gray * std::pow(target / gray, contrast);
            curve_luma = target;
            if (std::abs(y) > 1e-6f) {
                const float scale = target / y;
                for (auto &v : value)
                    v *= scale;
            } else
                for (auto &v : value)
                    v += target - y;
        }
        if (color) {
            if (g.hue != 0) {
                const float y = luminance(value), u = value[0] - y, v = value[2] - y;
                value[0] = y + hue_cos * u - hue_sin * v;
                value[2] = y + hue_sin * u + hue_cos * v;
                value[1] = (y - 0.2627f * value[0] - 0.0593f * value[2]) / 0.6780f;
            }
            if (g.saturation != 1 || g.vibrance != 0) {
                const float y = luminance(value);
                float saturation = g.saturation;
                if (g.vibrance != 0) {
                    const auto [lo, hi] = std::minmax_element(value.begin(), value.end());
                    const float colorfulness = std::clamp((*hi - *lo) / (std::abs(*hi) + 0.05f), 0.0f, 1.0f);
                    saturation *= 1 + g.vibrance * (1 - colorfulness);
                }
                for (auto &v : value)
                    v = std::lerp(y, v, saturation);
            }
        }
        if (curve_active[0]) {
            const float y = curve_luma,
                        target = std::lerp(y,
                                           evaluate_curve(g.curves.channels[0], y, g.curves.range, slopes[0],
                                                          g.curves.interpolation),
                                           g.curves.amount[0]);
            if (std::abs(y) > 1e-6f)
                for (auto &v : value)
                    v *= target / y;
            else
                for (auto &v : value)
                    v += target - y;
        }
        for (int c = 0; c < 3; ++c)
            if (curve_active[c + 1])
                value[c] = std::lerp(value[c],
                                     evaluate_curve(g.curves.channels[c + 1], value[c], g.curves.range,
                                                    slopes[c + 1], g.curves.interpolation),
                                     g.curves.amount[c + 1]);
        return selective ? apply_selective(value) : value;
    }
};
cv::Mat view_mat(const Image &image) {
    return {image.height, image.width, CV_32FC3, const_cast<Rgb *>(image.pixels.data())};
}
Image from_mat(const cv::Mat &matrix) {
    Image image(matrix.cols, matrix.rows);
    matrix.copyTo(view_mat(image));
    return image;
}
}

bool SelectiveAdjustment::active() const {
    return amount != 0 && std::any_of(points.begin(), points.end(), [](CurvePoint p) { return p.y != .5f; });
}
bool Curves::hasSelectiveEdits() const {
    return selective != std::array<SelectiveAdjustment, SelectiveCount>{};
}
bool grade_identity(const Grade &g) {
    return (!g.exposure_enabled || g.exposure == 0) &&
           (!g.tone_enabled || (g.shadows == 0 && g.highlights == 0 && g.whites == 0 && g.blacks == 0)) &&
           (!g.contrast_enabled || g.contrast == 0) &&
           (!g.color_enabled || (g.saturation == 1 && g.vibrance == 0 && g.hue == 0)) &&
           (!g.curves_enabled ||
            (std::all_of(g.curves.channels.begin(), g.curves.channels.end(), identity_curve) &&
             std::none_of(g.curves.selective.begin(), g.curves.selective.end(),
                          [](const auto &c) { return c.active(); })));
}
bool geometry_active(const Geometry &g) {
    return g.enabled && (g.left != 0 || g.top != 0 || g.right != 1 || g.bottom != 1 || g.straighten != 0 ||
                         g.quarter_turns != 0 || g.flip_horizontal || g.flip_vertical);
}
void to_json(nlohmann::json &j, const Curves &c) {
    j = {{"range", c.range},
         {"channels", c.channels},
         {"amount", c.amount},
         {"smooth", c.interpolation != CurveInterpolation::Linear}};
    if (c.hasSelectiveEdits())
        j["selective"] = c.selective;
    if (c.interpolation == CurveInterpolation::LocalSmooth)
        j["interpolation"] = "local_smooth";
}
void from_json(const nlohmann::json &j, Curves &c) {
    const Curves defaults;
    c.range = j.value("range", defaults.range);
    c.channels = j.value("channels", defaults.channels);
    c.amount = j.value("amount", defaults.amount);
    if (j.contains("selective") && (!j.at("selective").is_array() || j.at("selective").size() != SelectiveCount))
        throw std::invalid_argument("Invalid selective curve list");
    c.selective = j.value("selective", defaults.selective);
    c.interpolation = j.value("smooth", true) ? CurveInterpolation::Smooth : CurveInterpolation::Linear;
    if (j.contains("interpolation")) {
        if (j.at("interpolation") != "local_smooth")
            throw std::invalid_argument("Unknown curve interpolation");
        c.interpolation = CurveInterpolation::LocalSmooth;
    }
}
std::vector<float> curve_slopes(const Curve &curve) {
    // PCHIP: weighted harmonic interior derivatives and limited one-sided endpoints.
    // Preserves local extrema without ringing, including non-monotonic user curves.
    const auto n = curve.size();
    std::vector<float> slopes(n), h(n - 1), d(n - 1);
    for (std::size_t i = 0; i + 1 < n; ++i) {
        h[i] = curve[i + 1].x - curve[i].x;
        d[i] = (curve[i + 1].y - curve[i].y) / h[i];
    }
    if (n == 2) {
        slopes[0] = slopes[1] = d[0];
        return slopes;
    }
    const auto endpoint = [](float h0, float h1, float d0, float d1) {
        float m = ((2 * h0 + h1) * d0 - h0 * d1) / (h0 + h1);
        if (m * d0 <= 0)
            return 0.f;
        if (d0 * d1 <= 0 && std::abs(m) > 3 * std::abs(d0))
            m = 3 * d0;
        return m;
    };
    slopes.front() = endpoint(h[0], h[1], d[0], d[1]);
    slopes.back() = endpoint(h[n - 2], h[n - 3], d[n - 2], d[n - 3]);
    for (std::size_t i = 1; i + 1 < n; ++i) {
        if (d[i - 1] * d[i] <= 0)
            slopes[i] = 0;
        else {
            const float w1 = 2 * h[i] + h[i - 1], w2 = h[i] + 2 * h[i - 1];
            slopes[i] = (w1 + w2) / (w1 / d[i - 1] + w2 / d[i]);
        }
    }
    return slopes;
}
float curve_coordinate(const Curve &curve, float x, std::span<const float> slopes,
                       CurveInterpolation interpolation) {
    if (x <= curve.front().x)
        return curve.front().y;
    const auto right =
        std::upper_bound(curve.begin(), curve.end(), x, [](float v, const CurvePoint &p) { return v < p.x; });
    if (right == curve.end())
        return curve.back().y;
    const auto i = std::size_t(right - curve.begin());
    const auto &a = *(right - 1), &b = *right;
    const float h = b.x - a.x, t = (x - a.x) / h;
    if (interpolation == CurveInterpolation::LocalSmooth) {
        // Hermite segment with independent, equal endpoint tangents. Unit slope
        // eases small offsets into the diagonal. Limit tangents on flat or falling
        // segments so the mapping stays between the two endpoint values.
        const float s = t * t * (3 - 2 * t);
        const float tangent = std::clamp(2 * (b.y - a.y), 0.f, h);
        return std::lerp(a.y, b.y, s) + tangent * (t - s);
    }
    if (slopes.empty() || interpolation == CurveInterpolation::Linear)
        return std::lerp(a.y, b.y, t);
    const float t2 = t * t, t3 = t2 * t;
    return (2 * t3 - 3 * t2 + 1) * a.y + (t3 - 2 * t2 + t) * h * slopes[i - 1] + (-2 * t3 + 3 * t2) * b.y +
           (t3 - t2) * h * slopes[i];
}
float evaluate_curve(const Curve &curve, float value, float range, std::span<const float> slopes,
                     CurveInterpolation interpolation) {
    if (identity_curve(curve))
        return value;
    const float normalizer = std::log1p(range);
    const auto decode = [normalizer](float v) { return std::expm1(v * normalizer); };
    if (value <= 0)
        return value + decode(curve.front().y);
    if (value >= range)
        return value + decode(curve.back().y) - range;
    const float x = std::log1p(value) / normalizer;
    if (x >= 1)
        return value + decode(curve.back().y) - range;
    return decode(curve_coordinate(curve, x, slopes, interpolation));
}
float defringe_amount(const Rgb &value, float neighbor_min, float neighbor_max, const Defringe &settings) {
    if (!settings.enabled)
        return 0;
    auto rgb = rec2020_to_srgb(value);
    for (auto &v : rgb)
        v = std::max(v, 0.f);
    const auto [lo, hi] = std::minmax_element(rgb.begin(), rgb.end());
    const float delta = *hi - *lo;
    if (delta < 1e-6f || *hi < 1e-6f)
        return 0;
    float hue = *hi == rgb[0]   ? (rgb[1] - rgb[2]) / delta
                : *hi == rgb[1] ? 2 + (rgb[2] - rgb[0]) / delta
                                : 4 + (rgb[0] - rgb[1]) / delta;
    hue *= 60;
    if (hue < 0)
        hue += 360;
    const auto smooth = [](float a, float b, float x) {
        const float t = std::clamp((x - a) / (b - a), 0.f, 1.f);
        return t * t * (3 - 2 * t);
    };
    const auto band = [&](float center, float width) {
        const float distance = std::abs(hue - center);
        return 1 - smooth(width * .5f, width, std::min(distance, 360 - distance));
    };
    const float saturation = delta / *hi;
    const float contrast = (neighbor_max - neighbor_min) / (std::abs(luminance(value)) + .1f);
    const float threshold = std::lerp(.3f, .01f, settings.sensitivity);
    return std::max(settings.purple * band(settings.purple_hue, settings.purple_width),
                    settings.green * band(settings.green_hue, settings.green_width)) *
           smooth(threshold, threshold * 2 + .02f, contrast) * smooth(.02f, .15f, saturation) *
           (1 - settings.protection * smooth(.25f, .9f, saturation));
}
void validate_defringe(const Defringe &f) {
    if (!valid(f.purple, 0, 1) || !valid(f.green, 0, 1) || !valid(f.purple_hue, 0, 360) ||
        !valid(f.green_hue, 0, 360) || !valid(f.purple_width, 5, 90) || !valid(f.green_width, 5, 90) ||
        !valid(f.sensitivity, 0, 1) || !valid(f.protection, 0, 1) || f.radius < 1 || f.radius > 8)
        throw std::invalid_argument("Invalid color-fringe settings");
}
void grade_samples(std::span<Rgb> values, const Grade &grade) {
    if (grade_identity(grade))
        return;
    const ColorOperator op(grade);
    for (auto &value : values)
        value = op(value);
}
Rgb grade_pixel(Rgb value, const Grade &grade) {
    if (grade_identity(grade))
        return value;
    return ColorOperator(grade)(value);
}
Rgb white_balance_gains(const WhiteBalance &wb, const RawFrame &frame) {
    if (wb.kelvin > 0) {
        const auto camera = transform(inverse(multiply(srgb_xyz, frame.camera_to_srgb)),
                                      temperature_xyz(wb.kelvin, wb.tint_shift));
        const auto daylight = metadata_gains(frame, "daylight_white_balance_green_reference");
        const auto shot = metadata_gains(frame, "white_balance_multipliers_green_reference");
        Rgb gains;
        for (int c = 0; c < 3; ++c)
            gains[c] = daylight[c] / (std::max(camera[c], 1e-4f) * shot[c]);
        const auto green = gains[1];
        for (auto &gain : gains)
            gain /= green;
        return gains;
    }
    auto gains = wb.neutral_gains;
    gains[0] *= std::exp2(wb.temperature);
    gains[1] *= std::exp2(-wb.tint);
    gains[2] *= std::exp2(-wb.temperature);
    const float green = gains[1];
    for (auto &gain : gains)
        gain /= green;
    return gains;
}
std::array<float, 2> white_balance_temperature(const WhiteBalance &wb, const RawFrame &frame) {
    if (wb.kelvin > 0)
        return {wb.kelvin, wb.tint_shift};
    const auto gains = white_balance_gains(wb, frame);
    const auto daylight = metadata_gains(frame, "daylight_white_balance_green_reference");
    const auto shot = metadata_gains(frame, "white_balance_multipliers_green_reference");
    Rgb camera;
    for (int c = 0; c < 3; ++c)
        camera[c] = daylight[c] / (shot[c] * gains[c]);
    return xyz_temperature(transform(multiply(srgb_xyz, frame.camera_to_srgb), camera));
}
Matrix3 white_balance_matrix(const WhiteBalance &wb, const RawFrame &frame) {
    if (neutral_wb(wb))
        return identity;
    const auto gains = white_balance_gains(wb, frame);
    Matrix3 diagonal{};
    for (int c = 0; c < 3; ++c)
        diagonal[c][c] = gains[c] / gains[1];
    const auto matrix = camera_to_working(frame);
    return multiply(multiply(matrix, diagonal), inverse(matrix));
}
Rgb neutral_white_balance(const Rgb &sample, const RawFrame &frame) {
    const auto camera = transform(inverse(camera_to_working(frame)), sample);
    Rgb gains{};
    for (int c = 0; c < 3; ++c) {
        if (!std::isfinite(camera[c]) || camera[c] < 1e-5f)
            throw std::invalid_argument("Choose a brighter neutral patch with all color channels present");
        gains[c] = camera[1] / camera[c];
        if (!valid(gains[c], 0.02f, 50.0f))
            throw std::invalid_argument("That patch is too strongly colored for neutral white balance");
    }
    return gains;
}
Image apply_color(const Image &input, const Grade &grade, const WhiteBalance &wb, const Vignette &vignette,
                  const RawFrame &frame, const std::function<bool()> &cancel, const Defringe &defringe,
                  std::array<int, 4> bounds, std::span<const float> coverage) {
    processing_threads();
    if (bounds == std::array<int, 4>{})
        bounds = {0, 0, input.width, input.height};
    const auto [left, top, right, bottom] = bounds;
    if (left < 0 || top < 0 || right > input.width || bottom > input.height || right <= left || bottom <= top)
        throw std::invalid_argument("Invalid color processing bounds");
    Image output(right - left, bottom - top);
    if (!coverage.empty() && coverage.size() != output.pixels.size())
        throw std::invalid_argument("Invalid color coverage");
    const auto matrix = white_balance_matrix(wb, frame);
    const bool use_wb = !neutral_wb(wb);
    const ColorOperator op(grade);
    cv::parallel_for_(cv::Range(top, bottom), [&](const cv::Range &rows) {
        for (int y = rows.start; y < rows.end; ++y) {
            if (cancel && cancel())
                return;
            for (int x = left; x < right; ++x) {
                const auto out = size_t(y - top) * output.width + x - left;
                if (!coverage.empty() && coverage[out] == 0)
                    continue;
                const auto i = std::size_t(y) * input.width + x;
                auto value = input.pixels[i];
                if (use_wb)
                    value = transform(matrix, value);
                if (defringe.enabled && (defringe.purple > 0 || defringe.green > 0)) {
                    float lo = luminance(value), hi = lo;
                    for (int dy : {-defringe.radius, 0, defringe.radius})
                        for (int dx : {-defringe.radius, 0, defringe.radius}) {
                            auto neighbor =
                                input.pixels[std::size_t(std::clamp(y + dy, 0, input.height - 1)) *
                                                 input.width +
                                             std::clamp(x + dx, 0, input.width - 1)];
                            if (use_wb)
                                neighbor = transform(matrix, neighbor);
                            const float l = luminance(neighbor);
                            lo = std::min(lo, l);
                            hi = std::max(hi, l);
                        }
                    const float amount = defringe_amount(value, lo, hi, defringe), l = luminance(value);
                    for (auto &v : value)
                        v = std::lerp(v, l, amount);
                }
                float exposure = 1;
                if (vignette.enabled && vignette.amount != 0) {
                    const float nx = (x + 0.5f) * 2 / input.width - 1;
                    const float ny = (y + 0.5f) * 2 / input.height - 1;
                    const float t = std::clamp((std::hypot(nx, ny) - vignette.midpoint) /
                                                   (std::sqrt(2.0f) - vignette.midpoint),
                                               0.0f, 1.0f);
                    exposure = std::exp2(vignette.amount * t * t * (3 - 2 * t));
                }
                output.pixels[out] = op(value, exposure);
            }
        }
    });
    check_cancelled(cancel);
    statistics(output);
    return output;
}
Grade grade_before_curve(Grade grade, int channel) {
    if (channel < 0 || channel >= 4 + SelectiveCount)
        throw std::invalid_argument("Invalid curve channel");
    for (auto &adjustment : grade.curves.selective)
        adjustment.amount = 0;
    if (channel >= 4)
        return grade;
    grade.curves_enabled = channel > 0;
    for (int c = 1; c < 4; ++c)
        grade.curves.amount[c] = 0;
    return grade;
}
float curve_input_value(const Rgb &pixel, int channel, float *hueWeight) {
    if (channel == 0 || channel == 4 + LumaSat)
        return luminance(pixel);
    if (channel >= 1 && channel <= 3)
        return pixel[channel - 1];
    if (channel < 4 || channel >= 4 + SelectiveCount)
        throw std::invalid_argument("Invalid curve channel");
    const auto sample = sample_color(pixel);
    if (hueWeight && hue_input(channel - 4))
        *hueWeight = std::min(1.f, sample.saturation * 20);
    if (!hueWeight && hue_input(channel - 4) && sample.saturation < .001f)
        throw std::invalid_argument("Pick a colored pixel to sample hue");
    return hue_input(channel - 4) ? sample.hue : sample.saturation;
}
float curve_input_at(const Image &image, const Grade &grade, const WhiteBalance &wb, const Vignette &vignette,
                     const Defringe &fringe, const RawFrame &frame, int x, int y, int channel,
                     const std::function<bool()> &cancel) {
    const auto before = grade_before_curve(grade, channel);
    const auto pixel =
        apply_color(image, before, wb, vignette, frame, cancel, fringe, {x, y, x + 1, y + 1}).pixels[0];
    return curve_input_value(pixel, channel);
}
std::vector<float> detail_gaussian_kernel(float sigma) {
    if (!std::isfinite(sigma) || sigma <= 0 || sigma > 16)
        throw std::invalid_argument("Invalid detail blur size");
    const int size = cvRound(sigma * 8 + 1) | 1;
    const auto kernel = cv::getGaussianKernel(size, sigma, CV_32F);
    return {kernel.ptr<float>(), kernel.ptr<float>() + size};
}
namespace {
// Filter color differences along each row/column. Snapshot each line before writing it,
// so the result is symmetric and the CPU path needs only line-sized worker scratch.
void reduce_color_blotches(Image &im, const NoiseReduction &noise, const std::function<bool()> &cancel) {
    const float colorTolerance = .14f * std::exp2(3.f * (.5f - noise.chroma_detail));
    const float colorInvVar = 1.f / (colorTolerance * colorTolerance);
    for (int spacing : {1, 3, 7}) {
        for (bool vertical : {false, true}) {
            check_cancelled(cancel);
            const int length = vertical ? im.height : im.width;
            const int lines = vertical ? im.width : im.height;
            const int stride = vertical ? im.width : 1;
            constexpr std::array<int, 4> offsets{-2, -1, 1, 2};
            std::vector<std::array<int, 4>> neighbors(length);
            for (int i = 0; i < length; ++i)
                for (int j = 0; j < 4; ++j)
                    neighbors[i][j] =
                        cv::borderInterpolate(i + offsets[j] * spacing, length, cv::BORDER_REFLECT_101);
            cv::parallel_for_(cv::Range(0, lines), [&](const cv::Range &range) {
                std::vector<Rgb> guide(length);
                for (int line = range.start; line < range.end; ++line) {
                    check_cancelled(cancel);
                    auto *origin = im.pixels.data() + (vertical ? size_t(line) : size_t(line) * im.width);
                    for (int i = 0; i < length; ++i) {
                        const auto &rgb = origin[size_t(i) * stride];
                        const float l = luminance(rgb), scale = std::abs(l) + .05f;
                        guide[i] = {l, (rgb[0] - l) / scale, (rgb[2] - l) / scale};
                    }
                    for (int i = 0; i < length; ++i) {
                        const auto &center = guide[i];
                        float weightSum = 6, red = 0, blue = 0;
                        for (int j = 0; j < 4; ++j) {
                            const auto &other = guide[neighbors[i][j]];
                            const float dl =
                                (other[0] - center[0]) /
                                (.15f * (.04f + std::max(std::abs(center[0]), std::abs(other[0]))));
                            const float dr = other[1] - center[1], db = other[2] - center[2];
                            const float distance = dl * dl + (dr * dr + db * db) * colorInvVar;
                            const float weight =
                                (std::abs(offsets[j]) == 1 ? 4.f : 1.f) / (1.f + distance * distance);
                            red += weight * dr;
                            blue += weight * db;
                            weightSum += weight;
                        }
                        const float blend = noise.blotches * (std::abs(center[0]) + .05f) / weightSum;
                        auto &rgb = origin[size_t(i) * stride];
                        rgb[0] += blend * red;
                        rgb[1] -= blend * (.2627f * red + .0593f * blue) / .6780f;
                        rgb[2] += blend * blue;
                    }
                }
            });
        }
    }
}
} // namespace
Image apply_details(const Image &input, const NoiseReduction &noise, const Sharpening &sharp,
                    const std::function<bool()> &cancel) {
    processing_threads();
    const bool patch = noise.enabled && noise.method == NoiseMethod::Patch &&
                       (noise.luminance > 0 || noise.chroma > 0 || noise.coarse > 0);
    Image output = patch ? patch_denoise(input,noise,cancel) : input;
    if (!patch && noise.enabled && (noise.luminance > 0 || noise.chroma > 0)) {
        // Reuse OpenCV's bilateral filter on signed perceptual opponent values.
        // Halo tiles make cancellation bounded without introducing tile seams.
        const int radius = (noise.method == NoiseMethod::Wavelet) ? 3 : noise.radius;
        const float sigma =
            (0.02f + 0.4f * std::max(noise.luminance, noise.chroma)) * std::exp2(3 * (0.5f - noise.detail));
        for (int y0 = 0; y0 < input.height; y0 += 128) {
            check_cancelled(cancel);
            const int y1 = std::min(input.height, y0 + 128);
            const int top = std::max(0, y0 - radius), bottom = std::min(input.height, y1 + radius);
            cv::Mat opponent(bottom - top, input.width, CV_32FC3);
            for (int y = top; y < bottom; ++y) {
                auto *row = opponent.ptr<cv::Vec3f>(y - top);
                for (int x = 0; x < input.width; ++x) {
                    const auto &p = input.pixels[std::size_t(y) * input.width + x];
                    const float l = luminance(p), denominator = std::abs(l) + 0.05f;
                    row[x] = {std::asinh(l / gray), (p[0] - l) / denominator, (p[2] - l) / denominator};
                }
            }
            cv::Mat filtered;
            if ((noise.method == NoiseMethod::Wavelet)) {
                // Two undecimated hat-wavelet bands. The wide kernel is the first
                // smoothing kernel convolved with its spacing-two version.
                const cv::Mat fineKernel = (cv::Mat_<float>(1, 3) << .25f, .5f, .25f);
                const cv::Mat coarseKernel = (cv::Mat_<float>(1, 7) << 1, 2, 3, 4, 3, 2, 1) / 16.f;
                cv::Mat fine, coarse;
                cv::sepFilter2D(opponent, fine, -1, fineKernel, fineKernel, {-1, -1}, 0,
                                cv::BORDER_REFLECT_101);
                cv::sepFilter2D(opponent, coarse, -1, coarseKernel, coarseKernel, {-1, -1}, 0,
                                cv::BORDER_REFLECT_101);
                const float threshold = .10f * std::exp2(4.f * (.5f - noise.detail));
                const float colorThreshold = .10f * std::exp2(4.f * (.5f - noise.chroma_detail));
                const auto suppress = [](cv::Vec3f band, float t, float colorT) {
                    const float t2 = t * t;
                    const float l = t2 / (t2 + band[0] * band[0]);
                    const float ct2 = colorT * colorT;
                    const float c = ct2 / (ct2 + .5f * (band[1] * band[1] + band[2] * band[2]));
                    return cv::Vec3f(l * band[0], c * band[1], c * band[2]);
                };
                filtered.create(opponent.size(), CV_32FC3);
                for (int y = y0; y < y1; ++y) {
                    const auto *src = opponent.ptr<cv::Vec3f>(y - top), *f = fine.ptr<cv::Vec3f>(y - top);
                    const auto *b = coarse.ptr<cv::Vec3f>(y - top);
                    auto *dst = filtered.ptr<cv::Vec3f>(y - top);
                    for (int x = 0; x < input.width; ++x) {
                        const float l = luminance(input.pixels[size_t(y) * input.width + x]);
                        // Convert the luminance-domain tolerance into normalized opponent units.
                        const float ct =
                            colorThreshold * std::sqrt(l * l + gray * gray) / (std::abs(l) + .05f);
                        dst[x] = src[x] - suppress(src[x] - f[x], threshold, ct) -
                                 noise.coarse * suppress(f[x] - b[x], .5f * threshold, .5f * ct);
                    }
                }
            } else {
                cv::bilateralFilter(opponent, filtered, 2 * radius + 1, sigma, radius,
                                    cv::BORDER_REFLECT_101 | cv::BORDER_ISOLATED);
            }
            for (int y = y0; y < y1; ++y) {
                const auto *a = opponent.ptr<cv::Vec3f>(y - top), *b = filtered.ptr<cv::Vec3f>(y - top);
                for (int x = 0; x < input.width; ++x) {
                    const float l = gray * std::sinh(std::lerp(a[x][0], b[x][0], noise.luminance));
                    const float r = l + std::lerp(a[x][1], b[x][1], noise.chroma) * (std::abs(l) + 0.05f);
                    const float blue = l + std::lerp(a[x][2], b[x][2], noise.chroma) * (std::abs(l) + 0.05f);
                    output.pixels[std::size_t(y) * input.width + x] = {
                        r, (l - 0.2627f * r - 0.0593f * blue) / 0.6780f, blue};
                }
            }
        }
    }
    if (noise.enabled && noise.blotches > 0)
        reduce_color_blotches(output, noise, cancel);
    if (sharp.enabled && (sharp.amount != 0 || sharp.clarity != 0)) {
        check_cancelled(cancel);
        cv::Mat luma(input.height, input.width, CV_32F), blurred, broad;
        for (int y = 0; y < input.height; ++y) {
            auto *row = luma.ptr<float>(y);
            for (int x = 0; x < input.width; ++x)
                row[x] = luminance(output.pixels[std::size_t(y) * input.width + x]);
        }
        if (sharp.amount != 0)
            cv::GaussianBlur(luma, blurred, {}, sharp.radius, 0, cv::BORDER_REFLECT_101);
        check_cancelled(cancel);
        if (sharp.clarity != 0)
            cv::GaussianBlur(luma, broad, {}, 16, 0, cv::BORDER_REFLECT_101);
        for (int y = 0; y < input.height; ++y) {
            check_cancelled(cancel);
            const auto *l = luma.ptr<float>(y);
            for (int x = 0; x < input.width; ++x) {
                float delta = 0;
                if (sharp.amount != 0) {
                    const float d = l[x] - blurred.ptr<float>(y)[x];
                    delta = sharp.amount * d * (std::abs(d) / (std::abs(d) + sharp.threshold + 1e-8f));
                    if (sharp.halo_limit > 0) {
                        float low = l[x], high = l[x];
                        for (int dy = -1; dy <= 1; ++dy) {
                            const auto *row = luma.ptr<float>(std::clamp(y + dy, 0, input.height - 1));
                            for (int dx = -1; dx <= 1; ++dx) {
                                const float v = row[std::clamp(x + dx, 0, input.width - 1)];
                                low = std::min(low, v);
                                high = std::max(high, v);
                            }
                        }
                        delta =
                            std::lerp(delta, std::clamp(delta, low - l[x], high - l[x]), sharp.halo_limit);
                    }
                }
                if (sharp.clarity != 0)
                    delta += sharp.clarity * (l[x] - broad.ptr<float>(y)[x]);
                for (auto &c : output.pixels[std::size_t(y) * input.width + x])
                    c += delta;
            }
        }
    }
    check_cancelled(cancel);
    statistics(output);
    return output;
}
Image apply_geometry(const Image &input, const Geometry &g, int flip, const std::function<bool()> &cancel) {
    processing_threads();
    const auto size = oriented_size(input.width, input.height, flip);
    cv::Mat image = view_mat(input), transformed;
    if (flip) {
        cv::Mat oriented(size.height, size.width, CV_32FC3);
        for (int y = 0; y < size.height; ++y) {
            check_cancelled(cancel);
            auto *row = oriented.ptr<Rgb>(y);
            for (int x = 0; x < size.width; ++x) {
                const auto p = display_to_sensor({x + 0.5, y + 0.5}, input.width, input.height, flip);
                row[x] = input.pixels[std::size_t(p.y) * input.width + int(p.x)];
            }
        }
        image = oriented;
    }
    if (g.quarter_turns) {
        const int mode = g.quarter_turns == 1   ? cv::ROTATE_90_CLOCKWISE
                         : g.quarter_turns == 2 ? cv::ROTATE_180
                                                : cv::ROTATE_90_COUNTERCLOCKWISE;
        cv::rotate(image, transformed, mode);
        image = transformed;
    }
    if (g.flip_horizontal || g.flip_vertical) {
        cv::Mat flipped;
        cv::flip(image, flipped, g.flip_horizontal && g.flip_vertical ? -1 : g.flip_horizontal ? 1 : 0);
        image = flipped;
    }
    if (g.straighten != 0) {
        check_cancelled(cancel);
        const double angle = g.straighten * std::numbers::pi / 180;
        double scale = 1;
        if (g.fill)
            scale = std::max(
                std::abs(std::cos(angle)) + double(image.rows) / image.cols * std::abs(std::sin(angle)),
                std::abs(std::cos(angle)) + double(image.cols) / image.rows * std::abs(std::sin(angle)));
        const auto matrix =
            cv::getRotationMatrix2D({(image.cols - 1) * 0.5f, (image.rows - 1) * 0.5f}, g.straighten, scale);
        cv::Mat rotated;
        cv::warpAffine(image, rotated, matrix, image.size(), cv::INTER_CUBIC, cv::BORDER_CONSTANT);
        image = rotated;
    }
    const int x0 = std::clamp(int(std::floor(g.left * image.cols)), 0, image.cols - 1);
    const int y0 = std::clamp(int(std::floor(g.top * image.rows)), 0, image.rows - 1);
    const int x1 = std::clamp(int(std::ceil(g.right * image.cols)), x0 + 1, image.cols);
    const int y1 = std::clamp(int(std::ceil(g.bottom * image.rows)), y0 + 1, image.rows);
    check_cancelled(cancel);
    return from_mat(image(cv::Rect(x0, y0, x1 - x0, y1 - y0)));
}
ScopePlane::ScopePlane() {
    for (auto &channel : waveform)
        channel.resize(bins * columns);
}
std::shared_ptr<Scopes> calculate_scopes(const Image &image, int flip, const std::function<bool()> &cancel,
                                         const std::function<bool(int, int)> &include, bool sdr_rolloff,
                                         const std::function<Rgb(size_t)> &sample) {
    auto result = std::make_shared<Scopes>();
    result->minimum = std::numeric_limits<float>::infinity();
    result->maximum = -std::numeric_limits<float>::infinity();
    const auto size = oriented_size(image.width, image.height, flip);
    const int dx = std::max(1, (size.width + 511) / 512), dy = std::max(1, (size.height + 511) / 512);
    const auto srgb = [](float v) {
        v = std::clamp(v, 0.0f, 1.0f);
        return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1 / 2.4f) - 0.055f;
    };
    for (int y = 0; y < size.height; y += dy) {
        check_cancelled(cancel);
        for (int x = 0; x < size.width; x += dx) {
            const auto p = display_to_sensor({x + 0.5, y + 0.5}, image.width, image.height, flip);
            if (include && !include(int(p.x), int(p.y)))
                continue;
            const auto index = std::size_t(p.y) * image.width + int(p.x);
            const auto v = sample ? sample(index) : image.pixels[index];
            auto display = output_highlights(rec2020_to_srgb(v), sdr_rolloff ? 1.f : 0.f, false);
            for (int c = 0; c < 3; ++c) {
                result->minimum = std::min(result->minimum, v[c]);
                result->maximum = std::max(result->maximum, v[c]);
                result->negative_samples += v[c] < 0;
                result->above_white_samples += v[c] > 1;
                display[c] = srgb(display[c]);
            }
            const std::array<float, 4> hdr{v[0], v[1], v[2], luminance(v)};
            const std::array<float, 4> sdr{display[0], display[1], display[2],
                                           0.2126f * display[0] + 0.7152f * display[1] +
                                               0.0722f * display[2]};
            const int column = std::clamp(x * ScopePlane::columns / size.width, 0, ScopePlane::columns - 1);
            for (int c = 0; c < 4; ++c) {
                const int hb = int(std::lround(
                    std::clamp((std::log2(std::max(hdr[c], 1.0f / 1024)) + 10) / 16, 0.0f, 1.0f) * 255));
                const int sb = int(std::lround(std::clamp(sdr[c], 0.0f, 1.0f) * 255));
                ++result->hdr.histogram[c][hb];
                ++result->sdr.histogram[c][sb];
                ++result->hdr.waveform[c][(255 - hb) * 256 + column];
                ++result->sdr.waveform[c][(255 - sb) * 256 + column];
            }
            ++result->samples;
        }
    }
    if (!result->samples)
        result->minimum = result->maximum = 0;
    return result;
}
void validate_adjustments(const Grade &g, const WhiteBalance &wb, const NoiseReduction &n,
                          const Sharpening &s, const LensCorrection &l, const ChromaticAberration &ca,
                          const Vignette &v, const Geometry &geo) {
    if (!valid(g.exposure, -10, 10) || !valid(g.saturation, 0, 2) || !valid(g.vibrance, -1, 1) ||
        !valid(g.hue, -180, 180) || !valid(g.highlights, -1, 1) || !valid(g.shadows, -1, 1) ||
        !valid(g.whites, -1, 1) || !valid(g.blacks, -1, 1) || !valid(g.contrast, -1, 1) ||
        !valid(g.curves.range, 1, 16))
        throw std::invalid_argument("Invalid color adjustment");
    if (std::any_of(g.curves.amount.begin(), g.curves.amount.end(), [](float v) { return !valid(v, 0, 1); }))
        throw std::invalid_argument("Invalid curve strength");
    const auto validateCurve = [](const Curve &curve) {
        if (curve.size() < 2 || curve.size() > 32 || curve.front().x != 0 || curve.back().x != 1)
            throw std::invalid_argument("Curves require 2..32 ordered points, anchored at x=0 and x=1");
        float last = -1;
        for (const auto &p : curve) {
            if (!valid(p.x, 0, 1) || !valid(p.y, 0, 1) || p.x - last < 0.001f)
                throw std::invalid_argument("Invalid or overlapping curve points");
            last = p.x;
        }
    };
    for (const auto &curve : g.curves.channels)
        validateCurve(curve);
    for (int i = 0; i < SelectiveCount; ++i) {
        const auto &adjustment = g.curves.selective[i];
        validateCurve(adjustment.points);
        if (!valid(adjustment.amount, 0, 1) ||
            (hue_input(i) && adjustment.points.front().y != adjustment.points.back().y))
            throw std::invalid_argument("Invalid selective curve strength or hue seam");
    }
    if (!valid(wb.temperature, -2, 2) || !valid(wb.tint, -2, 2) ||
        (wb.kelvin != 0 && !valid(wb.kelvin, 2000, 25000)) || !valid(wb.tint_shift, -150, 150) ||
        std::any_of(wb.neutral_gains.begin(), wb.neutral_gains.end(),
                    [](float x) { return !valid(x, 0.02f, 50); }))
        throw std::invalid_argument("Invalid white balance");
    if ((n.method != NoiseMethod::Bilateral && n.method != NoiseMethod::Wavelet && n.method != NoiseMethod::Patch) ||
        !valid(n.luminance, 0, 1) || !valid(n.chroma, 0, 1) || !valid(n.detail, 0, 1) || n.radius < 1 ||
        n.radius > 5 || !valid(s.amount, 0, 3) || !valid(s.radius, 0.3f, 5) || !valid(s.threshold, 0, 0.1f) ||
        !valid(s.clarity, -1, 1) || !valid(n.coarse, 0, 1) || !valid(n.chroma_detail, 0, 1) || !valid(n.blotches, 0, 1) || !valid(s.halo_limit, 0, 1))
        throw std::invalid_argument("Invalid noise reduction or sharpening");
    if ((l.source != "auto" && l.source != "embedded" && l.source != "profiles" && l.source != "manual") ||
        l.profile.size() > 1024 || !valid(l.vignetting_strength, 0, 1) ||
        !valid(l.manual_distortion, -0.3f, 0.3f) || !valid(l.scale, 0.5f, 2) ||
        !valid(l.crop_factor, 0, 10) || !valid(l.focal, 0, 2000) || !valid(l.aperture, 0, 128) ||
        !valid(l.distance, 0.01f, 10000) || !valid(ca.red_scale, 0.98f, 1.02f) ||
        !valid(ca.blue_scale, 0.98f, 1.02f))
        throw std::invalid_argument("Invalid lens or chromatic aberration correction");
    if (!valid(v.amount, -3, 3) || !valid(v.midpoint, 0, 1.2f))
        throw std::invalid_argument("Invalid vignette");
    if (geo.quarter_turns < 0 || geo.quarter_turns > 3 || !valid(geo.straighten, -45, 45) ||
        !valid(geo.left, 0, 1) || !valid(geo.top, 0, 1) || !valid(geo.right, 0, 1) ||
        !valid(geo.bottom, 0, 1) || geo.right - geo.left < 0.001f || geo.bottom - geo.top < 0.001f)
        throw std::invalid_argument("Invalid crop or rotation");
}
}

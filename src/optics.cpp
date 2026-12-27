// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "rawdev/coordinates.hpp"
#include "rawdev/editor.hpp"
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <lensfun.h>
#include <mutex>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <sstream>
#include "platform/engine_files.hpp"

namespace rawdev {
namespace {
std::string text(const char *s) {
    return s ? s : "";
}
std::string utf8(const std::filesystem::path &path) {
    const auto s = path.u8string();
    return {s.begin(), s.end()};
}
std::string identifier(const lfLens *lens) {
    return text(lens->Maker) + " | " + text(lens->Model) + " | " + std::to_string(lens->CropFactor);
}
std::string label(const lfLens *lens) {
    std::ostringstream out;
    out << text(lf_mlstr_get(lens->Maker)) << " · " << text(lf_mlstr_get(lens->Model)) << " ("
        << lens->CropFactor << "×)";
    return out.str();
}
struct Database {
    lfDatabase data;
    lfLens manual;
    std::mutex mutex;
    std::vector<const lfLens *> lenses;
    bool loaded{};
    Database() {
        const auto path = lens_database_directory();
        loaded = path.empty() ? data.Load() == LF_NO_ERROR : data.LoadDirectory(utf8(path).c_str());
        if (loaded)
            for (auto p = data.GetLenses(); p && *p; ++p)
                lenses.push_back(*p);
        manual.SetMaker("RawProcessing");
        manual.SetModel("Manual correction");
        manual.Type = LF_RECTILINEAR;
        manual.CropFactor = 1;
        manual.AspectRatio = 1.5;
    }
};
Database &database() {
    static Database value;
    return value;
}
struct Selection {
    const lfLens *lens{};
    float crop{1}, focal{35}, aperture{5.6f};
    bool focal_known{};
    std::string reason;
};
Selection select(const LensCorrection &settings, const RawFrame &frame) {
    auto &db = database();
    std::lock_guard lock(db.mutex); // Lensfun searches update their Score fields.
    Selection s;
    const float focal = settings.focal > 0 ? settings.focal : frame.metadata.value("focal_length_mm", 0.0f);
    s.focal_known = std::isfinite(focal) && focal > 0;
    if (s.focal_known)
        s.focal = focal;
    const float aperture = settings.aperture > 0 ? settings.aperture : frame.metadata.value("aperture", 0.0f);
    if (std::isfinite(aperture) && aperture > 0)
        s.aperture = aperture;
    const auto make = frame.metadata.value("camera_make", std::string());
    const auto model = frame.metadata.value("camera_model", std::string());
    const auto cameras = db.loaded ? db.data.FindCameras(make.c_str(), model.c_str()) : nullptr;
    const lfCamera *camera = cameras ? cameras[0] : nullptr;
    if (settings.crop_factor > 0)
        s.crop = settings.crop_factor;
    else if (camera && camera->CropFactor > 0)
        s.crop = camera->CropFactor;
    else {
        const auto eq = frame.metadata.value("focal_length_35mm", 0.0f);
        if (s.focal_known && eq > 0)
            s.crop = std::clamp(eq / s.focal, 0.5f, 10.0f);
    }
    if (!db.loaded)
        s.reason = "Lens profile database unavailable; manual correction is available.";
    else if (settings.profile == "none")
        s.reason = "Manual correction selected.";
    else if (settings.profile != "auto") {
        for (const auto *lens : db.lenses)
            if (identifier(lens) == settings.profile) {
                s.lens = lens;
                break;
            }
        if (!s.lens) {
            lf_free((void *)cameras);
            throw std::invalid_argument("The selected lens profile is not installed");
        }
    } else {
        const auto lens_model = frame.metadata.value("lens_model", std::string());
        const auto lens_make = frame.metadata.value("lens_make", std::string());
        if (lens_model.empty())
            s.reason = "RAW has no lens name; choose a profile or use manual correction.";
        else {
            const auto found = db.data.FindLenses(camera, lens_make.empty() ? nullptr : lens_make.c_str(),
                                                  lens_model.c_str(), 0);
            if (found && found[0]) {
                const bool ambiguous =
                    found[1] && found[0]->Score == found[1]->Score &&
                    text(lf_mlstr_get(found[0]->Model)) != text(lf_mlstr_get(found[1]->Model));
                if (!ambiguous)
                    s.lens = found[0];
                else
                    s.reason = "Several lens profiles match; choose one explicitly.";
            } else
                s.reason = "No matching lens profile; manual correction is available.";
            lf_free((void *)found);
        }
    }
    lf_free((void *)cameras);
    return s;
}
struct CalibrationChoice {
    Selection profile;
    EmbeddedGeometry geometry;
    bool embedded_d{}, embedded_v{}, embedded_ca{}, profile_d{}, profile_v{}, profile_ca{};
};
CalibrationChoice calibration(const LensCorrection &l, const RawFrame &frame) {
    CalibrationChoice c;
    c.geometry = embedded_geometry(
        frame.embedded_lens, frame.width / sampling_scale(frame), frame.height / sampling_scale(frame),
        frame.metadata.value("left_margin", 0), frame.metadata.value("top_margin", 0));
    if (l.source == "auto" || l.source == "embedded") {
        c.embedded_d = c.geometry.valid && frame.embedded_lens.distortion.valid();
        c.embedded_v = c.geometry.valid && frame.embedded_lens.transmission.valid();
        c.embedded_ca =
            c.geometry.valid && frame.embedded_lens.red.valid() && frame.embedded_lens.blue.valid();
    }
    if (l.source == "profiles" || (l.source == "auto" && !(c.embedded_d && c.embedded_v && c.embedded_ca))) {
        c.profile = select(l, frame);
        if (c.profile.lens && c.profile.focal_known) {
            lfLensCalibDistortion d{};
            lfLensCalibVignetting v{};
            lfLensCalibTCA ca{};
            c.profile_d = !c.embedded_d && c.profile.lens->InterpolateDistortion(c.profile.focal, d);
            c.profile_v = !c.embedded_v && c.profile.lens->InterpolateVignetting(
                                               c.profile.focal, c.profile.aperture, l.distance, v);
            c.profile_ca = !c.embedded_ca && c.profile.lens->InterpolateTCA(c.profile.focal, ca);
        }
    }
    return c;
}
cv::Mat camera_matrix(const RawFrame &frame) {
    cv::Mat matrix(3, 3, CV_64F);
    for (int c = 0; c < 3; ++c) {
        Rgb unit{};
        unit[c] = 1;
        const auto working = srgb_to_rec2020(transform(frame.camera_to_srgb, unit));
        for (int r = 0; r < 3; ++r)
            matrix.at<double>(r, c) = working[r];
    }
    return matrix;
}
}
std::vector<LensProfile> lens_profiles() {
    auto &db = database();
    std::vector<LensProfile> result;
    for (const auto *lens : db.lenses)
        result.push_back({identifier(lens), label(lens), lens->CalibDistortion && lens->CalibDistortion[0],
                          lens->CalibVignetting && lens->CalibVignetting[0],
                          lens->CalibTCA && lens->CalibTCA[0]});
    std::sort(result.begin(), result.end(), [](const auto &a, const auto &b) { return a.label < b.label; });
    result.erase(
        std::unique(result.begin(), result.end(), [](const auto &a, const auto &b) { return a.id == b.id; }),
        result.end());
    return result;
}
LensStatus lens_status(const LensCorrection &l, const ChromaticAberration &, const RawFrame &frame) {
    const auto c = calibration(l, frame);
    LensStatus result;
    if (c.profile.lens)
        result.profile_id = identifier(c.profile.lens);
    result.distortion = c.embedded_d || c.profile_d;
    result.vignetting = c.embedded_v || c.profile_v;
    result.ca = c.embedded_ca || c.profile_ca;
    const auto source = [](bool embedded, bool profile) {
        return embedded ? "Embedded RAW" : profile ? "Lensfun profile" : "Unavailable";
    };
    result.distortion_source = source(c.embedded_d, c.profile_d);
    result.vignetting_source = source(c.embedded_v, c.profile_v);
    result.ca_source = source(c.embedded_ca, c.profile_ca);
    std::ostringstream description;
    description << std::setprecision(4) << frame.metadata.value("lens_model", frame.embedded_lens.lens);
    const auto focal = frame.metadata.value("focal_length_mm", frame.embedded_lens.focal);
    const auto aperture = frame.metadata.value("aperture", frame.embedded_lens.aperture);
    if (focal > 0)
        description << "\nCapture: " << focal << " mm";
    if (aperture > 0)
        description << " · f/" << aperture;
    description << "\nDistortion: " << result.distortion_source
                << "\nVignetting: " << result.vignetting_source << "\nLateral CA: " << result.ca_source;
    if (c.profile.lens)
        description << "\nFallback: " << label(c.profile.lens);
    if (l.source == "manual")
        description << "\nManual correction selected.";
    else if (!result.distortion && !result.vignetting && !result.ca)
        description << "\n" << (!c.profile.reason.empty() ? c.profile.reason : c.geometry.reason);
    result.description = description.str();
    return result;
}
namespace {
// OpenCV's cubic remap samples at 1/32-pixel precision. Neighboring output pixels usually
// advance one source pixel horizontally. Store the two small deviations in one byte;
// an escape retains the exact OpenCV coordinate for unusually large steps.
struct PackedRemap {
    static constexpr uint8_t outside = 254, escape = 255;
    static constexpr int unit = cv::INTER_TAB_SIZE;
    std::vector<uint8_t> steps;
    std::vector<cv::Vec2i> absolute;

    bool pack(const cv::Mat &xy, bool embedded, int width, int height) {
        cv::Mat whole, fraction;
        cv::convertMaps(xy, {}, whole, fraction, CV_16SC2);
        steps.resize(xy.total());
        int last_x = 0, last_y = 0;
        for (int y = 0; y < xy.rows; ++y) {
            const auto *pixels = xy.ptr<cv::Vec2f>(y);
            const auto *base = whole.ptr<cv::Vec2s>(y);
            const auto *frac = fraction.ptr<uint16_t>(y);
            auto *row = steps.data() + size_t(y) * xy.cols;
            for (int x = 0; x < xy.cols; ++x) {
                const auto p = pixels[x];
                if (embedded && (p[0] < -.001f || p[1] < -.001f || p[0] > width - 1 + .001f ||
                                 p[1] > height - 1 + .001f)) {
                    row[x] = outside;
                    continue;
                }
                const int sx = base[x][0] * unit + frac[x] % unit;
                const int sy = base[x][1] * unit + frac[x] / unit;
                const int dx = sx - (last_x + unit), dy = sy - last_y;
                if (std::abs(dx) <= 7 && std::abs(dy) <= 7) {
                    row[x] = uint8_t(((dy + 7) << 4) | (dx + 7));
                } else {
                    if (absolute.size() >= std::max<size_t>(64, steps.size() / 32))
                        return false;
                    row[x] = escape;
                    absolute.emplace_back(sx, sy);
                }
                last_x = sx;
                last_y = sy;
            }
        }
        return true;
    }

    void sample(const cv::Mat &plane, cv::Mat &result, int rows, bool embedded) const {
        cv::Mat whole(rows, plane.cols, CV_16SC2), fraction(rows, plane.cols, CV_16UC1);
        auto *base = whole.ptr<cv::Vec2s>();
        auto *frac = fraction.ptr<uint16_t>();
        int sx = 0, sy = 0;
        size_t next = 0;
        for (size_t i = 0; i < steps.size(); ++i) {
            const auto code = steps[i];
            if (code == outside) {
                base[i] = {0, 0};
                frac[i] = 0;
                continue;
            }
            if (code == escape) {
                const auto p = absolute[next++];
                sx = p[0];
                sy = p[1];
            } else {
                sx += unit + (code & 15) - 7;
                sy += (code >> 4) - 7;
            }
            base[i] = {short(sx >> cv::INTER_BITS), short(sy >> cv::INTER_BITS)};
            frac[i] = uint16_t((sy & (unit - 1)) * unit + (sx & (unit - 1)));
        }
        cv::remap(plane, result, whole, fraction, cv::INTER_CUBIC,
                  embedded ? cv::BORDER_REPLICATE : cv::BORDER_CONSTANT);
        if (embedded) {
            auto *values = result.ptr<float>();
            for (size_t i = 0; i < steps.size(); ++i)
                if (steps[i] == outside)
                    values[i] = 0;
        }
    }
};
}
struct OpticalMap::Impl {
    std::vector<PackedRemap> remap;
    bool tried_remap{};
    CalibrationChoice choice;
    EmbeddedLens embedded_lens;
    std::unique_ptr<lfModifier> modifier;
    int width{}, height{}, active{};
    int sampling{1};
    bool embedded_d{}, embedded_v{}, embedded_ca{}, embedded{}, coordinates{}, subpixels{},
        profile_coordinates{};
    float scale{1};
    Impl(const LensCorrection &l, const ChromaticAberration &ca, const RawFrame &frame,
         const std::function<bool()> &cancel)
        : embedded_lens(frame.embedded_lens), width(frame.width), height(frame.height) {
        sampling = sampling_scale(frame);
        if (!l.enabled && !ca.enabled) {
            modifier =
                std::make_unique<lfModifier>(&database().manual, 1.f, width / sampling, height / sampling);
            return;
        }
        choice = calibration(l, frame);
        const auto &chosen = choice.profile;
        embedded_d = l.enabled && l.distortion && choice.embedded_d;
        const bool correct_shading = l.enabled && l.vignetting && l.vignetting_strength > 0;
        embedded_v = correct_shading && choice.embedded_v;
        embedded_ca = ca.enabled && ca.profile && choice.embedded_ca;
        // The slider changes only gain. Preserve the existing coordinate path even at zero gain correction.
        embedded = embedded_d || (l.enabled && l.vignetting && choice.embedded_v) || embedded_ca;
        const auto *lens = chosen.lens ? chosen.lens : &database().manual;
        modifier = std::make_unique<lfModifier>(lens, chosen.crop, width / sampling, height / sampling);
        int flags = 0;
        if (chosen.lens && chosen.focal_known) {
            if (l.enabled && l.distortion && choice.profile_d)
                flags |= LF_MODIFY_DISTORTION;
            if (correct_shading && choice.profile_v)
                flags |= LF_MODIFY_VIGNETTING;
            if (ca.enabled && ca.profile && choice.profile_ca)
                flags |= LF_MODIFY_TCA;
        }
        active = modifier->Initialize(lens, LF_PF_F32, chosen.focal, chosen.aperture, l.distance, 1,
                                      LF_RECTILINEAR, flags, false);
        coordinates = (active & (LF_MODIFY_DISTORTION | LF_MODIFY_TCA)) != 0;
        subpixels = (active & LF_MODIFY_TCA) != 0;
        if (l.enabled && l.manual_distortion != 0) {
            lfLensCalibDistortion manual{};
            manual.Model = LF_DIST_MODEL_POLY3;
            manual.Focal = chosen.focal;
            manual.Terms[0] = l.manual_distortion;
            coordinates |= modifier->AddCoordCallbackDistortion(manual);
        }
        if (ca.enabled && (ca.red_scale != 1 || ca.blue_scale != 1)) {
            lfLensCalibTCA manual{};
            manual.Model = LF_TCA_MODEL_LINEAR;
            manual.Focal = chosen.focal;
            manual.Terms[0] = ca.red_scale;
            manual.Terms[1] = ca.blue_scale;
            subpixels |= modifier->AddSubpixelCallbackTCA(manual);
            coordinates |= subpixels;
        }
        profile_coordinates = coordinates;
        coordinates |= embedded_d || embedded_ca;
        subpixels |= embedded_ca;
        // Compose coordinate transforms before the one image resampling operation.
        // With no fallback/manual warp this is the OFX sensor-space map exactly.
        scale = l.enabled ? l.scale : 1;
        if (embedded && l.auto_scale && coordinates) {
            const auto fits = [&](float candidate) {
                for (int i = 0; i <= 128; ++i)
                    for (int edge = 0; edge < 4; ++edge) {
                        const float f = float(i) / 128;
                        const float x = edge < 2 ? f * (width - 1) : float(edge == 2 ? 0 : width - 1);
                        const float y = edge < 2 ? float(edge == 0 ? 0 : height - 1) : f * (height - 1);
                        const auto point = embedded_coordinates(x, y, candidate);
                        for (int c = 0; c < 3; ++c)
                            if (point[c * 2] < 0 || point[c * 2 + 1] < 0 || point[c * 2] > width - 1 ||
                                point[c * 2 + 1] > height - 1)
                                return false;
                    }
                return true;
            };
            if (!fits(1)) {
                float lo = 1, hi = 1.05f;
                while (hi < 4 && !fits(hi))
                    hi *= 1.2f;
                if (fits(hi)) {
                    for (int i = 0; i < 18; ++i) {
                        check_cancelled(cancel);
                        const float middle = (lo + hi) * .5f;
                        if (fits(middle))
                            hi = middle;
                        else
                            lo = middle;
                    }
                    scale *= hi + 1e-5f;
                }
            }
        } else if (!embedded && l.auto_scale && coordinates) {
            const float automatic = modifier->GetAutoScale(false);
            if (std::isfinite(automatic) && automatic > 0)
                scale *= automatic;
            if (subpixels)
                scale *= std::max({1.0f, ca.red_scale, ca.blue_scale}) * 1.002f;
        }
        if (scale != 1) {
            if (!embedded)
                modifier->AddCoordCallbackScale(scale);
            coordinates = true;
        }
    }
    std::array<float, 6> embedded_coordinates(float x, float y, float scaling) const {
        x /= sampling;
        y /= sampling;
        const auto &g = choice.geometry;
        const float dx = (x - g.center_x) / scaling, dy = (y - g.center_y) / scaling;
        const float qx = g.center_x + dx, qy = g.center_y + dy;
        std::array<float, 6> mapped{qx, qy, qx, qy, qx, qy};
        if (profile_coordinates)
            modifier->ApplySubpixelGeometryDistortion(qx, qy, 1, 1, mapped.data());
        const float radius = std::hypot(dx, dy) / g.half_diagonal;
        const float d = embedded_d ? embedded_lens.distortion.at(radius) : 1;
        const float factors[]{d * (embedded_ca ? embedded_lens.red.at(radius) : 1), d,
                              d * (embedded_ca ? embedded_lens.blue.at(radius) : 1)};
        for (int ch = 0; ch < 3; ++ch) {
            mapped[ch * 2] = g.center_x + (mapped[ch * 2] - g.center_x) * factors[ch];
            mapped[ch * 2 + 1] = g.center_y + (mapped[ch * 2 + 1] - g.center_y) * factors[ch];
        }
        for (auto &v : mapped)
            v *= sampling;
        return mapped;
    }
    std::array<float, 6> map(float x, float y) const {
        if (embedded)
            return embedded_coordinates(x, y, scale);
        std::array<float, 6> result{x, y, x, y, x, y};
        if (coordinates) {
            for (int c = 0; c < 3; ++c) {
                result[2 * c] = x / sampling;
                result[2 * c + 1] = y / sampling;
            }
            modifier->ApplySubpixelGeometryDistortion(x / sampling, y / sampling, 1, 1, result.data());
            for (auto &v : result)
                v *= sampling;
        }
        return result;
    }
};
OpticalMap::OpticalMap(const LensCorrection &l, const ChromaticAberration &ca, const RawFrame &frame,
                       const std::function<bool()> &cancel)
    : impl(std::make_shared<Impl>(l, ca, frame, cancel)) {}
OpticalCalibration OpticalMap::sampling_calibration(const RawFrame &frame) const {
    const auto &s = *impl;
    OpticalCalibration c;
    c.warp = s.coordinates;
    c.camera_channels = s.subpixels;
    c.replicate_border = s.embedded;
    c.profile_map = s.profile_coordinates || (s.coordinates && !s.embedded);
    c.profile_gain = (s.active & LF_MODIFY_VIGNETTING) != 0;
    c.sampling = s.sampling;
    c.scale = s.scale;
    if (s.embedded) {
        c.center_x = s.choice.geometry.center_x;
        c.center_y = s.choice.geometry.center_y;
        c.half_diagonal = s.choice.geometry.half_diagonal;
    }
    if (s.embedded_d)
        c.distortion = s.embedded_lens.distortion;
    if (s.embedded_ca) {
        c.red = s.embedded_lens.red;
        c.blue = s.embedded_lens.blue;
    }
    if (s.embedded_v)
        c.transmission = s.embedded_lens.transmission;
    if (s.subpixels) {
        const auto forward = camera_matrix(frame);
        if (std::abs(cv::determinant(forward)) < 1e-8)
            throw std::invalid_argument("Camera matrix is unavailable for CA correction");
        const cv::Mat inverse = forward.inv();
        for (int r = 0; r < 3; ++r)
            for (int k = 0; k < 3; ++k) {
                c.to_camera[r][k] = inverse.at<double>(r, k);
                c.to_working[r][k] = forward.at<double>(r, k);
            }
    }
    return c;
}
void OpticalMap::coordinate_rows(int top, int rows, std::span<float> output) const {
    const auto &s = *impl;
    if (top < 0 || rows < 1 || rows > s.height || top > s.height - rows ||
        output.size() != size_t(s.width) * rows * 6)
        throw std::invalid_argument("Invalid optical coordinate band");
    cv::parallel_for_(cv::Range(0, rows), [&](const cv::Range &range) {
        for (int r = range.start; r < range.end; ++r) {
            auto *row = output.data() + size_t(r) * s.width * 6;
            if (s.embedded || s.sampling != 1) {
                for (int x = 0; x < s.width; ++x) {
                    const auto point = s.map(float(x), float(top + r));
                    std::copy(point.begin(), point.end(), row + 6*x);
                }
            } else {
                // Match the point mapping used by masks. Lensfun 0.3.4 applies
                // different factors on its aligned SIMD path; keep the scalar short runs.
                alignas(16) float scratch[32 * 6 + 1];
                float *xy = scratch + 1;
                for (int x = 0; x < s.width; x += 32) {
                    const int n = std::min(32, s.width - x);
                    if (!s.modifier->ApplySubpixelGeometryDistortion(float(x), float(top + r), n, 1, xy))
                        for (int i = 0; i < n; ++i)
                            for (int c = 0; c < 3; ++c) {
                                xy[i*6+c*2] = float(x+i);
                                xy[i*6+c*2+1] = float(top+r);
                            }
                    std::copy_n(xy, n * 6, row + 6*x);
                }
            }
        }
    });
}
void OpticalMap::profile_gain_row(int y, std::span<Rgb> gain) const {
    const auto &state = *impl;
    const int width = state.width;
    if (gain.size() != size_t(width) || y < 0 || y >= state.height)
        throw std::invalid_argument("Invalid optical shading row");
    auto &modifier = *state.modifier;
    std::fill(gain.begin(), gain.end(), Rgb{1, 1, 1});
    if (state.sampling == 1)
        modifier.ApplyColorModification(gain.data(), 0, float(y), width, 1,
                                        LF_CR_3(RED, GREEN, BLUE),
                                        width * int(sizeof(Rgb)));
    else
        for (int phase = 0; phase < state.sampling; ++phase) {
            const int count = (width - phase + state.sampling - 1) / state.sampling;
            std::vector<Rgb> nativeGain(count, Rgb{1, 1, 1});
            modifier.ApplyColorModification(nativeGain.data(), float(phase) / state.sampling,
                                            float(y) / state.sampling, count, 1,
                                            LF_CR_3(RED, GREEN, BLUE), count * int(sizeof(Rgb)));
            for (int i = 0; i < count; ++i)
                gain[i * state.sampling + phase] = nativeGain[i];
        }
}
Coordinate OpticalMap::to_sensor(Coordinate p) const {
    if (!impl->coordinates)
        return p;
    const auto q = impl->map(float(p[0] - .5), float(p[1] - .5));
    return {double(q[2]) + .5, double(q[3]) + .5};
}
Coordinate OpticalMap::from_sensor(Coordinate target) const {
    if (!impl->coordinates)
        return target;
    auto p = target;
    for (int i = 0; i < 24; ++i) {
        const auto f = to_sensor(p), fx = to_sensor({p[0] + 1, p[1]}), fy = to_sensor({p[0], p[1] + 1});
        const double ex = f[0] - target[0], ey = f[1] - target[1];
        if (std::hypot(ex, ey) < .001)
            return p;
        const double a = fx[0] - f[0], b = fy[0] - f[0], c = fx[1] - f[1], d = fy[1] - f[1],
                     det = a * d - b * c;
        if (!std::isfinite(det) || std::abs(det) < 1e-9)
            break;
        const double dx = (d * ex - b * ey) / det, dy = (-c * ex + a * ey) / det;
        p[0] -= std::clamp(dx, -double(impl->width), double(impl->width));
        p[1] -= std::clamp(dy, -double(impl->height), double(impl->height));
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || std::abs(p[0]) > 4 * impl->width ||
            std::abs(p[1]) > 4 * impl->height)
            break;
    }
    const auto q = to_sensor(p);
    if (std::hypot(q[0] - target[0], q[1] - target[1]) < .02)
        return p;
    return {-1e9, -1e9};
}
Image correct_optics(const Image &input, const LensCorrection &l, const ChromaticAberration &ca,
                     const RawFrame &frame, const std::function<bool()> &cancel) {
    check_cancelled(cancel);
    OpticalMap mapper(l, ca, frame, cancel);
    return mapper.correct(input, frame, l.vignetting_strength, false, cancel);
}
Image OpticalMap::correct(const Image &input, const RawFrame &frame, float shading_strength, bool retain_remap,
                          const std::function<bool()> &cancel) {
    check_cancelled(cancel);
    auto &state = *impl;
    const auto &choice = state.choice;
    const bool embedded = state.embedded, embedded_v = state.embedded_v, coordinates = state.coordinates,
               subpixels = state.subpixels;
    const int active = state.active;
    const bool shading = shading_strength > 0 && ((active & LF_MODIFY_VIGNETTING) || embedded_v);
    if (!coordinates && !shading)
        return input;

    cv::Mat source(input.height, input.width, CV_32FC3, const_cast<Rgb *>(input.pixels.data()));
    cv::Mat converted, forward;
    if (subpixels) {
        // Lateral CA acts on the original camera channels, before their matrix
        // mixes them into working RGB. White-balance gains commute with remap.
        forward = camera_matrix(frame);
        if (std::abs(cv::determinant(forward)) < 1e-8)
            throw std::invalid_argument("Camera matrix is unavailable for CA correction");
        cv::transform(source, converted, forward.inv());
        source = converted;
    }
    if (shading) {
        if (!subpixels)
            source = source.clone();
        for (int first = 0; first < input.height; first += 128) {
            check_cancelled(cancel);
            cv::parallel_for_(cv::Range(first, std::min(first + 128, input.height)), [&](const cv::Range &rows) {
                std::vector<Rgb> gain(input.width, Rgb{1, 1, 1});
                for (int y = rows.start; y < rows.end; ++y) {
                    if (active & LF_MODIFY_VIGNETTING)
                        profile_gain_row(y, gain);
                    auto *row = source.ptr<cv::Vec3f>(y);
                    // Lensfun's color helper floors negatives. Apply its positive gain
                    // map ourselves so signed working data is retained.
                    for (int x = 0; x < input.width; ++x) {
                        float embedded_gain = 1;
                        if (embedded_v) {
                            const float radius = std::hypot(float(x) / state.sampling - choice.geometry.center_x,
                                                            float(y) / state.sampling - choice.geometry.center_y) /
                                                 choice.geometry.half_diagonal;
                            embedded_gain = 1 / frame.embedded_lens.transmission.at(radius);
                        }
                        const auto &g = gain[x];
                        if (shading_strength < 1 && g[0] == g[1] && g[0] == g[2]) {
                            row[x] *= std::pow(g[0] * embedded_gain, shading_strength);
                        } else {
                            for (int c = 0; c < 3; ++c) {
                                const float full = g[c] * embedded_gain;
                                row[x][c] *= shading_strength == 1 ? full : std::pow(full, shading_strength);
                            }
                        }
                    }
                }
            }, 8);
        }
    }
    Image output(input.width, input.height);
    if (!coordinates)
        source.copyTo(cv::Mat(output.height, output.width, CV_32FC3, output.pixels.data()));
    else {
        std::vector<cv::Mat> planes;
        cv::split(source, planes);
        // Keep at most one geometry per session. Larger pixel-shift canvases stream normally.
        const bool attempt = retain_remap && !state.tried_remap &&
                             size_t(input.width) * input.height * 3 <= 96 * 1024 * 1024;
        bool collecting = attempt;
        std::vector<PackedRemap> pending;
        for (int y = 0; y < input.height; y += 64) {
            check_cancelled(cancel);
            const int rows = std::min(64, input.height - y);
            std::vector<cv::Mat> remapped(3);
            if (!state.remap.empty()) {
                for (int c = 0; c < 3; ++c)
                    state.remap[size_t(y / 64) * 3 + c].sample(planes[c], remapped[c], rows, embedded);
            } else {
                std::vector<float> coords(std::size_t(input.width) * rows * 6);
                coordinate_rows(y, rows, coords);
                const auto *map = coords.data();
                for (int c = 0; c < 3; ++c) {
                    cv::Mat xy(rows, input.width, CV_32FC2);
                    for (int r = 0; r < rows; ++r) {
                        auto *row = xy.ptr<cv::Vec2f>(r);
                        for (int x = 0; x < input.width; ++x) {
                            const auto i = (std::size_t(r) * input.width + x) * 6 + 2 * c;
                            if (!std::isfinite(map[i]) || !std::isfinite(map[i + 1]))
                                throw std::runtime_error("Lens correction produced invalid coordinates");
                            row[x] = {map[i], map[i + 1]};
                        }
                    }
                    if (collecting && !pending.emplace_back().pack(xy, embedded, input.width, input.height)) {
                        pending.clear();
                        collecting = false;
                    }
                    cv::remap(planes[c], remapped[c], xy, cv::Mat(), cv::INTER_CUBIC,
                              embedded ? cv::BORDER_REPLICATE : cv::BORDER_CONSTANT);
                    if (embedded)
                        for (int r = 0; r < rows; ++r)
                            for (int x = 0; x < input.width; ++x) {
                                const auto point = xy.at<cv::Vec2f>(r, x);
                                if (point[0] < -.001f || point[1] < -.001f ||
                                    point[0] > input.width - 1 + .001f || point[1] > input.height - 1 + .001f)
                                    remapped[c].at<float>(r, x) = 0;
                            }
                }
            }
            cv::Mat merged;
            cv::merge(remapped, merged);
            if (subpixels)
                cv::transform(merged, merged, forward);
            merged.copyTo(
                cv::Mat(rows, input.width, CV_32FC3, output.pixels.data() + std::size_t(y) * input.width));
        }
        check_cancelled(cancel);
        if (attempt) {
            state.remap = std::move(pending);
            state.tried_remap = true;
        }
    }
    check_cancelled(cancel);
    validate_finite(output);
    return output;
}
}

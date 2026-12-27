// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/editor.hpp"
#include <algorithm>
#include <cmath>

namespace rawdev::gui {
struct OpticsParameters {
    unsigned image[4]{}, slab[4]{}, flags[4]{};
    float lens[4]{}, settings[4]{};
    unsigned offsets[4]{}, counts[4]{};
    float to_camera[3][4]{}, to_working[3][4]{};
};
static_assert(sizeof(OpticsParameters) == 208);
inline std::pair<float, float> limits(const EmbeddedCurve &curve) {
    if (curve.y.empty())
        return {1, 1};
    const auto [a, b] = std::minmax_element(curve.y.begin(), curve.y.end());
    return {*a, *b};
}
// A radial factor is positive. Its extrema give a conservative source-row range for
// all three channels, including non-monotonic profiles; extra rows cover the cubic taps.
inline std::pair<int, int> source_rows(const OpticalCalibration &cal, int top, int rows, int height,
                                       const std::vector<float> &map) {
    if (!cal.warp)
        return {top, top + rows};
    double lo = height - 1, hi = 0;
    if (!map.empty()) {
        for (size_t i = 0; i < map.size(); i += 2) {
            if (!std::isfinite(map[i]) || !std::isfinite(map[i + 1]))
                throw std::runtime_error("Lens correction produced invalid coordinates");
            lo = std::min(lo, double(map[i + 1]));
            hi = std::max(hi, double(map[i + 1]));
        }
    } else {
        const auto d = limits(cal.distortion), r = limits(cal.red), b = limits(cal.blue);
        const double f0 = double(d.first) * std::min({1.f, r.first, b.first});
        const double f1 = double(d.second) * std::max({1.f, r.second, b.second});
        const double center = double(cal.center_y) * cal.sampling;
        for (const int y : {top, top + rows - 1})
            for (const double f : {f0, f1}) {
                const double src = center + (y - center) / cal.scale * f;
                lo = std::min(lo, src);
                hi = std::max(hi, src);
            }
    }
    return {int(std::clamp(std::floor(lo) - 3., 0., double(height - 1))),
            int(std::clamp(std::ceil(hi) + 4., 1., double(height)))};
}
inline void fill_optics_parameters(OpticsParameters &p, std::vector<std::array<float, 2>> &points,
                                   const OpticalCalibration &cal, int w, int h, bool shading,
                                   float strength) {

    p.image[0] = w;
    p.image[1] = h;
    p.flags[0] = cal.warp;
    p.flags[1] = cal.replicate_border;
    p.flags[2] = cal.profile_map;
    p.flags[3] = cal.profile_gain && shading;
    p.settings[0] = float(cal.sampling);
    p.settings[1] = shading ? strength : 0;
    p.settings[2] = cal.camera_channels ? 1.f : 0.f;
    p.lens[0] = cal.center_x;
    p.lens[1] = cal.center_y;
    p.lens[2] = cal.half_diagonal;
    p.lens[3] = cal.scale;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) {
            p.to_camera[r][c] = float(cal.to_camera[r][c]);
            p.to_working[r][c] = float(cal.to_working[r][c]);
        }

    unsigned channel = 0;
    for (const auto *curve : {&cal.distortion, &cal.red, &cal.blue, &cal.transmission}) {
        p.offsets[channel] = unsigned(points.size());
        p.counts[channel++] = unsigned(curve->x.size());
        for (size_t i = 0; i < curve->x.size(); ++i)
            points.push_back({curve->x[i], curve->y[i]});
    }
    if (points.empty())
        points.push_back({0, 1});
}
}

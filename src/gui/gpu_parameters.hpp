// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/editor.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace rawdev::gui {
struct Parameters {
    float wb[3][4]{};
    float grade[4]{}, tone[4]{}, color[4]{}, misc[4]{};
    float curve_amount[4]{}, fringe[4]{}, fringe_hue[4]{};
    float noise[4]{}, sharpening[4]{}, detail_options[4]{}, blotch[4]{};
    unsigned blur[4]{};
    float blur_weights[129][4]{};
    unsigned source[4]{}, curve_count[4]{};
    float curve_points[32 * (4 + SelectiveCount)][4]{};
    unsigned selective_count[2][4]{};
    float selective_amount[2][4]{};
    unsigned geometry[4]{}, crop[4]{};
    float rotation[4]{};
    unsigned output_size[4]{};
    float view[4]{};
    unsigned sampling[4]{};
    unsigned tile[4]{};
};
static_assert(SelectiveCount == 6 && sizeof(Parameters) == 7632);
inline void fill_color_parameters(Parameters &params, const Edits &edits, const RawFrame &frame) {
    const auto matrix = white_balance_matrix(edits.white_balance, frame);
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            params.wb[r][c] = float(matrix[r][c]);
    const auto &g = edits.grade;
    params.grade[0] = g.exposure_enabled ? std::exp2(g.exposure) : 1;
    params.grade[1] = g.contrast_enabled ? std::exp2(g.contrast) : 1;
    params.grade[2] = g.color_enabled ? g.saturation : 1;
    params.grade[3] = g.color_enabled ? g.vibrance : 0;
    params.tone[0] = g.tone_enabled ? g.highlights : 0;
    params.tone[1] = g.tone_enabled ? g.shadows : 0;
    params.tone[2] = g.tone_enabled ? g.whites : 0;
    params.tone[3] = g.tone_enabled ? g.blacks : 0;
    const auto angle = (g.color_enabled ? g.hue : 0) * std::numbers::pi_v<float> / 180;
    params.color[0] = std::cos(angle);
    params.color[1] = std::sin(angle);
    params.color[2] = g.curves.range;
    params.color[3] = edits.vignette.enabled ? edits.vignette.amount : 0;
    params.misc[0] = edits.vignette.midpoint;
    params.misc[1] = static_cast<float>(g.curves.interpolation);
    const auto &f = edits.defringe;
    params.misc[2] = f.protection;
    params.fringe[0] = f.enabled ? f.purple : 0;
    params.fringe[1] = f.enabled ? f.green : 0;
    params.fringe[2] = float(f.radius);
    params.fringe[3] = f.sensitivity;
    params.fringe_hue[0] = f.purple_hue;
    params.fringe_hue[1] = f.green_hue;
    params.fringe_hue[2] = f.purple_width;
    params.fringe_hue[3] = f.green_width;
    const auto storePoints = [&](int c, const Curve &curve) {
        const auto slopes =
            g.curves.interpolation == CurveInterpolation::Smooth ? curve_slopes(curve) : std::vector<float>{};
        for (std::size_t i = 0; i < curve.size(); ++i) {
            params.curve_points[c * 32 + i][0] = curve[i].x;
            params.curve_points[c * 32 + i][1] = curve[i].y;
            params.curve_points[c * 32 + i][2] = slopes.empty() ? 0.f : slopes[i];
        }
    };
    for (int c = 0; c < 4; ++c) {
        const auto &curve = g.curves.channels[c];
        const bool identity =
            std::all_of(curve.begin(), curve.end(), [](const CurvePoint &x) { return x.x == x.y; });
        params.curve_count[c] =
            g.curves_enabled && !identity && g.curves.amount[c] != 0 ? unsigned(curve.size()) : 0;
        params.curve_amount[c] = g.curves.amount[c];
        if (params.curve_count[c])
            storePoints(c, curve);
    }
    for (int i = 0; i < SelectiveCount; ++i) {
        const auto &adjustment = g.curves.selective[i];
        const bool active = g.curves_enabled && adjustment.active();
        params.selective_count[i / 4][i % 4] = active ? unsigned(adjustment.points.size()) : 0;
        params.selective_amount[i / 4][i % 4] = adjustment.amount;
        if (active)
            storePoints(4 + i, adjustment.points);
    }
}
}

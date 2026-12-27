// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "rawdev/coordinates.hpp"
#include "rawdev/editor.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>
#include <opencv2/core.hpp>
namespace rawdev {
int sampling_scale(const RawFrame &frame) {
    const int scale = frame.metadata.contains("pixel_shift_sampling")
                          ? frame.metadata.at("pixel_shift_sampling").value("scale", 1)
                          : 1;
    if (scale != 1 && scale != 2)
        throw std::invalid_argument("Invalid source sampling scale");
    return scale;
}
namespace {
struct ViewMap {
    cv::Matx33d forward{cv::Matx33d::eye()}, backward;
    int width{}, height{};
    ViewMap(int w, int h, const MaskSpace &s) : width(w), height(h) {
        const auto apply = [&](cv::Matx33d m) { forward = m * forward; };
        const auto flipx = [&] { apply({-1, 0, double(width), 0, 1, 0, 0, 0, 1}); };
        const auto flipy = [&] { apply({1, 0, 0, 0, -1, double(height), 0, 0, 1}); };
        if (s.orientation & 1)
            flipx();
        if (s.orientation & 2)
            flipy();
        if (s.orientation & 4) {
            apply({0, 1, 0, 1, 0, 0, 0, 0, 1});
            std::swap(width, height);
        }
        const auto &g = s.geometry;
        if (g.enabled) {
            for (int i = 0; i < g.quarter_turns; ++i) {
                apply({0, -1, double(height), 1, 0, 0, 0, 0, 1});
                std::swap(width, height);
            }
            if (g.flip_horizontal)
                flipx();
            if (g.flip_vertical)
                flipy();
            if (g.straighten != 0) {
                const double angle = g.straighten * std::numbers::pi / 180, c = std::cos(angle),
                             b = std::sin(angle);
                const double scale = g.fill ? std::max(std::abs(c) + double(height) / width * std::abs(b),
                                                       std::abs(c) + double(width) / height * std::abs(b))
                                            : 1;
                const double a = c * scale, v = b * scale, cx = width * .5, cy = height * .5;
                apply({a, v, cx - a * cx - v * cy, -v, a, cy + v * cx - a * cy, 0, 0, 1});
            }
            const int x0 = std::clamp(int(std::floor(g.left * width)), 0, width - 1),
                      y0 = std::clamp(int(std::floor(g.top * height)), 0, height - 1);
            const int x1 = std::clamp(int(std::ceil(g.right * width)), x0 + 1, width),
                      y1 = std::clamp(int(std::ceil(g.bottom * height)), y0 + 1, height);
            apply({1, 0, -double(x0), 0, 1, -double(y0), 0, 0, 1});
            width = x1 - x0;
            height = y1 - y0;
        }
        backward = forward.inv();
    }
    static Coordinate map(const cv::Matx33d &m, Coordinate p) {
        return {m(0, 0) * p[0] + m(0, 1) * p[1] + m(0, 2), m(1, 0) * p[0] + m(1, 1) * p[1] + m(1, 2)};
    }
};
struct SpaceMap {
    MaskSpace space;
    RawFrame grid;
    OpticalMap optics;
    ViewMap view;
    static RawFrame grid_for(const RawFrame &f, int scale) {
        auto result = f;
        const int current = sampling_scale(f);
        result.width = f.width / current * scale;
        result.height = f.height / current * scale;
        result.metadata["width"] = result.width;
        result.metadata["height"] = result.height;
        if (current != 1 || scale != 1)
            result.metadata["pixel_shift_sampling"] = {{"scale", scale},
                                                       {"native_width", f.width / current},
                                                       {"native_height", f.height / current},
                                                       {"origin_x", 0},
                                                       {"origin_y", 0}};
        return result;
    }
    SpaceMap(const RawFrame &f, MaskSpace s)
        : space(std::move(s)), grid(grid_for(f, space.sampling_scale)), optics(space.lens, space.ca, grid),
          view(grid.width, grid.height, space) {}
};
Coordinate between(const SpaceMap &a, const SpaceMap &b, Coordinate p) {
    p = ViewMap::map(a.view.backward, p);
    if (a.space.lens != b.space.lens || a.space.ca != b.space.ca ||
        a.space.sampling_scale != b.space.sampling_scale) {
        p = a.optics.to_sensor(p);
        const double scale = double(b.space.sampling_scale) / a.space.sampling_scale;
        for (auto &v : p)
            v = (v - .5) * scale + .5;
        p = b.optics.from_sensor(p);
        if (p[0] < -1e8)
            return p;
    }
    return ViewMap::map(b.view.forward, p);
}
}
struct MaskGeometry::Impl {
    RawFrame frame;
    std::unique_ptr<SpaceMap> current;
    mutable std::vector<std::unique_ptr<SpaceMap>> origins;
    std::vector<std::pair<MaskSpace, std::shared_ptr<const CoordinateField>>> fields;
    const SpaceMap &origin(const MaskSpace &s) const {
        if (current->space == s)
            return *current;
        for (const auto &v : origins)
            if (v->space == s)
                return *v;
        origins.push_back(std::make_unique<SpaceMap>(frame, s));
        return *origins.back();
    }
};
MaskGeometry::MaskGeometry(const RawFrame &frame, MaskSpace current) : impl_(std::make_unique<Impl>()) {
    current.sampling_scale = sampling_scale(frame);
    auto &f = impl_->frame;
    f.width = frame.width;
    f.height = frame.height;
    f.metadata = frame.metadata;
    f.embedded_lens = frame.embedded_lens;
    f.camera_to_srgb = frame.camera_to_srgb;
    impl_->current = std::make_unique<SpaceMap>(f, std::move(current));
}
MaskGeometry::~MaskGeometry() = default;
const MaskSpace &MaskGeometry::space() const {
    return impl_->current->space;
}
Coordinate MaskGeometry::into(const MaskSpace &s, Coordinate p) const {
    return between(*impl_->current, impl_->origin(s), p);
}
Coordinate MaskGeometry::outof(const MaskSpace &s, Coordinate p) const {
    return between(impl_->origin(s), *impl_->current, p);
}
std::array<float, 2> CoordinateField::at(float x, float y) const {
    const float gx = std::clamp(x / width * (side - 1), 0.f, float(side - 1)),
                gy = std::clamp(y / height * (side - 1), 0.f, float(side - 1));
    const int ix = std::min(int(gx), side - 2), iy = std::min(int(gy), side - 2);
    const float fx = gx - ix, fy = gy - iy;
    std::array<float, 2> q{};
    for (int c = 0; c < 2; ++c)
        q[c] = std::lerp(std::lerp(points[iy * side + ix][c], points[iy * side + ix + 1][c], fx),
                         std::lerp(points[(iy + 1) * side + ix][c], points[(iy + 1) * side + ix + 1][c], fx),
                         fy);
    return q;
}
std::shared_ptr<const CoordinateField> MaskGeometry::field(const MaskSpace &s,
                                                           const std::function<bool()> &cancel) {
    if (s == space())
        return {};
    for (const auto &item : impl_->fields)
        if (item.first == s)
            return item.second;
    const auto &origin = impl_->origin(s), &current = *impl_->current;
    std::shared_ptr<CoordinateField> grid;
    for (int side : {129, 257, 513, 1025}) {
        grid = std::make_shared<CoordinateField>();
        grid->side = side;
        grid->width = current.view.width;
        grid->height = current.view.height;
        grid->points.resize(size_t(side) * side);
        cv::parallel_for_(cv::Range(0, side), [&](const cv::Range &rows) {
            for (int y = rows.start; y < rows.end; ++y) {
                check_cancelled(cancel);
                for (int x = 0; x < side; ++x) {
                    const auto q = between(
                        current, origin,
                        {double(x) * grid->width / (side - 1), double(y) * grid->height / (side - 1)});
                    grid->points[y * side + x] = {float(q[0]), float(q[1])};
                }
            }
        });
        double error = 0;
        for (int y = 0; y < 33; ++y)
            for (int x = 0; x < 33; ++x) {
                const double px = (x + .371) * grid->width / 33, py = (y + .619) * grid->height / 33;
                const auto exact = between(current, origin, {px, py});
                const auto value = grid->at(float(px), float(py));
                if (exact[0] > -1e8 && value[0] > -1e8)
                    error = std::max(error, std::hypot(exact[0] - value[0], exact[1] - value[1]));
            }
        if (error <= .02)
            break;
    }
    impl_->fields.push_back({s, grid});
    return grid;
}
RawFrame spatial_frame(const nlohmann::json &metadata) {
    RawFrame f;
    f.width = metadata.at("width");
    f.height = metadata.at("height");
    f.metadata = metadata;
    if (metadata.contains("embedded_lens"))
        f.embedded_lens = metadata.at("embedded_lens").get<EmbeddedLens>();
    if (metadata.contains("camera_to_linear_srgb"))
        f.camera_to_srgb = metadata.at("camera_to_linear_srgb").get<Matrix3>();
    return f;
}
}

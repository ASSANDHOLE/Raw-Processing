// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "rawdev/masks.hpp"
#include "rawdev/editor.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <numbers>
#include <opencv2/core.hpp>
#include <set>

namespace rawdev {
void to_json(nlohmann::json &j, const RasterMask &mask) {
    if (mask.pixels && mask.pixels->size() > 4096) {
        j = {{"width", mask.width}, {"height", mask.height}, {"zlib", compress_mask_bytes(*mask.pixels)}};
        return;
    }
    std::string encoded;
    constexpr char hex[] = "0123456789abcdef";
    if (mask.pixels) {
        const auto &p = *mask.pixels;
        for (size_t i = 0; i < p.size();) {
            size_t end = i + 1;
            while (end < p.size() && end - i < 65535 && p[end] == p[i])
                ++end;
            for (unsigned byte : {unsigned((end - i) >> 8), unsigned((end - i) & 255), unsigned(p[i])}) {
                encoded += hex[byte >> 4];
                encoded += hex[byte & 15];
            }
            i = end;
        }
    }
    j = {{"width", mask.width}, {"height", mask.height}, {"rle", encoded}};
}
void from_json(const nlohmann::json &j, RasterMask &mask) {
    mask = {};
    if (!j.at("width").is_number_integer() || !j.at("height").is_number_integer())
        throw std::invalid_argument("Invalid raster dimensions");
    const int w = j.at("width"), h = j.at("height");
    if (j.contains("zlib")) {
        if (w < 1 || h < 1 || w > 16384 || h > 16384 || size_t(w) * h > 64u * 1024 * 1024)
            throw std::invalid_argument("Invalid raster dimensions");
        mask = {w, h,
                std::make_shared<const std::vector<unsigned char>>(
                    decompress_mask_bytes(j.at("zlib"), size_t(w) * h))};
        return;
    }
    const auto text = j.at("rle").get<std::string>();
    if (w == 0 && h == 0 && text.empty())
        return;
    if (w < 1 || h < 1 || w > 2048 || h > 2048 || text.size() > size_t(w) * h * 6 || text.size() % 6)
        throw std::invalid_argument("Invalid saved raster mask");
    const auto digit = [](char c) -> unsigned {
        if (c >= '0' && c <= '9')
            return c - '0';
        if (c >= 'a' && c <= 'f')
            return c - 'a' + 10;
        throw std::invalid_argument("Invalid raster encoding");
    };
    auto pixels = std::make_shared<std::vector<unsigned char>>();
    pixels->reserve(size_t(w) * h);
    for (size_t i = 0; i < text.size(); i += 6) {
        const unsigned count =
            digit(text[i]) * 4096 + digit(text[i + 1]) * 256 + digit(text[i + 2]) * 16 + digit(text[i + 3]);
        const unsigned value = digit(text[i + 4]) * 16 + digit(text[i + 5]);
        if (!count || pixels->size() + count > size_t(w) * h)
            throw std::invalid_argument("Invalid raster run length");
        pixels->insert(pixels->end(), count, static_cast<unsigned char>(value));
    }
    if (pixels->size() != size_t(w) * h)
        throw std::invalid_argument("Incomplete raster mask");
    mask = {w, h, pixels};
}
float raster_weight(const RasterMask &mask, float u, float v) {
    if (!mask.pixels || u < 0 || v < 0 || u > 1 || v > 1)
        return 0;
    const float x = std::clamp(u * mask.width - .5f, 0.f, float(mask.width - 1)),
                y = std::clamp(v * mask.height - .5f, 0.f, float(mask.height - 1));
    const int a = int(x), b = int(y), c = std::min(a + 1, mask.width - 1),
              d = std::min(b + 1, mask.height - 1);
    const auto &p = *mask.pixels;
    return std::lerp(std::lerp(float(p[b * mask.width + a]), float(p[b * mask.width + c]), x - a),
                     std::lerp(float(p[d * mask.width + a]), float(p[d * mask.width + c]), x - a), y - b) /
           255;
}
namespace {
bool range(float v, float lo, float hi) {
    return std::isfinite(v) && v >= lo && v <= hi;
}
float smooth(float v) {
    v = std::clamp(v, 0.f, 1.f);
    return v * v * (3 - 2 * v);
}
float segment(MaskPoint p, MaskPoint a, MaskPoint b) {
    const float dx = b.x - a.x, dy = b.y - a.y;
    const float t =
        std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / std::max(dx * dx + dy * dy, 1e-12f), 0.f, 1.f);
    return std::hypot(p.x - a.x - t * dx, p.y - a.y - t * dy);
}
float hue(Rgb p) {
    p = rec2020_to_srgb(p);
    for (auto &v : p)
        v = std::max(v, 0.f);
    const float hi = std::max({p[0], p[1], p[2]}), lo = std::min({p[0], p[1], p[2]}), d = hi - lo;
    if (d < 1e-6f)
        return -1000;
    float h = (hi == p[0]   ? (p[1] - p[2]) / d
               : hi == p[1] ? 2 + (p[2] - p[0]) / d
                            : 4 + (p[0] - p[1]) / d) *
              60;
    return h < 0 ? h + 360 : h;
}
}
void validate_mask(const MaskShape &s, int w, int h) {
    validate_feather(s.feathering);
    const bool polygon = s.kind == "polygon", brush = s.kind == "brush", raster = s.kind == "raster";
    if (s.kind != "rectangle" && s.kind != "ellipse" && s.kind != "linear" && !polygon && !brush && !raster)
        throw std::invalid_argument("Unknown mask shape");
    if (!s.gradient_stops.empty()) {
        const auto &stops = s.gradient_stops;
        if (s.kind != "linear" || stops.size() < 2 || stops.size() > 16 ||
            stops.front().x != 0 || stops.back().x != 1)
            throw std::invalid_argument("Gradient needs 2 to 16 stops from 0% to 100%");
        float previous = -1;
        for (const auto &stop : stops) {
            if (!range(stop.x, 0, 1) || !range(stop.y, 0, 1) || stop.x - previous < .0009f)
                throw std::invalid_argument("Invalid or overlapping gradient stops");
            previous = stop.x;
        }
    }
    if (!range(s.gradient_midpoint, .05f, .95f) ||
        (s.kind != "linear" && (s.gradient_midpoint != .5f || s.gradient_linear)))
        throw std::invalid_argument("Invalid gradient settings");
    if (!range(s.rotation, -180, 180) || (s.rotation != 0 && s.kind != "ellipse"))
        throw std::invalid_argument("Invalid ellipse rotation");
    if (s.operation != "add" && s.operation != "subtract" && s.operation != "intersect")
        throw std::invalid_argument("Unknown mask operation");
    if (s.id < 1 || s.id > 1000000 || !range(s.feather, 0, 2000) || !range(s.radius, 1, 2000) ||
        !range(s.opacity, 0, 1) || s.points.size() > 512 ||
        (polygon ? s.points.size() < 3
         : brush ? s.points.empty()
                 : s.points.size() != 2))
        throw std::invalid_argument("Invalid mask parameters or point count");
    if (raster && (s.raster.width < 1 || s.raster.width > 16384 || s.raster.height < 1 ||
                   s.raster.height > 16384 || size_t(s.raster.width) * s.raster.height > 64u * 1024 * 1024 ||
                   !s.raster.pixels || s.raster.pixels->size() != size_t(s.raster.width) * s.raster.height))
        throw std::invalid_argument("Invalid raster mask pixels");
    if (s.edges.use_matte && !s.source.matte.pixels)
        throw std::invalid_argument("Missing saved AI refinement");
    if (s.source.matte.pixels && (!raster || !s.source.logits || !s.source.guide.pixels ||
        s.source.matte_radius < 1 || s.source.matte_radius > 256 ||
        s.source.matte.width != s.raster.width || s.source.matte.height != s.raster.height ||
        s.source.guide.width != s.raster.width || s.source.guide.height != s.raster.height ||
        s.source.matte.pixels->size() != s.raster.pixels->size()))
        throw std::invalid_argument("Invalid saved AI refinement");
    if (!s.source.matte_repairs.empty()) {
        if (!s.source.matte.pixels)
            throw std::invalid_argument("Matte corrections require a saved AI result");
        validate_repairs(s.source.matte_repairs);
    }
    if (!s.source.repairs.empty()) {
        if (!s.source.logits || s.raster.width != s.source.guide.width || s.raster.height != s.source.guide.height)
            throw std::invalid_argument("Invalid repair reference");
        validate_repairs(s.source.repairs);
    }
    if (s.source.logits && (!raster || !s.source.guide.pixels ||
                            s.source.logits->size() != size_t(s.source.width) * s.source.height ||
                            s.source.width < 1 || s.source.height < 1 || s.source.width > 1024 ||
                            s.source.height > 1024 || !range(s.edges.hole_size, 0, 2000) ||
                            !range(s.edges.radius, 1, 128) || !range(s.edges.amount, 0, 1)))
        throw std::invalid_argument("Invalid saved selection refinement");
    if (s.anchored) {
          if(s.space.sampling_scale!=1 && s.space.sampling_scale!=2)
              throw std::invalid_argument("Invalid mask sampling snapshot");
        if (s.space.orientation < 0 || s.space.orientation > 7)
            throw std::invalid_argument("Invalid mask orientation snapshot");
        validate_adjustments({}, {}, {}, {}, s.space.lens, s.space.ca, {}, s.space.geometry);
    }
    for (const auto &p : s.points)
        if (s.anchored ? (!range(p.x, -120000, 120000) || !range(p.y, -120000, 120000))
                       : (!range(p.x, 0, float(w)) || !range(p.y, 0, float(h))))
            throw std::invalid_argument("Mask points must be inside the image");
    if (!brush && !polygon && std::hypot(s.points[1].x - s.points[0].x, s.points[1].y - s.points[0].y) < .01f)
        throw std::invalid_argument("Mask must have nonzero size");
    if (s.kind == "rectangle" || s.kind == "ellipse" || raster)
        if (std::abs(s.points[1].x - s.points[0].x) < .01f || std::abs(s.points[1].y - s.points[0].y) < .01f)
            throw std::invalid_argument("Mask must have nonzero width and height");
}
void validate_masks(const std::vector<MaskGroup> &groups, int w, int h) {
    if (groups.size() > 32)
        throw std::invalid_argument("Maximum 32 local adjustment sets");
    std::set<int> ids;
    for (const auto &g : groups) {
        if (g.id < 1 || g.id > 1000000 || !ids.insert(g.id).second || g.name.size() > 256 ||
            !range(g.opacity, 0, 1) || g.shapes.size() > 64)
            throw std::invalid_argument("Invalid local adjustment set");
        if (g.whole_image && !g.shapes.empty())
            throw std::invalid_argument("Whole-image layers cannot also contain shapes");
        const auto &r = g.range;
        if (!range(r.low, -20, 20) || !range(r.high, r.low, 20) || !range(r.softness, .01f, 8) ||
            !range(r.hue, 0, 360) || !range(r.width, 1, 180))
            throw std::invalid_argument("Invalid mask range");
        std::set<int> shape_ids;
        size_t points = 0;
        for (const auto &s : g.shapes) {
            validate_mask(s, w, h);
            points += s.points.size();
            if (!shape_ids.insert(s.id).second)
                throw std::invalid_argument("Duplicate mask ID");
        }
        (void)MaskLinks(g);
        if (points > 2048)
            throw std::invalid_argument("Maximum 2048 points per adjustment set");
        validate_adjustments(g.grade, g.white_balance, {}, {}, {}, {}, {}, {});
        validate_defringe(g.defringe);
    }
}
float polygon_weight(std::span<const MaskPoint> points, float x, float y, float feather) {
    if (points.size() < 3)
        return 0;
    bool inside = false;
    float edge = 1e9f;
    for (size_t i = 0, j = points.size() - 1; i < points.size(); j = i++) {
        const auto u = points[i], v = points[j];
        edge = std::min(edge, segment({x, y}, u, v));
        if ((u.y > y) != (v.y > y) && x < (v.x - u.x) * (y - u.y) / (v.y - u.y) + u.x)
            inside = !inside;
    }
    const float d = inside ? edge : -edge;
    return feather > 0 ? smooth(d / feather) : float(d >= 0);
}
MaskPoint ellipse_axis(float degrees) {
    if (degrees == 0)
        return {1, 0};
    if (std::abs(degrees) == 180)
        return {-1, 0};
    if (std::abs(degrees) == 90)
        return {0, std::copysign(1.f, degrees)};
    const float angle = degrees * (std::numbers::pi_v<float> / 180.f);
    return {std::cos(angle), std::sin(angle)};
}
MaskLinks::MaskLinks(const MaskGroup &group) {
    parent.fill(-1);
    const auto &shapes = group.shapes;
    if (shapes.size() > parent.size())
        throw std::invalid_argument("Too many shapes");
    for (size_t i = 0; i < shapes.size(); ++i) {
        if (!shapes[i].within)
            continue;
        const auto it = std::find_if(shapes.begin(), shapes.end(), [&](const auto &s) {
            return s.id == shapes[i].within;
        });
        if (it == shapes.end() || it->within)
            throw std::invalid_argument("Choose an independent mask in the same set for Within");
        parent[i] = int(it - shapes.begin());
        stencil[parent[i]] = true;
    }
}
float gradient_strength(const MaskShape &s, float t) {
    t = std::clamp(t,0.f,1.f);
    const auto &stops = s.gradient_stops;
    if (stops.empty()) {
        const float mid = s.gradient_midpoint;
        if (mid != .5f)
            t = t * (1 - mid) / (t * (1 - mid) + (1 - t) * mid);
        return s.gradient_linear ? t : smooth(t);
    }
    size_t i = 1;
    while (i + 1 < stops.size() && t > stops[i].x)
        ++i;
    const auto &a = stops[i-1], &b = stops[i];
    const float width = b.x - a.x;
    const float f = (t - a.x) / width;
    if (s.gradient_linear)
        return std::lerp(a.y,b.y,f);
    // Monotone cubic Hermite interpolation. Flat extrema avoid overshooting
    // a requested peak or trough, even for tightly spaced stops.
    const auto tangent = [&](size_t k) {
        if (!k || k + 1 == stops.size()) return 0.f;
        const auto l = stops[k-1], m = stops[k], r = stops[k+1];
        const float u = (m.y-l.y)/(m.x-l.x), v = (r.y-m.y)/(r.x-m.x);
        return u*v > 0 ? 2*u*v/(u+v) : 0.f;
    };
    return std::clamp(std::lerp(a.y,b.y,smooth(f)) +
        width*f*(1-f)*((1-f)*tangent(i-1) - f*tangent(i)), 0.f, 1.f);
}
float mask_weight(const MaskShape &s, float x, float y) {
    if (!s.enabled || s.points.empty())
        return 0;
    const MaskPoint p{x, y};
    const auto a = s.points.front(), b = s.points.back();
    float d = -1, weight = 0;
    if (s.kind == "raster") {
        weight = raster_weight(s.raster, (x - a.x) / (b.x - a.x), (y - a.y) / (b.y - a.y));
    } else if (s.kind == "linear") {
        const float dx = b.x - a.x, dy = b.y - a.y;
        float t = std::clamp(((x - a.x) * dx + (y - a.y) * dy) /
                             std::max(dx * dx + dy * dy, 1e-12f), 0.f, 1.f);
        weight = gradient_strength(s, t);
    } else {
        if (s.kind == "rectangle")
            d = std::min({x - std::min(a.x, b.x), std::max(a.x, b.x) - x, y - std::min(a.y, b.y),
                          std::max(a.y, b.y) - y});
        else if (s.kind == "ellipse") {
            const float rx = std::max(std::abs(b.x - a.x) * .5f, 1e-5f),
                        ry = std::max(std::abs(b.y - a.y) * .5f, 1e-5f);
            const float dx = x - (a.x + b.x) * .5f, dy = y - (a.y + b.y) * .5f;
            const auto [c, sn] = ellipse_axis(s.rotation);
            d = (1 - std::hypot((dx * c + dy * sn) / rx, (dy * c - dx * sn) / ry)) * std::min(rx, ry);
        } else if (s.kind == "polygon") {
            if (!s.feathering.enabled) {
                weight = polygon_weight(s.points, x, y, s.feather);
                return (s.invert ? 1 - weight : weight) * s.opacity;
            }
            bool inside = false;
            float edge = 1e9f;
            for (size_t i = 0, j = s.points.size() - 1; i < s.points.size(); j = i++) {
                const auto u = s.points[i], v = s.points[j];
                edge = std::min(edge, segment({x, y}, u, v));
                if ((u.y > y) != (v.y > y) && x < (v.x - u.x) * (y - u.y) / (v.y - u.y) + u.x)
                    inside = !inside;
            }
            d = inside ? edge : -edge;
        } else {
            float edge = std::hypot(x - a.x, y - a.y);
            for (size_t i = 1; i < s.points.size(); ++i)
                edge = std::min(edge, segment(p, s.points[i - 1], s.points[i]));
            d = s.radius - edge;
        }
        if (s.feathering.enabled && s.kind == "rectangle" && d < 0) {
            const float dx = std::max({std::min(a.x, b.x) - x, x - std::max(a.x, b.x), 0.f});
            const float dy = std::max({std::min(a.y, b.y) - y, y - std::max(a.y, b.y), 0.f});
            d = -std::hypot(dx, dy);
        }
        weight = s.feathering.enabled ? feather_weight(-d, s.feathering)
                 : s.feather > 0      ? smooth(d / s.feather)
                                      : float(d >= 0);
    }
    return (s.invert ? 1 - weight : weight) * s.opacity;
}
MaskFields mask_fields(const MaskGroup &g, MaskGeometry &geometry, const std::function<bool()> &cancel) {
    MaskFields fields;
    fields.reserve(g.shapes.size());
    for (const auto &s : g.shapes)
        fields.push_back(s.anchored ? geometry.field(s.space, cancel) : nullptr);
    return fields;
}
float projected_mask_weight(const MaskShape &s, float x, float y, const CoordinateField *field) {
    if (field) {
        const auto p = field->at(x, y);
        x = p[0];
        y = p[1];
        if (x < -1e8 || !std::isfinite(x) || !std::isfinite(y))
            return 0;
    }
    return mask_weight(s, x, y);
}
float mask_brightness_ev(Rgb reference) {
    const float y = .2627f * reference[0] + .678f * reference[1] + .0593f * reference[2];
    return std::log2(std::max(y, 1e-12f) / .18f);
}
float mask_group_weight(const MaskGroup &g, float x, float y, Rgb reference,
                        std::span<const std::shared_ptr<const CoordinateField>> fields, const MaskLinks *links) {
    if (!g.enabled || !g.hasCoverage())
        return 0;
    std::optional<MaskLinks> local;
    if (!links)
        links = &local.emplace(g);
    float w = g.whole_image ? 1.f : 0.f;
    bool active = g.whole_image;
    for (size_t i = 0; i < g.shapes.size(); ++i) {
        const auto &s = g.shapes[i];
        const int clip = links->parent[i];
        if (!s.enabled || links->stencil[i] || (clip >= 0 && !g.shapes[clip].enabled))
            continue;
        active = true;
        float v = projected_mask_weight(s, x, y, fields.empty() ? nullptr : fields[i].get());
        if (clip >= 0)
            v *= projected_mask_weight(g.shapes[clip], x, y, fields.empty() ? nullptr : fields[clip].get());
        if (s.operation == "add")
            w = std::max(w, v);
        else if (s.operation == "subtract")
            w *= 1 - v;
        else
            w *= v;
    }
    if (!active)
        return 0;
    const auto &r = g.range;
    if (r.luminance) {
        const float ev = mask_brightness_ev(reference);
        w *= smooth((ev - r.low + r.softness) / r.softness) * smooth((r.high + r.softness - ev) / r.softness);
    }
    if (r.color) {
        const float h = hue(reference);
        float d = std::abs(h - r.hue);
        d = std::min(d, std::abs(360 - d));
        w *= h < -999 ? 0 : 1 - smooth((d - r.width * .5f) / (r.width * .5f));
    }
    return (g.invert ? 1 - w : w) * g.opacity;
}
std::vector<MaskGroup> mask_reservations(const std::vector<MaskGroup> &groups) {
    std::vector<MaskGroup> result;
    for (auto g : groups) {
        if (!g.exclusive || !g.enabled || g.opacity == 0 || !g.hasCoverage())
            continue;
        g.range = {};
        g.grade = {};
        g.white_balance = {false};
        g.defringe = {};
        g.ignore_global = false;
        for (auto &s : g.shapes)
            s.source = {};
        result.push_back(std::move(g));
    }
    return result;
}
namespace {
MaskGroup coverage_key(MaskGroup g) {
    g.range = {};
    g.grade = {};
    g.white_balance = {false};
    g.defringe = {};
    g.ignore_global = false;
    g.exclusive = false;
    g.enabled = true;
    g.opacity = 1;
    g.name.clear();
    for (auto &s : g.shapes)
        s.source = {};
    return g;
}
cv::Rect shape_bounds(const MaskShape &s, int width, int height, const CoordinateField *field) {
    const cv::Rect full(0, 0, width, height);
    if (s.invert || s.kind == "linear")
        return full;
    if (s.points.empty())
        return {};
    float lx = s.points[0].x, ly = s.points[0].y, hx = lx, hy = ly;
    const float pad =
        (s.kind == "brush" ? s.radius : 0) + (s.feathering.enabled ? std::max(0.f, s.feathering.end) : 0.f);
    for (auto p : s.points) {
        lx = std::min(lx, p.x);
        ly = std::min(ly, p.y);
        hx = std::max(hx, p.x);
        hy = std::max(hy, p.y);
    }
    float padx = pad, pady = pad;
    if (s.kind == "ellipse" && s.feathering.enabled && s.feathering.end > 0) {
        const float rx = std::max((hx - lx) * .5f, 1e-5f), ry = std::max((hy - ly) * .5f, 1e-5f);
        padx = s.feathering.end * rx / std::min(rx, ry);
        pady = s.feathering.end * ry / std::min(rx, ry);
    }
    lx -= padx;
    ly -= pady;
    hx += padx;
    hy += pady;
    if (s.kind == "ellipse" && s.rotation != 0) {
        // The outer feather scales both radii. Project those radii onto the
        // image axes before testing tiles or warped coordinate cells.
        const float cx = (lx + hx) * .5f, cy = (ly + hy) * .5f;
        const float rx = (hx - lx) * .5f, ry = (hy - ly) * .5f;
        const auto [c, sn] = ellipse_axis(s.rotation);
        const float dx = std::hypot(rx * c, ry * sn), dy = std::hypot(rx * sn, ry * c);
        lx = cx - dx;
        hx = cx + dx;
        ly = cy - dy;
        hy = cy + dy;
    }
    // Bilinear coordinate fields stay inside the extrema of their four corners.
    // Test cells, not sampled outlines: this conservatively includes every pixel
    // that processing could map into the authored support, even under a warp.
    if (field) {
        cv::Rect result;
        const auto &f = *field;
        for (int y = 0; y < f.side - 1; ++y)
            for (int x = 0; x < f.side - 1; ++x) {
                float ax = INFINITY, ay = INFINITY, bx = -INFINITY, by = -INFINITY;
                for (int dy : {0, 1})
                    for (int dx : {0, 1}) {
                        auto p = f.points[(y + dy) * f.side + x + dx];
                        ax = std::min(ax, p[0]);
                        ay = std::min(ay, p[1]);
                        bx = std::max(bx, p[0]);
                        by = std::max(by, p[1]);
                    }
                if (bx < lx || by < ly || ax > hx || ay > hy)
                    continue;
                const int x0 = int(std::floor(double(x) * width / (f.side - 1)));
                const int y0 = int(std::floor(double(y) * height / (f.side - 1)));
                const int x1 = int(std::ceil(double(x + 1) * width / (f.side - 1)));
                const int y1 = int(std::ceil(double(y + 1) * height / (f.side - 1)));
                cv::Rect cell(x0, y0, x1 - x0, y1 - y0);
                result = result.empty() ? cell : result | cell;
            }
        return result & full;
    }
    const int x0 = int(std::floor(std::clamp(lx, 0.f, float(width))));
    const int y0 = int(std::floor(std::clamp(ly, 0.f, float(height))));
    const int x1 = int(std::ceil(std::clamp(hx, 0.f, float(width))));
    const int y1 = int(std::ceil(std::clamp(hy, 0.f, float(height))));
    return {x0, y0, x1 - x0, y1 - y0};
}
float ranged_weight(float w, const MaskGroup &g, Rgb reference) {
    const auto &r = g.range;
    if (r.luminance) {
        const float ev = mask_brightness_ev(reference);
        w *= smooth((ev - r.low + r.softness) / r.softness) * smooth((r.high + r.softness - ev) / r.softness);
    }
    if (r.color) {
        const float h = hue(reference);
        float d = std::abs(h - r.hue);
        d = std::min(d, std::abs(360 - d));
        w *= h < -999 ? 0 : 1 - smooth((d - r.width * .5f) / (r.width * .5f));
    }
    return (g.invert ? 1 - w : w) * g.opacity;
}
}
struct MaskCoverageCache::Impl {
    int width, height;
    size_t budget;
    MaskGeometry geometry;
    struct Entry {
        MaskGroup key;
        std::shared_ptr<const MaskCoverage> coverage;
    };
    std::map<int, Entry> entries;
    std::vector<MaskGroup> verified;
    Impl(const RawFrame &f, const LensCorrection &lens, const ChromaticAberration &ca, size_t budget)
        : width(f.width), height(f.height), budget(budget), geometry(f, {lens, ca, {}, 0}) {}
};
MaskCoverageCache::MaskCoverageCache(const RawFrame &f, const LensCorrection &l, const ChromaticAberration &c,
                                     size_t budget)
    : impl_(std::make_unique<Impl>(f, l, c, budget)) {}
MaskCoverageCache::~MaskCoverageCache() = default;
size_t MaskCoverageCache::bytes() const {
    size_t n = 0;
    for (const auto &[id, e] : impl_->entries)
        n += e.coverage->weights.size() * sizeof(float);
    return n;
}
void MaskCoverageCache::prune(const std::vector<MaskGroup> &groups) {
    std::erase_if(impl_->entries, [&](const auto &e) {
        return std::none_of(groups.begin(), groups.end(),
                            [&](const auto &g) { return g.id == e.first && g.enabled && g.opacity > 0; });
    });
    if (impl_->verified != mask_reservations(groups))
        impl_->verified.clear();
}
std::shared_ptr<const MaskCoverage> MaskCoverageCache::coverage(const MaskGroup &group,
                                                                const std::function<bool()> &cancel,
                                                                std::optional<std::array<int, 4>> tile) {
    auto &p = *impl_;
    auto key = coverage_key(group);
    auto it = p.entries.find(group.id);
    if (it != p.entries.end() && it->second.key == key)
        return it->second.coverage;
    if (it != p.entries.end())
        p.entries.erase(it);
    auto result = std::make_shared<MaskCoverage>();
    const auto fields = mask_fields(key, p.geometry, cancel);
    const MaskLinks links(key);
    cv::Rect bounds;
    bool active = false;
    for (size_t i = 0; i < key.shapes.size(); ++i) {
        const auto &s = key.shapes[i];
        const int parent = links.parent[i];
        if (!s.enabled || links.stencil[i] || (parent >= 0 && !key.shapes[parent].enabled))
            continue;
        active = true;
        if (s.operation != "add" || s.opacity == 0)
            continue;
        auto b = shape_bounds(s, p.width, p.height, fields.empty() ? nullptr : fields[i].get());
        if (parent >= 0)
            b &= shape_bounds(key.shapes[parent], p.width, p.height, fields.empty() ? nullptr : fields[parent].get());
        bounds = bounds.empty() ? b : bounds | b;
    }
    if (key.whole_image || (active && key.invert))
        bounds = {0, 0, p.width, p.height};
    const size_t full_cost = size_t(bounds.width) * bounds.height * sizeof(float);
    const bool tile_only = tile && full_cost > p.budget - bytes();
    if (tile_only) {
        const auto [left, top, right, bottom] = *tile;
        bounds &= cv::Rect(left, top, right - left, bottom - top);
    }
    result->bounds = {bounds.x, bounds.y, bounds.x + bounds.width, bounds.y + bounds.height};
    result->weights.resize(size_t(bounds.width) * bounds.height);
    auto geometric = key;
    geometric.invert = false;
    cv::parallel_for_(cv::Range(bounds.y, bounds.y + bounds.height), [&](const cv::Range &rows) {
        for (int y = rows.start; y < rows.end; ++y) {
            check_cancelled(cancel);
            for (int x = bounds.x; x < bounds.x + bounds.width; ++x)
                result->weights[size_t(y - bounds.y) * bounds.width + x - bounds.x] =
                    mask_group_weight(geometric, x + .5f, y + .5f, {}, fields, &links);
        }
    });
    check_cancelled(cancel);
    if (!tile_only && full_cost <= p.budget) {
        while (bytes() > p.budget - full_cost)
            p.entries.erase(p.entries.begin());
        p.entries[group.id] = {std::move(key), result};
    }
    return result;
}
bool MaskCoverageCache::validate(const std::vector<MaskGroup> &groups, const std::function<bool()> &cancel) {
    auto reservations = mask_reservations(groups);
    if (reservations.size() < 2) {
        impl_->verified.clear();
        return true;
    }
    if (reservations == impl_->verified)
        return true;
    for (size_t a = 0; a < reservations.size(); ++a) {
        const auto first = coverage(reservations[a], cancel);
        const auto &ab = first->bounds;
        for (size_t b = a + 1; b < reservations.size(); ++b) {
            const auto second = coverage(reservations[b], cancel);
            const auto &bb = second->bounds;
            const int left = std::max(ab[0], bb[0]), right = std::min(ab[2], bb[2]);
            const int top = std::max(ab[1], bb[1]), bottom = std::min(ab[3], bb[3]);
            std::atomic_bool found{};
            if (right > left && bottom > top)
                cv::parallel_for_(cv::Range(top, bottom), [&](const cv::Range &rows) {
                    for (int y = rows.start; y < rows.end && !found; ++y) {
                        check_cancelled(cancel);
                        for (int x = left; x < right; ++x) {
                            float av = first->weights[size_t(y - ab[1]) * (ab[2] - ab[0]) + x - ab[0]];
                            float bv = second->weights[size_t(y - bb[1]) * (bb[2] - bb[0]) + x - bb[0]];
                            if (ranged_weight(av, reservations[a], {}) > 0 &&
                                ranged_weight(bv, reservations[b], {}) > 0) {
                                found = true;
                                break;
                            }
                        }
                    }
                });
            if (found)
                throw std::invalid_argument(
                    "Exclusive sets \"" + reservations[a].name + "\" and \"" + reservations[b].name +
                    "\" overlap. Move or subtract the overlap, or turn off Exclusive for one set. "
                    "The previous edit has been kept. Brightness/color ranges do not separate exclusive "
                    "geometric regions.");
        }
    }
    impl_->verified = std::move(reservations);
    return false;
}
void validate_mask_exclusivity(const std::vector<MaskGroup> &groups, int width, int height,
                               const std::function<bool()> &cancel, const RawFrame *frame) {
    if (mask_reservations(groups).size() < 2)
        return;
    RawFrame fallback;
    fallback.width = width;
    fallback.height = height;
    MaskCoverageCache(frame ? *frame : fallback).validate(groups, cancel);
}
Image apply_masks(const Image &input, const std::vector<MaskGroup> &groups, const RawFrame &frame,
                  const std::function<bool()> &cancel, const Image *unadjusted, const LensCorrection &lens,
                  const ChromaticAberration &ca, MaskCoverageCache *cache, MaskCurveProbe *probe) {
    std::unique_ptr<MaskCoverageCache> temporary;
    if (!cache) {
        temporary = std::make_unique<MaskCoverageCache>(frame, lens, ca);
        cache = temporary.get();
    }
    cache->prune(groups);
    cache->validate(groups, cancel);
    const bool ignoring = std::any_of(groups.begin(), groups.end(), [probe](const auto &g) {
        return g.ignore_global &&
               ((probe && probe->group == g.id) || (g.enabled && g.opacity > 0 && g.hasCoverage()));
    });
    if (ignoring && (!unadjusted || unadjusted->width != input.width || unadjusted->height != input.height))
        throw std::invalid_argument("Ignoring global adjustments requires the aligned RAW reconstruction");
    const bool clean_stack = std::any_of(groups.begin(), groups.end(), [probe](const auto &g) {
        return g.ignore_global && !g.exclusive &&
               ((probe && probe->group == g.id) || (g.enabled && g.opacity > 0 && g.hasCoverage()));
    });
    std::optional<Image> clean;
    if (clean_stack)
        clean = *unadjusted;
    Image result = input;
    std::vector<float> protectedWeight;
    // Exclusive sets are composited last from their chosen baseline, independent of list order.
    for (bool exclusive : {false, true})
        for (const auto &g : groups) {
            check_cancelled(cancel);
            if (g.exclusive != exclusive)
                continue;
            if (probe && probe->group == g.id) {
                const auto &source = exclusive         ? (g.ignore_global ? *unadjusted : input)
                                     : g.ignore_global ? *clean
                                                       : result;
                probe->value = curve_input_at(source, g.grade, g.white_balance, {}, g.defringe, frame,
                                              probe->x, probe->y, probe->channel, cancel);
                probe->sampled = true;
                return result;
            }
            if (!g.enabled || g.opacity == 0 || !g.hasCoverage())
                continue;
            const auto coverage = cache->coverage(g, cancel);
            if (coverage->weights.empty())
                continue;
            const auto [left, top, right, bottom] = coverage->bounds;
            const int width = right - left;
            auto weights = coverage->weights;
            if (g.protect && protectedWeight.empty())
                protectedWeight.resize(input.pixels.size());
            cv::parallel_for_(cv::Range(top, bottom), [&](const cv::Range &rows) {
                for (int y = rows.start; y < rows.end; ++y) {
                    check_cancelled(cancel);
                    for (int x = left; x < right; ++x) {
                        const auto j = size_t(y - top) * width + x - left, i = size_t(y) * input.width + x;
                        weights[j] = ranged_weight(weights[j], g,
                                                   g.ignore_global ? unadjusted->pixels[i] : input.pixels[i]);
                        if (!protectedWeight.empty()) {
                            weights[j] *= 1 - protectedWeight[i];
                            if (g.protect)
                                protectedWeight[i] += weights[j];
                        }
                    }
                }
            });
            const auto &source = exclusive         ? (g.ignore_global ? *unadjusted : input)
                                 : g.ignore_global ? *clean
                                                   : result;
            const auto adjusted = apply_color(source, g.grade, g.white_balance, {}, frame, cancel, g.defringe,
                                              coverage->bounds, weights);
            std::optional<Image> clean_adjusted;
            if (clean_stack && !exclusive && !g.ignore_global)
                clean_adjusted = apply_color(*clean, g.grade, g.white_balance, {}, frame, cancel, g.defringe,
                                             coverage->bounds, weights);
            cv::parallel_for_(cv::Range(top, bottom), [&](const cv::Range &rows) {
                for (int y = rows.start; y < rows.end; ++y) {
                    check_cancelled(cancel);
                    for (int x = left; x < right; ++x) {
                        const auto i = size_t(y) * input.width + x, j = size_t(y - top) * width + x - left;
                        const float w = weights[j];
                        if (w == 0)
                            continue;
                        for (int c = 0; c < 3; ++c) {
                            result.pixels[i][c] = std::lerp(result.pixels[i][c], adjusted.pixels[j][c], w);
                            if (clean_stack && !exclusive)
                                clean->pixels[i][c] =
                                    std::lerp(clean->pixels[i][c],
                                              (g.ignore_global ? adjusted : *clean_adjusted).pixels[j][c], w);
                        }
                    }
                }
            });
        }
    return result;
}
}

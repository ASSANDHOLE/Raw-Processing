// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "rawdev/editor.hpp"
#include "rawdev/masks.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <opencv2/imgproc.hpp>
#include <zlib.h>

namespace rawdev {
namespace {
constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
void checkpoint(const std::function<bool()> &cancel) {
    if (cancel && cancel())
        throw Cancelled();
}
cv::Mat mean(const cv::Mat &image, int radius) {
    cv::Mat result;
    cv::boxFilter(image, result, CV_32F, {radius * 2 + 1, radius * 2 + 1}, {-1, -1}, true,
                  cv::BORDER_REFLECT);
    return result;
}
}
std::string compress_mask_bytes(std::span<const unsigned char> bytes) {
    uLongf count = compressBound(uLong(bytes.size()));
    std::vector<unsigned char> compressed(count);
    if (compress2(compressed.data(), &count, bytes.data(), uLong(bytes.size()), 3) != Z_OK)
        throw std::runtime_error("Cannot compress selection data");
    std::string text;
    text.reserve((count + 2) / 3 * 4);
    for (size_t i = 0; i < count; i += 3) {
        const unsigned v = (unsigned(compressed[i]) << 16) |
                           (i + 1 < count ? unsigned(compressed[i + 1]) << 8 : 0) |
                           (i + 2 < count ? compressed[i + 2] : 0);
        text += alphabet[v >> 18];
        text += alphabet[(v >> 12) & 63];
        text += i + 1 < count ? alphabet[(v >> 6) & 63] : '=';
        text += i + 2 < count ? alphabet[v & 63] : '=';
    }
    return text;
}
std::vector<unsigned char> decompress_mask_bytes(const std::string &encoded, size_t expected) {
    if (expected > 64u * 1024 * 1024 || encoded.empty() || encoded.size() % 4 ||
        encoded.size() > (expected + expected / 100 + 1024) * 2)
        throw std::invalid_argument("Invalid compressed selection size");
    std::vector<unsigned char> compressed;
    compressed.reserve(encoded.size() / 4 * 3);
    for (size_t i = 0; i < encoded.size(); i += 4) {
        unsigned v = 0, padding = 0;
        for (size_t j = 0; j < 4; ++j) {
            const char c = encoded[i + j];
            if (c == '=') {
                if (j < 2 || i + 4 != encoded.size())
                    throw std::invalid_argument("Invalid base64 padding");
                ++padding;
                v <<= 6;
            } else {
                const auto p = std::find(std::begin(alphabet), std::end(alphabet) - 1, c);
                if (padding || p == std::end(alphabet) - 1)
                    throw std::invalid_argument("Invalid selection encoding");
                v = (v << 6) | unsigned(p - alphabet);
            }
        }
        compressed.push_back(static_cast<unsigned char>(v >> 16));
        if (padding < 2)
            compressed.push_back(static_cast<unsigned char>(v >> 8));
        if (padding < 1)
            compressed.push_back(static_cast<unsigned char>(v));
    }
    std::vector<unsigned char> result(expected);
    uLongf count = uLongf(expected);
    uLong source_count = uLong(compressed.size());
    if (uncompress2(result.data(), &count, compressed.data(), &source_count) != Z_OK || count != expected ||
        source_count != compressed.size())
        throw std::invalid_argument("Damaged or oversized selection data");
    return result;
}
void to_json(nlohmann::json &j, const MaskSource &s) {
    if (!s.logits) {
        j = nullptr;
        return;
    }
    std::vector<unsigned char> bytes(s.logits->size() * 4);
    for (size_t i = 0; i < s.logits->size(); ++i) {
        const auto v = std::bit_cast<uint32_t>((*s.logits)[i]);
        for (int k = 0; k < 4; ++k)
            bytes[i * 4 + k] = static_cast<unsigned char>(v >> (8 * k));
    }
    j = {{"width", s.width},
         {"height", s.height},
         {"scores_f32_zlib", compress_mask_bytes(bytes)},
         {"guide", s.guide},
         {"has_reference", s.has_reference}};
    if (!s.repairs.empty())
        j["repairs"] = s.repairs;
    if (s.paint_input)
        j["paint_input"] = true;
    if (!s.matte_repairs.empty())
        j["matte_repairs"] = s.matte_repairs;
    if (s.matte.pixels) {
        j["matte"] = s.matte;
        j["matte_radius"] = s.matte_radius;
    }
}
void from_json(const nlohmann::json &j, MaskSource &s) {
    s = {};
    if (j.is_null())
        return;
    if (!j.at("width").is_number_integer() || !j.at("height").is_number_integer())
        throw std::invalid_argument("Invalid selection score dimensions");
    s.width = j.at("width");
    s.height = j.at("height");
    s.has_reference = j.value("has_reference", true);
    s.paint_input = j.value("paint_input", false);
    if (s.width < 1 || s.height < 1 || s.width > 1024 || s.height > 1024)
        throw std::invalid_argument("Invalid selection score dimensions");
    const auto bytes = decompress_mask_bytes(j.at("scores_f32_zlib"), size_t(s.width) * s.height * 4);
    auto scores = std::make_shared<std::vector<float>>(size_t(s.width) * s.height);
    for (size_t i = 0; i < scores->size(); ++i) {
        uint32_t v = 0;
        for (int k = 0; k < 4; ++k)
            v |= uint32_t(bytes[i * 4 + k]) << (8 * k);
        (*scores)[i] = std::bit_cast<float>(v);
        if (!std::isfinite((*scores)[i]))
            throw std::invalid_argument("Invalid selection score");
    }
    s.logits = scores;
    if (!j.at("guide").is_null())
        s.guide = j.at("guide").get<RasterMask>();
    if (j.contains("matte")) {
        s.matte = j.at("matte").get<RasterMask>();
        s.matte_radius = j.at("matte_radius").get<int>();
        if (!s.matte.pixels || !j.at("matte_radius").is_number_integer() ||
            s.matte_radius < 1 || s.matte_radius > 256)
            throw std::invalid_argument("Invalid saved AI refinement");
    }
    const auto loadRepairs = [&](const char *key, std::vector<MaskRepair> &out) {
        if (!j.contains(key))
            return;
        const auto &items = j.at(key);
        if (!items.is_array() || items.size() > 4096)
            throw std::invalid_argument("Invalid selection repairs");
        for (const auto &item : items)
            if (!item.at("points").is_array() || item.at("points").size() > 512)
                throw std::invalid_argument("Invalid repair path");
        out = items.get<std::vector<MaskRepair>>();
        validate_repairs(out);
    };
    loadRepairs("repairs",s.repairs);
    loadRepairs("matte_repairs",s.matte_repairs);
}
void validate_repairs(std::span<const MaskRepair> repairs) {
    if (repairs.size() > 4096)
        throw std::invalid_argument("Maximum 4096 selection repairs");
    for (const auto &stroke : repairs) {
        if (stroke.points.empty() || stroke.points.size() > 512 ||
            !(stroke.radius_x >= .000001f && stroke.radius_x <= 65536 && stroke.radius_y >= .000001f &&
              stroke.radius_y <= 65536 && stroke.softness >= 0 && stroke.softness <= 1))
            throw std::invalid_argument("Invalid selection repair");
        for (const auto &point : stroke.points)
            if (!(std::abs(point.x) <= 1e6f && std::abs(point.y) <= 1e6f))
                throw std::invalid_argument("Invalid selection repair point");
    }
}
namespace {
void draw_repairs(int width, int height, std::vector<unsigned char> &pixels,
                  std::span<const MaskRepair> repairs, bool hard, const CancelCheck &cancel) {
    const cv::Rect bounds(0, 0, width, height);
    cv::Mat weights;
    for (const auto &stroke : repairs) {
        checkpoint(cancel);
        const auto box = [&](MaskPoint first, MaskPoint last) {
            const int left = int(std::floor(std::min(first.x, last.x) - stroke.radius_x));
            const int top = int(std::floor(std::min(first.y, last.y) - stroke.radius_y));
            const int right = int(std::ceil(std::max(first.x, last.x) + stroke.radius_x));
            const int bottom = int(std::ceil(std::max(first.y, last.y) + stroke.radius_y));
            return cv::Rect(left, top, right-left, bottom-top) & bounds;
        };
        cv::Rect region;
        auto previous = stroke.points.front();
        for (const auto &point : stroke.points) {
            region |= box(previous, point);
            previous = point;
        }
        if (region.empty())
            continue;
        const bool direct = hard || stroke.softness == 0;
        if (!direct) {
            weights.create(region.size(), CV_8U);
            weights.setTo(0);
        }
        previous = stroke.points.front();
        const float invX = 1.f / stroke.radius_x, invY = 1.f / stroke.radius_y;
        for (const auto &point : stroke.points) {
            const auto area = box(previous, point);
            const float dx = (point.x - previous.x) * invX, dy = (point.y - previous.y) * invY;
            const float length2 = dx * dx + dy * dy;
            for (int row = area.y; row < area.br().y; ++row) {
                if (row % 64 == 0)
                    checkpoint(cancel);
                auto *line = direct ? pixels.data() + size_t(row) * width : weights.ptr<unsigned char>(row-region.y);
                const float offsetY = (row + .5f - previous.y) * invY;
                for (int col = area.x; col < area.br().x; ++col) {
                    const float offsetX = (col + .5f - previous.x) * invX;
                    const float along = length2 > 0 ? std::clamp((offsetX*dx + offsetY*dy)/length2, 0.f, 1.f) : 0;
                    const float ex = offsetX - along*dx, ey = offsetY - along*dy;
                    const float distance2 = ex*ex + ey*ey;
                    if (distance2 > 1)
                        continue;
                    if (direct) {
                        line[col] = stroke.erase ? 0 : 255;
                        continue;
                    }
                    float strength = 1;
                    if (stroke.softness > 0) {
                        const float fade = std::min(1.f, (1 - std::sqrt(distance2))/stroke.softness);
                        strength = fade*fade*(3 - 2*fade);
                    }
                    auto &weight = line[col-region.x];
                    weight = std::max(weight, static_cast<unsigned char>(std::lround(255*strength)));
                }
            }
            previous = point;
        }
        if (direct)
            continue;
        for (int row = 0; row < region.height; ++row) {
            if (row % 64 == 0)
                checkpoint(cancel);
            auto *dest = pixels.data() + size_t(row+region.y)*width + region.x;
            const auto *line = weights.ptr<unsigned char>(row);
            for (int col = 0; col < region.width; ++col)
                dest[col] = stroke.erase ? static_cast<unsigned char>((dest[col]*(255-line[col])+127)/255)
                                         : std::max(dest[col], line[col]);
        }
    }
}
}
RasterMask paint_stencil(const MaskSource &source, const CancelCheck &cancel) {
    if (source.repairs.empty())
        return {};
    validate_repairs(source.repairs);
    const auto &g = source.guide;
    if (g.width < 1 || g.height < 1 || size_t(g.width)*g.height > 64u*1024*1024)
        throw std::invalid_argument("Invalid paint dimensions");
    checkpoint(cancel);
    auto pixels = std::make_shared<std::vector<unsigned char>>(size_t(g.width)*g.height, 127);
    draw_repairs(g.width, g.height, *pixels, source.repairs, true, cancel);
    return {g.width, g.height, std::move(pixels)};
}
RasterMask apply_repairs(const RasterMask &base, std::span<const MaskRepair> repairs,
                         const std::function<bool()> &cancel) {
    if (repairs.empty())
        return base;
    validate_repairs(repairs);
    if (base.width < 1 || base.height < 1 || !base.pixels ||
        base.pixels->size() != size_t(base.width) * base.height)
        throw std::invalid_argument("Missing selection for repair");
    checkpoint(cancel);
    auto pixels = std::make_shared<std::vector<unsigned char>>(*base.pixels);
    draw_repairs(base.width, base.height, *pixels, repairs, false, cancel);
    return {base.width, base.height, std::move(pixels)};
}
void validate_feather(const MaskFeather &f) {
    if (!std::isfinite(f.start) || !std::isfinite(f.end) || f.start < -2000 || f.end > 2000 ||
        f.end < f.start ||
        (f.curve != "linear" && f.curve != "smooth" && f.curve != "hold" && f.curve != "taper"))
        throw std::invalid_argument("Invalid feather endpoints or falloff");
}
float feather_weight(float d, const MaskFeather &f) {
    if (f.end <= f.start)
        return float(d <= f.start);
    const float t = std::clamp((d - f.start) / (f.end - f.start), 0.f, 1.f);
    if (f.curve == "linear")
        return 1 - t;
    if (f.curve == "hold")
        return 1 - t * t;
    if (f.curve == "taper")
        return (1 - t) * (1 - t);
    return 1 - t * t * (3 - 2 * t);
}
struct MaskRefinement::Impl {
    MaskSource source;
    MaskEdgeSettings edges;
    cv::Mat binary, distance;
};
MaskRefinement::MaskRefinement() : impl_(std::make_unique<Impl>()) {}
MaskRefinement::~MaskRefinement() = default;
RasterMask refine_mask(const MaskSource &source, const MaskEdgeSettings &e, const MaskFeather &f,
                       const std::function<bool()> &cancel) {
    return MaskRefinement().refine(source, e, f, cancel);
}
RasterMask MaskRefinement::refine(const MaskSource &source, const MaskEdgeSettings &e, const MaskFeather &f,
                                  const std::function<bool()> &cancel) {
    validate_feather(f);
    const auto &g = source.guide;
    if (!source.logits || source.width < 1 || source.height < 1 || source.width > 1024 ||
        source.height > 1024 || source.logits->size() != size_t(source.width) * source.height || !g.pixels ||
        g.width < 1 || g.height < 1 || g.width > 16384 || g.height > 16384 ||
        size_t(g.width) * g.height > 64u * 1024 * 1024 || g.pixels->size() != size_t(g.width) * g.height ||
        !std::isfinite(e.hole_size) || e.hole_size < 0 || e.hole_size > 2000 || !std::isfinite(e.radius) ||
        e.radius < 1 || e.radius > 128 || !std::isfinite(e.amount) || e.amount < 0 || e.amount > 1)
        throw std::invalid_argument("Invalid mask refinement source/settings");
    checkpoint(cancel);
    auto &cache = *impl_;
    if (e.use_matte) {
        const auto &alpha = source.matte;
        if (!alpha.pixels || alpha.width != g.width || alpha.height != g.height ||
            alpha.pixels->size() != g.pixels->size())
            throw std::invalid_argument("Missing or mismatched AI refinement");
        // ViTMatte has already seen the edited mask. Repainting here would
        // replace the fractional boundary the network just estimated.
        const auto base = source.paint_input ? alpha : apply_repairs(alpha, source.repairs, cancel);
        return apply_repairs(base, source.matte_repairs, cancel);
    }
    cv::Mat binary;
    if (!cache.binary.empty() && cache.source == source && cache.edges == e)
        binary = cache.binary;
    else {
        cv::Mat scores(source.height, source.width, CV_32F, const_cast<float *>(source.logits->data()));
        cv::Mat p;
        cv::resize(scores, p, {g.width, g.height}, 0, 0, cv::INTER_LINEAR);
        // Preserve continuous model scores until they reach the photograph's resolution.
        p = p * .1f + .5f;
        cv::min(p, 1, p);
        cv::max(p, 0, p);
        if (source.paint_input && !source.repairs.empty()) {
            const auto paint = paint_stencil(source, cancel);
            for (int y = 0; y < g.height; ++y) {
                if (y % 64 == 0)
                    checkpoint(cancel);
                auto *row = p.ptr<float>(y);
                const auto *marks = paint.pixels->data() + size_t(y)*g.width;
                for (int x = 0; x < g.width; ++x)
                    if (marks[x] != 127)
                        row[x] = marks[x] == 255 ? 1.f : 0.f;
            }
        }
        binary = p > .5f;
        if (e.holes && e.hole_size > 0) {
            cv::Mat labels, stats, centers;
            const int count = cv::connectedComponentsWithStats(255 - binary, labels, stats, centers, 8);
            std::vector<bool> fill(count, false), exterior(count, false);
            for (int x = 0; x < labels.cols; ++x) {
                exterior[labels.at<int>(0, x)] = true;
                exterior[labels.at<int>(labels.rows - 1, x)] = true;
            }
            for (int y = 0; y < labels.rows; ++y) {
                exterior[labels.at<int>(y, 0)] = true;
                exterior[labels.at<int>(y, labels.cols - 1)] = true;
            }
            const float area = 3.14159265f * e.hole_size * e.hole_size / 4;
            for (int i = 1; i < count; ++i)
                fill[i] = !exterior[i] && stats.at<int>(i, cv::CC_STAT_AREA) <= area;
            for (int y = 0; y < p.rows; ++y) {
                if (y % 64 == 0)
                    checkpoint(cancel);
                auto *row = p.ptr<float>(y);
                const auto *label = labels.ptr<int>(y);
                for (int x = 0; x < p.cols; ++x)
                    if (fill[label[x]])
                        row[x] = 1;
            }
            binary = p > .5f;
        }
        checkpoint(cancel);
        if (e.refine && e.amount > 0 && source.has_reference) {
            cv::Mat guide8(g.height, g.width, CV_8U, const_cast<unsigned char *>(g.pixels->data()));
            // Fit local linear coefficients at bounded resolution, then evaluate them
            // against the original-resolution reference pixels (fast guided filtering).
            const double scale = std::min(1., 2048. / std::max(g.width, g.height));
            const cv::Size size(std::max(1, int(g.width * scale)), std::max(1, int(g.height * scale)));
            cv::Mat small8, i, small;
            cv::resize(guide8, small8, size, 0, 0, cv::INTER_AREA);
            small8.convertTo(i, CV_32F, 1. / 255);
            cv::resize(p, small, size, 0, 0, cv::INTER_AREA);
            const int r = std::max(1, int(std::lround(e.radius * scale)));
            const auto mi = mean(i, r), mp = mean(small, r);
            cv::Mat variance = mean(i.mul(i), r) - mi.mul(mi),
                    covariance = mean(i.mul(small), r) - mi.mul(mp);
            cv::max(variance, 0, variance);
            cv::Mat a, b, aa, bb;
            cv::divide(covariance, variance + .0004f, a);
            b = mp - a.mul(mi);
            cv::resize(mean(a, r), aa, p.size(), 0, 0, cv::INTER_LINEAR);
            cv::resize(mean(b, r), bb, p.size(), 0, 0, cv::INTER_LINEAR);
            cv::Mat outer, inner, band;
            const int bandRadius = int(std::ceil(e.radius));
            const auto kernel =
                cv::getStructuringElement(cv::MORPH_RECT, {2 * bandRadius + 1, 2 * bandRadius + 1});
            cv::dilate(binary, outer, kernel);
            cv::erode(binary, inner, kernel);
            band = outer != inner;
            for (int y = 0; y < p.rows; ++y) {
                if (y % 64 == 0)
                    checkpoint(cancel);
                auto *row = p.ptr<float>(y);
                const auto *av = aa.ptr<float>(y), *bv = bb.ptr<float>(y);
                const auto *gv = guide8.ptr<unsigned char>(y), *active = band.ptr<unsigned char>(y);
                for (int x = 0; x < p.cols; ++x)
                    if (active[x])
                        row[x] =
                            std::lerp(row[x], std::clamp(av[x] * gv[x] / 255.f + bv[x], 0.f, 1.f), e.amount);
            }
            binary = p > .5f;
        }
        checkpoint(cancel);
        cache = {source, e, binary, {}};
    }
    auto pixels = std::make_shared<std::vector<unsigned char>>(size_t(g.width) * g.height);
    const int inside = cv::countNonZero(binary);
    if (!f.enabled || (f.start == 0 && f.end == 0) || inside == 0 || size_t(inside) == pixels->size()) {
        std::memcpy(pixels->data(), binary.data, pixels->size());
    } else {
        if (cache.distance.empty()) {
            cv::Mat inner, outer;
            cv::distanceTransform(binary, inner, cv::DIST_L2, cv::DIST_MASK_PRECISE);
            cv::distanceTransform(255 - binary, outer, cv::DIST_L2, cv::DIST_MASK_PRECISE);
            for (int y = 0; y < g.height; ++y) {
                if (y % 64 == 0)
                    checkpoint(cancel);
                auto *b = outer.ptr<float>(y);
                const auto *a = inner.ptr<float>(y);
                for (int x = 0; x < g.width; ++x)
                    b[x] = a[x] > 0 ? .5f - a[x] : b[x] - .5f;
            }
            cache.distance = std::move(outer);
        }
        for (int y = 0; y < g.height; ++y) {
            if (y % 64 == 0)
                checkpoint(cancel);
            const auto *distance = cache.distance.ptr<float>(y);
            for (int x = 0; x < g.width; ++x) {
                (*pixels)[size_t(y) * g.width + x] =
                    static_cast<unsigned char>(std::lround(255 * feather_weight(distance[x], f)));
            }
        }
    }
    checkpoint(cancel);
    RasterMask result{g.width, g.height, pixels};
    return source.paint_input ? result : apply_repairs(result, source.repairs, cancel);
}
}

// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "rawdev/editor.hpp"
#include "rawdev/reconstruction.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <opencv2/core.hpp>

namespace rawdev {
namespace {
bool in_range(float value, float low, float high) {
    return std::isfinite(value) && value >= low && value <= high;
}
void validate_grade(const Grade &grade) {
    if (!in_range(grade.exposure, -10, 10) || !in_range(grade.saturation, 0, 2))
        throw std::invalid_argument("Exposure must be -10..10 stops and saturation 0..2");
}
std::array<int, 4> projected_bounds(const MaskShape &shape, MaskGeometry &geometry, int width, int height) {
    if (shape.invert || shape.points.empty())
        return {0, 0, width, height};
    auto points = shape.points;
    if (shape.kind == "rectangle") {
        const auto a = points.front(), b = points.back();
        points = {a, {b.x, a.y}, b, {a.x, b.y}};
    }
    double lx = width, ly = height, hx = 0, hy = 0;
    for (size_t i = 0; i < points.size(); ++i) {
        const auto a = points[i], b = points[(i + 1) % points.size()];
        const int steps = std::max(1, int(std::ceil(std::hypot(b.x - a.x, b.y - a.y) / 16)));
        for (int j = 0; j <= steps; ++j) {
            Coordinate p{std::lerp(double(a.x), double(b.x), double(j) / steps),
                         std::lerp(double(a.y), double(b.y), double(j) / steps)};
            if (shape.anchored)
                p = geometry.outof(shape.space, p);
            if (p[0] < -1e8 || !std::isfinite(p[0]) || !std::isfinite(p[1]))
                return {0, 0, width, height};
            lx = std::min(lx, p[0]);
            ly = std::min(ly, p[1]);
            hx = std::max(hx, p[0]);
            hy = std::max(hy, p[1]);
        }
    }
    return {std::clamp(int(std::floor(lx)) - 2, 0, width), std::clamp(int(std::floor(ly)) - 2, 0, height),
            std::clamp(int(std::ceil(hx)) + 2, 0, width), std::clamp(int(std::ceil(hy)) + 2, 0, height)};
}
void validate_flip(int flip) {
    if (flip < 0 || flip > 7)
        throw std::invalid_argument("Unsupported image orientation");
}
}
void check_cancelled(const CancelCheck &cancel) {
    if (cancel && cancel())
        throw Cancelled();
}
Size oriented_size(int w, int h, int flip) {
    validate_flip(flip);
    return (flip & 4) ? Size{h, w} : Size{w, h};
}
Point display_to_sensor(Point p, int w, int h, int flip) {
    validate_flip(flip);
    if (flip & 4)
        std::swap(p.x, p.y);
    if (flip & 1)
        p.x = w - p.x;
    if (flip & 2)
        p.y = h - p.y;
    return p;
}
Point sensor_to_display(Point p, int w, int h, int flip) {
    validate_flip(flip);
    if (flip & 1)
        p.x = w - p.x;
    if (flip & 2)
        p.y = h - p.y;
    if (flip & 4)
        std::swap(p.x, p.y);
    return p;
}
const EditLayer *Edits::findLayer(int id) const {
    for (const auto &layer : layers)
        if (layer.id == id)
            return &layer;
    return nullptr;
}
Edits Edits::stage(int id) const {
    Edits result = *this;
    result.layers.clear();
    if (id) {
        const auto *layer = findLayer(id);
        if (!layer)
            throw std::invalid_argument("Unknown editing layer");
        result.setStage(0, layer->adjustments);
    }
    return result;
}
void Edits::setStage(int id, const LayerAdjustments &adjustments) {
    if (!id) {
        static_cast<LayerAdjustments &>(*this) = adjustments;
        return;
    }
    for (auto &layer : layers)
        if (layer.id == id) {
            layer.adjustments = adjustments;
            return;
        }
    throw std::invalid_argument("Unknown editing layer");
}
void adapt_raw_controls(Edits &edits, RawLayout layout) {
    if (layout == RawLayout::Bayer)
        return;
    if (!algorithm_valid(edits.algorithm, layout) && algorithm_valid(edits.algorithm))
        edits.algorithm = demosaicers(layout).front().id;
    edits.raw_denoising.enabled = false;
    edits.dual.enabled = false;
    if (layout == RawLayout::Linear)
        edits.highlights = HighlightMode::None;
}
void validate_edits(const Edits &edits, int width, int height) {
    if (edits.layers.size() > 32)
        throw std::invalid_argument("Maximum 32 editing layers");
    std::set<int> layerIds;
    for (const auto &layer : edits.layers) {
        if (layer.id < 1 || layer.id > 1000000 || !layerIds.insert(layer.id).second || layer.name.size() > 256)
            throw std::invalid_argument("Invalid editing layer");
        const auto &a = layer.adjustments;
        validate_masks(a.masks, width, height);
        validate_adjustments(a.grade, a.white_balance, a.noise, a.sharpening, {}, {}, a.vignette, {});
        validate_defringe(a.defringe);
    }
    const auto maxAuthoredExtent = int64_t(std::max(width, height)) * 2; // A prior 2× pixel-shift grid.
    for (const auto &pixel : edits.pixels) {
        if (pixel.x < 0 || pixel.y < 0 || pixel.x >= maxAuthoredExtent || pixel.y >= maxAuthoredExtent ||
            (pixel.space.sampling_scale != 1 && pixel.space.sampling_scale != 2) ||
            !std::all_of(pixel.rgb.begin(), pixel.rgb.end(), [](float c) { return std::isfinite(c); }))
            throw std::invalid_argument("Invalid pixel edit");
        validate_flip(pixel.space.orientation);
        validate_adjustments({}, {}, {}, {}, pixel.space.lens, pixel.space.ca, {}, pixel.space.geometry);
    }
    validate_masks(edits.masks, width, height);
    validate_bracket(edits.bracket);
    validate_pixel_shift(edits.pixel_shift);
    validate_defringe(edits.defringe);
    validate_adjustments(edits.grade, edits.white_balance, edits.noise, edits.sharpening, edits.lens,
                         edits.ca, edits.vignette, edits.geometry);
    if (!std::isfinite(edits.output_peak_nits) || edits.output_peak_nits < 80 || edits.output_peak_nits > 10000)
        throw std::invalid_argument("Configured output peak must be between 80 and 10000 nits");
    validate_raw_detail(edits.raw_detail);
    if (!algorithm_valid(edits.dual.smooth_algorithm) || !std::isfinite(edits.dual.threshold) ||
        edits.dual.threshold < .001f || edits.dual.threshold > .25f)
        throw std::invalid_argument("Invalid dual demosaic settings");
    if (!algorithm_valid(edits.algorithm) && !algorithm_valid(edits.algorithm, RawLayout::XTrans) &&
        !algorithm_valid(edits.algorithm, RawLayout::Linear))
        throw std::invalid_argument("Unknown reconstruction algorithm");
    if (edits.raw_denoising.enabled && edits.raw_denoising.model && !algorithm_valid("rawnind"))
        throw std::invalid_argument("Unknown reconstruction algorithm");
    if (edits.highlights != HighlightMode::None && edits.highlights != HighlightMode::Inpaint &&
        edits.highlights != HighlightMode::WhiteCeiling)
        throw std::invalid_argument("Unknown highlight mode");
    if (edits.regions.size() > 128)
        throw std::invalid_argument("Maximum 128 regions per photograph");
    std::vector<int> ids;
    for (const auto &r : edits.regions) {
        if (r.id <= 0 || r.id > 1000000 || std::find(ids.begin(), ids.end(), r.id) != ids.end())
            throw std::invalid_argument("Invalid or duplicate region ID");
        ids.push_back(r.id);
        if ((r.mode != "rgb" && r.mode != "chroma" && r.mode != "cleanup") ||
            !in_range(r.chroma_scale, .5f, 32))
            throw std::invalid_argument("Invalid RAW refinement mode or chroma scale");
        if (!r.mask.points.empty()) {
            validate_mask(r.mask, width, height);
            if (r.mask.kind != "rectangle" && r.mask.kind != "polygon")
                throw std::invalid_argument("RAW refinement requires a rectangle or polygon");
        }
        if (r.mask.points.empty() && !r.polygon.empty()) {
            MaskShape s;
            s.kind = "polygon";
            s.points = r.polygon;
            validate_mask(s, width, height);
            for (const auto &p : r.polygon)
                if (p.x < r.x || p.y < r.y || p.x > r.x + r.width || p.y > r.y + r.height)
                    throw std::invalid_argument("RAW mask polygon lies outside its bounds");
        }
        if (r.x < 0 || r.y < 0 || r.width <= 0 || r.height <= 0 || r.width > width || r.height > height ||
            r.x > width - r.width || r.y > height - r.height || !algorithm_valid(r.algorithm) ||
            !in_range(r.strength, 0, 1) || !in_range(r.feather, 0, 1000))
            throw std::invalid_argument("Invalid region bounds, algorithm, strength or feather");
    }
}
float region_weight(const Region &r, double x, double y) {
    if (!r.enabled || x < r.x || y < r.y || x >= r.x + r.width || y >= r.y + r.height)
        return 0;
    if (!r.polygon.empty()) {
        return r.strength * polygon_weight(r.polygon, float(x), float(y), r.feather);
    }
    if (r.feather == 0)
        return r.strength;
    const double radius = std::min(double(r.feather), std::min(r.width, r.height) * 0.5);
    const double distance = std::min({x - r.x, y - r.y, r.x + r.width - x, r.y + r.height - y});
    const float t = static_cast<float>(std::clamp(distance / radius, 0.0, 1.0));
    return r.strength * t * t * (3 - 2 * t);
}
nlohmann::json edits_to_json(const Edits &edits, bool omit_mask_payloads, std::vector<RasterMask> *planes) {
    validate_edits(edits);
    const auto store = [planes](const RasterMask &plane) {
        const auto found = std::find(planes->begin(), planes->end(), plane);
        const size_t index = size_t(found - planes->begin());
        if (found == planes->end())
            planes->push_back(plane);
        return index;
    };
    const auto encodeStage = [&](const LayerAdjustments &adjustments) {
        nlohmann::json masks = nlohmann::json::array();
        std::vector<RasterMask> guides;
        for (auto group : adjustments.masks) {
            std::vector<int> refs;
            std::vector<nlohmann::json> images;
            for (auto &shape : group.shapes) {
                if (omit_mask_payloads) {
                    shape.source = {};
                    shape.raster = {};
                }
                if (planes) {
                    auto &entry = images.emplace_back();
                    if (shape.raster.pixels) {
                        entry["coverage"] = store(shape.raster);
                        shape.raster = {};
                    }
                    if (shape.source.guide.pixels) {
                        entry["guide"] = store(shape.source.guide);
                        shape.source.guide = {};
                    }
                    if (shape.source.matte.pixels) {
                        entry["matte"] = store(shape.source.matte);
                        entry["matte_radius"] = shape.source.matte_radius;
                        shape.source.matte = {};
                    }
                    continue;
                }
                int ref = -1;
                if (shape.source.logits) {
                    auto found = std::find(guides.begin(), guides.end(), shape.source.guide);
                    ref = int(found - guides.begin());
                    if (found == guides.end())
                        guides.push_back(shape.source.guide);
                    shape.source.guide = {};
                }
                refs.push_back(ref);
            }
            auto value = nlohmann::json(group);
            for (size_t i = 0; i < images.size(); ++i)
                if (!images[i].is_null())
                    value["shapes"][i]["planes"] = std::move(images[i]);
            for (size_t i = 0; i < refs.size(); ++i)
                if (refs[i] >= 0) {
                    value["shapes"][i]["source"]["guide"] = nullptr;
                    value["shapes"][i]["source"]["guide_ref"] = refs[i];
                }
            masks.push_back(std::move(value));
        }
        return nlohmann::json{{"grade", adjustments.grade},
                              {"white_balance", adjustments.white_balance},
                              {"noise", adjustments.noise},
                              {"sharpening", adjustments.sharpening},
                              {"defringe", adjustments.defringe},
                              {"vignette", adjustments.vignette},
                              {"masks", std::move(masks)}, {"mask_guides", std::move(guides)}};
    };
    auto result = encodeStage(edits);
    for (const auto &layer : edits.layers) {
        auto value = encodeStage(layer.adjustments);
        value.update({{"id", layer.id}, {"name", layer.name}, {"enabled", layer.enabled}, {"locked", layer.locked}});
        result["layers"].push_back(std::move(value));
    }
    nlohmann::json regions = nlohmann::json::array();
    for (const auto &r : edits.regions)
        regions.push_back({{"id", r.id},
                           {"rect", {r.x, r.y, r.width, r.height}},
                           {"algorithm", r.algorithm},
                           {"strength", r.strength},
                           {"feather", r.feather},
                           {"enabled", r.enabled},
                           {"polygon", r.polygon},
                           {"mode", r.mode},
                           {"chroma_scale", r.chroma_scale},
                           {"mask", r.mask.points.empty() ? nlohmann::json() : nlohmann::json(r.mask)}});
    result.update({
        {"algorithm", edits.algorithm},
        {"highlights", edits.highlights == HighlightMode::None ? "none" : edits.highlights == HighlightMode::WhiteCeiling ? "white" : "inpaint"},
        {"raw_detail", edits.raw_detail},
        {"raw_denoising", edits.raw_denoising},
        {"output_peak_nits", edits.effective_output_peak()}, // Legacy readers use zero for direct rendering.
        {"configured_output_peak_nits", edits.output_peak_nits},
        {"dual_demosaic", edits.dual},
        {"lens", edits.lens},
        {"ca", edits.ca},
        {"geometry", edits.geometry},
        {"bracket", edits.bracket},
        {"pixel_shift", edits.pixel_shift},
        {"local_enabled", edits.local_enabled},
        {"pixels", edits.pixels},
        {"regions", std::move(regions)}});
    return result;
}
Edits edits_from_json(const nlohmann::json &j, std::span<const RasterMask> planes) {
    Edits result;
    result.algorithm = j.at("algorithm").get<std::string>();
    const auto mode = j.at("highlights").get<std::string>();
    if (mode != "none" && mode != "inpaint" && mode != "white")
        throw std::invalid_argument("Unknown highlight mode");
    result.highlights = mode == "none" ? HighlightMode::None : mode == "white" ? HighlightMode::WhiteCeiling : HighlightMode::Inpaint;
    result.grade = j.at("grade").get<Grade>();
    // Older projects used straight segments; retain their exact rendering.
    if (!j.at("grade").contains("curves") || (!j.at("grade")["curves"].contains("smooth") &&
                                              !j.at("grade")["curves"].contains("interpolation")))
        result.grade.curves.interpolation = CurveInterpolation::Linear;
    result.white_balance = j.value("white_balance", WhiteBalance{});
    if (j.contains("raw_detail")) {
        const auto &raw = j.at("raw_detail");
        if (!raw.is_object())
            throw std::invalid_argument("Invalid RAW detail settings");
        for (const char *name : {"dcb_iterations", "lmmse_iterations"})
            if (raw.contains(name) && !raw.at(name).is_number_integer())
                throw std::invalid_argument("Demosaic passes must be integers");
    }
    result.dual = j.value("dual_demosaic", DualDemosaic{});
    const float activePeak = j.value("output_peak_nits", 0.f);
    result.output_rolloff = activePeak != 0;
    result.output_peak_nits = result.output_rolloff ? activePeak : j.value("configured_output_peak_nits", 1000.f);
    result.raw_detail = j.value("raw_detail", RawDetail{});
    if (j.contains("raw_denoising")) {
        result.raw_denoising = j.at("raw_denoising").get<RawDenoising>();
    } else {
        // 1.2.0 used the global algorithm ID for the model, with RCD as its blend endpoint.
        const bool model = result.algorithm == "rawnind";
        result.raw_denoising.enabled = model || result.raw_detail.mosaic_strength > 0;
        result.raw_denoising.model = model || !result.raw_denoising.enabled;
        result.raw_denoising.separate_color =
            result.raw_detail.rawnind_color != result.raw_detail.rawnind_strength;
        if (model)
            result.algorithm = "rcd";
    }
    result.noise = j.value("noise", NoiseReduction{});
    result.sharpening = j.value("sharpening", Sharpening{});
    result.lens = j.value("lens", LensCorrection{});
    // Existing projects used Lensfun. Preserve their pixels until the user
    // explicitly selects the new embedded-first mode.
    if (j.contains("lens") && !j["lens"].contains("source"))
        result.lens.source = "profiles";
    result.ca = j.value("ca", ChromaticAberration{});
    result.defringe = j.value("defringe", Defringe{});
    if (j.contains("defringe") && j["defringe"].contains("radius") &&
        !j["defringe"]["radius"].is_number_integer())
        throw std::invalid_argument("Fringe width must be an integer");
    if (j.at("grade").contains("curves") && j["grade"]["curves"].contains("amount") &&
        j["grade"]["curves"]["amount"].size() != 4)
        throw std::invalid_argument("Curves require four channel strengths");
    result.vignette = j.value("vignette", Vignette{});
    result.geometry = j.value("geometry", Geometry{});
    if (j.contains("pixels")) {
        const auto validCoordinate = [](const nlohmann::json &v) {
            return v.is_number_integer() && v.get<double>() >= 0 &&
                   v.get<double>() <= std::numeric_limits<int>::max();
        };
        for (const auto &pixel : j.at("pixels"))
            if (!validCoordinate(pixel.at("x")) || !validCoordinate(pixel.at("y")) ||
                pixel.at("rgb").size() != 3)
                throw std::invalid_argument("Pixel edits require integer coordinates and three RGB channels");
        result.pixels = j.at("pixels").get<std::vector<PixelEdit>>();
    }
    result.bracket = j.value("bracket", BracketSettings{});
    result.pixel_shift = j.value("pixel_shift", PixelShiftSettings{});
    if (j.contains("pixel_shift"))
        for (const char *key : {"scale", "reference"})
            if (j["pixel_shift"].contains(key) && !j["pixel_shift"][key].is_number_integer())
                throw std::invalid_argument("Pixel-shift scale/reference must be integers");
    if (j.contains("bracket") && j["bracket"].contains("reference") &&
        !j["bracket"]["reference"].is_number_integer())
        throw std::invalid_argument("Bracket reference must be an integer");
    result.local_enabled = j.value("local_enabled", true);
    const auto resolve = [planes](const nlohmann::json &ref) -> RasterMask {
        if (!ref.is_number_unsigned() || ref.get<uint64_t>() >= planes.size())
            throw std::invalid_argument("Invalid project mask image reference");
        return planes[ref.get<size_t>()];
    };
    const auto decodeMasks = [&lens = result.lens, &ca = result.ca, &resolve](const nlohmann::json &j, LayerAdjustments &result) {
        if (j.contains("masks")) {
            const auto &masks = j.at("masks");
            if (!masks.is_array() || masks.size() > 32)
                throw std::invalid_argument("Invalid mask set list");
            const auto idValid = [](const nlohmann::json &v) {
                return v.is_number_integer() && v.get<double>() >= 1 && v.get<double>() <= 1000000;
            };
            for (const auto &group : masks) {
                if (!idValid(group.at("id")) || !group.at("shapes").is_array() || group.at("shapes").size() > 64)
                    throw std::invalid_argument("Invalid mask set structure");
                for (const auto &shape : group.at("shapes"))
                    if (!idValid(shape.at("id")) || !shape.at("points").is_array() ||
                        shape.at("points").size() > 512)
                        throw std::invalid_argument("Invalid mask structure");
            }
            result.masks = masks.get<std::vector<MaskGroup>>();
            std::vector<RasterMask> guides;
            if (j.contains("mask_guides")) {
                const auto &pool = j.at("mask_guides");
                if (!pool.is_array() || pool.size() > 64)
                    throw std::invalid_argument("Invalid selection reference pool");
                guides = pool.get<std::vector<RasterMask>>();
            }
            for (size_t g = 0; g < result.masks.size(); ++g)
                for (size_t i = 0; i < result.masks[g].shapes.size(); ++i) {
                    const auto &value = masks[g]["shapes"][i];
                    if (value.contains("planes")) {
                        auto &shape = result.masks[g].shapes[i];
                        const auto &refs = value.at("planes");
                        if (shape.kind != "raster" || !refs.is_object() || shape.raster.pixels ||
                            shape.source.guide.pixels || shape.source.matte.pixels ||
                            (value.contains("source") && value["source"].contains("guide_ref")))
                            throw std::invalid_argument("Conflicting project mask data");
                        shape.raster = resolve(refs.at("coverage"));
                        if (shape.source.logits)
                            shape.source.guide = resolve(refs.at("guide"));
                        if (refs.contains("matte")) {
                            shape.source.matte = resolve(refs.at("matte"));
                            const auto &radius = refs.at("matte_radius");
                            if (!radius.is_number_integer() || radius < 1 || radius > 256)
                                throw std::invalid_argument("Invalid project matte radius");
                            shape.source.matte_radius = radius.get<int>();
                        }
                    } else if (value.contains("source") && value["source"].is_object() &&
                        value["source"].contains("guide_ref")) {
                        const auto &ref = value["source"]["guide_ref"];
                        if (!ref.is_number_integer() || ref.get<int>() < 0 ||
                            size_t(ref.get<int>()) >= guides.size())
                            throw std::invalid_argument("Invalid selection reference index");
                        result.masks[g].shapes[i].source.guide = guides[ref.get<size_t>()];
                    }
                }
            for (size_t g = 0; g < result.masks.size(); ++g)
                for (size_t i = 0; i < result.masks[g].shapes.size(); ++i)
                    if (!masks[g]["shapes"][i].contains("anchored")) {
                        auto &shape = result.masks[g].shapes[i];
                        shape.anchored = true;
                        shape.space = {lens, ca, {}, 0};
                    }
        }
    };
    decodeMasks(j, result);
    if (j.contains("layers")) {
        const auto &stack = j.at("layers");
        if (!stack.is_array() || stack.size() > 32)
            throw std::invalid_argument("Invalid editing layer stack");
        for (const auto &item : stack) {
            if (!item.at("id").is_number_integer() || item.at("id") < 1 || item.at("id") > 1000000)
                throw std::invalid_argument("Invalid layer ID");
            EditLayer layer;
            layer.id = item.at("id").get<int>();
            layer.name = item.at("name").get<std::string>();
            layer.enabled = item.at("enabled").get<bool>();
            layer.locked = item.value("locked", false);
            auto &a = layer.adjustments;
            a.grade = item.at("grade").get<Grade>();
            a.white_balance = item.at("white_balance").get<WhiteBalance>();
            a.noise = item.at("noise").get<NoiseReduction>();
            a.sharpening = item.at("sharpening").get<Sharpening>();
            a.defringe = item.at("defringe").get<Defringe>();
            a.vignette = item.at("vignette").get<Vignette>();
            decodeMasks(item, a);
            result.layers.push_back(std::move(layer));
        }
    }
    if ((j.contains("noise") && j["noise"].contains("radius") && !j["noise"]["radius"].is_number_integer()) ||
        (j.contains("geometry") && j["geometry"].contains("quarter_turns") &&
         !j["geometry"]["quarter_turns"].is_number_integer()))
        throw std::invalid_argument("Radius and quarter turns must be integers");
    if (j.at("grade").contains("curves") && j["grade"]["curves"].contains("channels") &&
        j["grade"]["curves"]["channels"].size() != 4)
        throw std::invalid_argument("Curves require master, red, green and blue channels");
    const auto &regions = j.at("regions");
    if (!regions.is_array() || regions.size() > 128)
        throw std::invalid_argument("Invalid region list");
    for (const auto &item : regions) {
        Region r;
        const auto integer = [](const nlohmann::json &value, int maximum) {
            if (!value.is_number_integer())
                throw std::invalid_argument("Region coordinates/IDs must be integers");
            double n = value.get<double>();
            if (n < 0 || n > maximum)
                throw std::invalid_argument("Region integer out of range");
            return static_cast<int>(n);
        };
        r.id = integer(item.at("id"), 1000000);
        const auto &rect = item.at("rect");
        if (!rect.is_array() || rect.size() != 4)
            throw std::invalid_argument("Invalid region rectangle");
        r.x = integer(rect[0], 30000);
        r.y = integer(rect[1], 30000);
        r.width = integer(rect[2], 30000);
        r.height = integer(rect[3], 30000);
        r.algorithm = item.at("algorithm").get<std::string>();
        r.strength = item.at("strength").get<float>();
        r.feather = item.at("feather").get<float>();
        r.enabled = item.at("enabled").get<bool>();
        r.polygon = item.value("polygon", std::vector<MaskPoint>{});
        r.mode = item.value("mode", std::string("rgb"));
        r.chroma_scale = item.value("chroma_scale", 2.0f);
        if (item.contains("mask") && !item["mask"].is_null())
            r.mask = item["mask"].get<MaskShape>();
        else if (!item.contains("mask")) {
            r.mask.id = r.id;
            r.mask.kind = r.polygon.empty() ? "rectangle" : "polygon";
            r.mask.points = r.polygon.empty()
                                ? std::vector<MaskPoint>{{float(r.x), float(r.y)},
                                                         {float(r.x + r.width), float(r.y + r.height)}}
                                : r.polygon;
            r.mask.anchored = true;
            r.mask.space = {result.lens, result.ca, {}, 0};
        }
        result.regions.push_back(r);
    }
    validate_edits(result);
    return result;
}
Session::Session(RawFrame frame) : frame_(std::make_shared<RawFrame>(std::move(frame))) {}
void Session::load(const std::filesystem::path &path, const CancelCheck &cancel) {
    check_cancelled(cancel);
    auto frame = std::make_shared<RawFrame>(decode(path));
    check_cancelled(cancel);
    frame_ = std::move(frame);
    pixel_shift_data_.reset();
    pixel_shift_key_.reset();
    bracket_frames_.clear();
    bracket_inputs_.clear();
    bracket_algorithm_.clear();
    bracket_key_.reset();
    reset_processing();
    ++counters_.decodes;
}
void Session::load_bracket(const std::vector<std::filesystem::path> &paths, const CancelCheck &cancel) {
    validate_bracket({}, paths.size());
    std::vector<std::shared_ptr<RawFrame>> frames;
    for (const auto &path : paths) {
        check_cancelled(cancel);
        frames.push_back(std::make_shared<RawFrame>(decode(path)));
    }
    validate_bracket_sources(frames);
    check_cancelled(cancel);
    frame_ = frames[bracket_reference(frames, {})];
    pixel_shift_data_.reset();
    pixel_shift_key_.reset();
    bracket_frames_ = std::move(frames);
    bracket_inputs_.clear();
    bracket_algorithm_.clear();
    bracket_key_.reset();
    reset_processing();
    counters_.decodes += unsigned(paths.size());
}
void Session::load_pixel_shift(const std::vector<std::filesystem::path> &paths,
                               const std::filesystem::path &cache_root, const CancelCheck &cancel,
                               const PixelShiftProgress &progress) {
    auto data = PixelShiftData::load(paths, cache_root, cancel, progress);
    check_cancelled(cancel);
    frame_ = std::make_shared<RawFrame>(data->canvas(1));
    pixel_shift_data_ = std::move(data);
    pixel_shift_key_.reset();
    bracket_frames_.clear();
    bracket_inputs_.clear();
    bracket_algorithm_.clear();
    bracket_key_.reset();
    reset_processing();
    counters_.decodes += unsigned(paths.size());
}
void Session::reset_processing(bool keep_rawnind) {
    if (!keep_rawnind)
        rawnind_basis_.reset();
    pixel_key_.clear();
    pixel_input_.reset();
    pixel_output_.reset();
    mask_cache_.reset();
    mask_space_.reset();
    cleanup_.reset();
    cleanup_base_.reset();
    cleanup_prefix_.clear();
    masked_.reset();
    layered_.reset();
    mask_input_.reset();
    mask_key_.reset();
    bracket_reports_.clear();
    dual_base_.reset();
    dual_detail_.reset();
    dual_smooth_.reset();
    reconstruction_cache_.clear();
    working_keys_.clear();
    composition_key_.reset();
    composed_.reset();
    optical_key_.reset();
    optical_map_.reset();
    details_.reset();
    color_.reset();
    geometry_.reset();
    details_input_.reset();
    color_input_.reset();
    geometry_input_.reset();
    details_key_.reset();
    color_key_.reset();
    geometry_key_.reset();
}
const RawFrame &Session::frame() const {
    if (!frame_)
        throw std::logic_error("No photograph loaded");
    return *frame_;
}
std::string Session::reconstruction_key(const std::string &algorithm, HighlightMode mode) const {
    return pixel_shift_data_ ? std::string("pixel-shift")
                             : algorithm + (mode == HighlightMode::None ? ":none" : mode == HighlightMode::WhiteCeiling ? ":white" : ":inpaint");
}
std::shared_ptr<const Image> Session::cached_image(const std::string &key, bool corrected) {
    const auto it = std::find_if(
        reconstruction_cache_.begin(), reconstruction_cache_.end(),
        [&](const CachedImage &entry) { return entry.key == key && entry.corrected == corrected; });
    if (it == reconstruction_cache_.end())
        return {};
    reconstruction_cache_.splice(reconstruction_cache_.begin(), reconstruction_cache_, it);
    return it->image;
}
void Session::cache_image(const std::string &key, bool corrected, const std::shared_ptr<const Image> &image) {
    constexpr size_t bytesBudget = 1152ull * 1024 * 1024;
    const size_t bytes = image->pixels.size() * sizeof(Rgb);
    const size_t slots = std::clamp(bytesBudget / bytes, size_t(1), size_t(3));
    reconstruction_cache_.push_front({key, corrected, image});
    const auto priority = [&](const CachedImage &item) {
        const bool primary = item.key == working_keys_.front();
        if (item.corrected == working_optics_) {
            if (primary)
                return 3;
            if (std::find(working_keys_.begin(), working_keys_.end(), item.key) != working_keys_.end())
                return 2;
        }
        return primary ? 1 : 0;
    };
    while (reconstruction_cache_.size() > slots) {
        auto oldest = reconstruction_cache_.rbegin(), victim = oldest;
        for (auto it = oldest; it != reconstruction_cache_.rend(); ++it)
            if (priority(*it) < priority(*victim))
                victim = it;
        reconstruction_cache_.erase(std::prev(victim.base()));
    }
}
std::shared_ptr<const Image> Session::reconstruction(const std::string &algorithm, HighlightMode mode,
                                                     const CancelCheck &cancel) {
    check_cancelled(cancel);
    StageClock timing(timings);
    const auto key = reconstruction_key(algorithm,mode);
    if (auto cached = cached_image(key,false)) {
        timing.mark("Demosaic / bracket: " + algorithm, true);
        return cached;
    }
    std::shared_ptr<const Image> image;
    if (frame().layout == RawLayout::Linear && bracket_frames_.empty()) {
        image = frame().linear;
        if (!image || image->width != frame().width || image->height != frame().height)
            throw std::runtime_error("Missing linear RAW pixels");
    } else if (pixel_shift_data_) {
        if (!pixel_shift_key_)
            throw std::logic_error("Pixel-shift settings not initialized");
        auto result = pixel_shift_data_->reconstruct(*pixel_shift_key_, cancel, pixel_shift_progress);
        image = result.image;
        frame_->metadata["pixel_shift"] = std::move(result.report);
        ++counters_.pixel_shift_merges;
    } else if (!bracket_frames_.empty()) {
        if (!bracket_key_)
            throw std::logic_error("Bracket settings not initialized");
        if (bracket_algorithm_ != algorithm) {
            bracket_inputs_.assign(bracket_frames_.size(), {});
            bracket_algorithm_ = algorithm;
        }
        const auto reference = bracket_reference(bracket_frames_, *bracket_key_);
        for (std::size_t i = 0; i < bracket_frames_.size(); ++i) {
            if (!bracket_key_->enabled && int(i) != reference)
                continue;
            if (!bracket_inputs_[i]) {
                check_cancelled(cancel);
                bracket_inputs_[i] =
                    std::make_shared<Image>(reconstruct(*bracket_frames_[i], algorithm, HighlightMode::None, raw_detail_key_, cancel));
                ++counters_.reconstructions;
            }
        }
        auto inputs = bracket_inputs_;
        for (auto &input : inputs)
            if (!input)
                input = inputs[reference];
        const auto merged = merge_bracket(bracket_frames_, inputs, *bracket_key_, cancel);
        image = merged.image;
        bracket_reports_[algorithm] = merged.report;
        counters_.bracket_merges += bracket_key_->enabled;
    } else {
        image = std::make_shared<Image>(
            reconstruct(frame(), algorithm, mode, raw_detail_key_, cancel, nullptr, &rawnind_basis_));
        ++counters_.reconstructions;
    }
    validate_finite(*image);
    timing.mark("Demosaic / bracket: " + algorithm);
    cache_image(key,false,image);
    check_cancelled(cancel);
    return image;
}
std::shared_ptr<const Image> Session::compose(const Edits &edits, const CancelCheck &cancel) {
    check_cancelled(cancel);
    const auto layout = frame().layout;
    // A caller using ordinary Bayer defaults can still compose a newly opened RAW.
    if (layout != RawLayout::Bayer && algorithm_valid(edits.algorithm)) {
        auto adapted = edits;
        adapt_raw_controls(adapted, layout);
        return compose(adapted, cancel);
    }
    if (!algorithm_valid(edits.algorithm, layout))
        throw std::invalid_argument("Reconstruction algorithm does not match the RAW sensor");
    if (layout != RawLayout::Bayer &&
        (edits.raw_denoising.enabled || edits.dual.enabled || !edits.regions.empty()))
        throw std::invalid_argument("Bayer cleanup, dual demosaicing and local reconstruction require Bayer RAW");
    if (layout == RawLayout::Linear && edits.highlights != HighlightMode::None)
        throw std::invalid_argument("Sensor highlight reconstruction requires mosaic data");
    if (pixel_shift_data_) {
        validate_pixel_shift(edits.pixel_shift, pixel_shift_data_->size());
        if (edits.highlights != HighlightMode::None || !edits.regions.empty())
            throw std::invalid_argument(
                "Pixel-shift sources use fusion settings instead of single-frame demosaicing "
                "regions/highlight inpainting; normal adjustment masks remain available");
        if (!pixel_shift_key_ || *pixel_shift_key_ != edits.pixel_shift) {
            frame_ = std::make_shared<RawFrame>(pixel_shift_data_->canvas(edits.pixel_shift.scale));
            reset_processing();
            pixel_shift_key_ = edits.pixel_shift;
        }
    }
    if (!bracket_frames_.empty()) {
        validate_bracket(edits.bracket, bracket_frames_.size());
        if (edits.highlights != HighlightMode::None)
            throw std::invalid_argument(
                "Bracket merging uses captured highlight data; turn off single-frame highlight inpainting");
        if (!bracket_key_ || *bracket_key_ != edits.bracket) {
            frame_ = bracket_frames_[bracket_reference(bracket_frames_, edits.bracket)];
            reset_processing();
            bracket_key_ = edits.bracket;
        }
    }
    validate_edits(edits, frame().width, frame().height);
    if (edits.dual.enabled && (pixel_shift_data_ || !bracket_frames_.empty()))
        throw std::invalid_argument("Dual demosaicing requires a single Bayer RAW");
    const RawDetail rawDetail = pixel_shift_data_ ? RawDetail{} : edits.active_raw_detail();
    if (raw_detail_key_ != rawDetail) {
        reset_processing(rawDetail.mosaic_strength == raw_detail_key_.mosaic_strength &&
                         rawDetail.rawnind_texture == raw_detail_key_.rawnind_texture);
        bracket_algorithm_.clear();
        bracket_inputs_.clear();
        raw_detail_key_ = rawDetail;
    }
    StageClock validation_time(timings);
    const auto maskSpace = std::make_pair(edits.lens, edits.ca);
    if (!mask_cache_ || mask_space_ != maskSpace) {
        mask_cache_ = std::make_unique<MaskCoverageCache>(frame(), edits.lens, edits.ca);
        mask_space_ = maskSpace;
    }
    mask_cache_->prune(edits.masks);
    const bool validation_cached = mask_cache_->validate(edits.masks, cancel);
    validation_time.mark("Mask overlap validation", validation_cached);
    Edits key;
    key.algorithm = edits.primary_algorithm();
    key.highlights = edits.highlights;
    key.dual = edits.dual.enabled && !pixel_shift_data_ && bracket_frames_.empty() ? edits.dual : DualDemosaic{};
    key.regions = edits.local_enabled ? edits.regions : std::vector<Region>{};
    key.lens = edits.lens;
    key.ca = edits.ca;
    if (!edits.lens.enabled && !edits.ca.enabled) {
        key.lens = {};
        key.ca = {};
    }
    if (composition_key_ && *composition_key_ == key) {
        validation_time.mark("RAW composition", true);
        return composed_;
    }
    working_optics_ = edits.lens.enabled || edits.ca.enabled;
    working_keys_ = {reconstruction_key(edits.primary_algorithm(), edits.highlights)};
    if (key.dual.enabled)
        working_keys_.push_back(reconstruction_key(key.dual.smooth_algorithm, edits.highlights));
    bool hasCleanup = false;
    for (const auto &region : key.regions)
        if (region.enabled && region.strength > 0) {
            if (region.mode == "cleanup")
                hasCleanup = true;
            else
                working_keys_.push_back(reconstruction_key(region.algorithm, edits.highlights));
        }
    if (rawnind_basis_ && std::none_of(working_keys_.begin(), working_keys_.end(),
                                       [](const std::string &k) { return k.starts_with("rawnind:"); }))
        rawnind_basis_.reset();
    if (!hasCleanup) {
        cleanup_.reset();
        cleanup_base_.reset();
        cleanup_prefix_.clear();
    }
    const auto optics_key = std::make_pair(key.lens, key.ca);
    if ((edits.lens.enabled || edits.ca.enabled) && (!optical_key_ || *optical_key_ != optics_key)) {
        reconstruction_cache_.remove_if([](const CachedImage &entry){return entry.corrected;});
        auto previous = optical_key_;
        if (previous)
            previous->first.vignetting_strength = key.lens.vignetting_strength;
        if (!previous || *previous != optics_key) {
            auto geometry = key.lens;
            geometry.vignetting_strength = 1;
            optical_map_ = OpticalMap(geometry, key.ca, frame(), cancel);
        }
        optical_key_ = optics_key;
    }
    const auto reconstruct_corrected = [&](const std::string &algorithm) {
        const auto name = reconstruction_key(algorithm, edits.highlights);
        if (working_optics_)
            if (auto corrected = cached_image(name, true))
                return corrected;
        auto source = reconstruction(algorithm, edits.highlights, cancel);
        if (!working_optics_)
            return source;
        StageClock optics_time(timings);
        const float strength = edits.lens.vignetting_strength;
        auto corrected = hardware_optics_
            ? hardware_optics_(source, *optical_map_, frame(), strength, cancel)
            : std::make_shared<const Image>(optical_map_->correct(*source, frame(), strength,
                                                edits.lens.enabled && edits.lens.vignetting, cancel));
        optics_time.mark("Optics: " + algorithm, false, bool(hardware_optics_));
        cache_image(name,true,corrected);
        ++counters_.optical_corrections;
        return corrected;
    };
    auto base = reconstruct_corrected(edits.primary_algorithm());
    const bool dual = key.dual.enabled && key.dual.smooth_algorithm != edits.primary_algorithm();
    if (dual) {
        auto smooth = reconstruct_corrected(key.dual.smooth_algorithm);
        if (dual_detail_.lock() != base || dual_smooth_.lock() != smooth || dual_threshold_ != key.dual.threshold) {
            auto blended =
                std::make_shared<Image>(blend_demosaic(*base, *smooth, key.dual.threshold, cancel));
            dual_detail_ = base;
            dual_smooth_ = smooth;
            dual_threshold_ = key.dual.threshold;
            dual_base_ = std::move(blended);
        }
        base = dual_base_;
    } else {
        dual_detail_.reset();
        dual_smooth_.reset();
        dual_base_.reset();
    }
    bool changes = false;
    for (const auto &r : key.regions)
        changes |= r.enabled && r.strength > 0 &&
                   (dual || r.mode == "cleanup" || r.algorithm != edits.primary_algorithm());
    std::shared_ptr<Image> composite;
    if (changes) {
        composite = std::make_shared<Image>(*base);
        std::vector<Region> prefix;
        MaskGeometry maskGeometry(frame(), {edits.lens, edits.ca, {}, 0});
        for (const auto &r : key.regions) {
            if (!r.enabled || r.strength == 0)
                continue;
            std::shared_ptr<const Image> alternative;
            StageClock region_time(timings);
            if (r.mode == "cleanup") {
                if (!cleanup_ || cleanup_base_.lock() != base || cleanup_prefix_ != prefix ||
                    cleanup_scale_ != r.chroma_scale) {
                    cleanup_ =
                        std::make_shared<const Image>(suppress_chroma(*composite, r.chroma_scale, cancel));
                    cleanup_base_ = base;
                    cleanup_prefix_ = prefix;
                    cleanup_scale_ = r.chroma_scale;
                }
                alternative = cleanup_;
            } else
                alternative = reconstruct_corrected(r.algorithm);
            auto shape = r.mask;
            shape.feather = r.feather;
            if (shape.kind == "rectangle" && shape.points.size() == 2)
                shape.feather =
                    std::min(shape.feather, .5f * std::min(std::abs(shape.points[1].x - shape.points[0].x),
                                                           std::abs(shape.points[1].y - shape.points[0].y)));
            shape.enabled = r.enabled;
            shape.opacity = 1;
            const auto field = shape.anchored ? maskGeometry.field(shape.space, cancel) : nullptr;
            const auto bounds = shape.points.empty()
                                    ? std::array<int, 4>{r.x, r.y, r.x + r.width, r.y + r.height}
                                    : projected_bounds(shape, maskGeometry, frame().width, frame().height);
            const auto [left, top, right, bottom] = bounds;
            cv::parallel_for_(cv::Range(top, bottom), [&](const cv::Range &rows) {
                for (int y = rows.start; y < rows.end; ++y) {
                    check_cancelled(cancel);
                    for (int x = left; x < right; ++x) {
                        const auto i = static_cast<std::size_t>(y) * frame().width + x;
                        const float weight =
                            shape.points.empty()
                                ? region_weight(r, x + 0.5, y + 0.5)
                                : r.strength * projected_mask_weight(shape, x + .5f, y + .5f, field.get());
                        const auto target = r.mode == "chroma"
                                                ? replace_chroma(composite->pixels[i], alternative->pixels[i])
                                                : alternative->pixels[i];
                        if (weight == 1)
                            composite->pixels[i] = target;
                        else if (weight > 0)
                            for (int c = 0; c < 3; ++c)
                                composite->pixels[i][c] =
                                    std::lerp(composite->pixels[i][c], target[c], weight);
                    }
                }
            });
            region_time.mark("RAW region " + std::to_string(r.id) + " / " + r.mode);
            prefix.push_back(r);
        }
    }
    check_cancelled(cancel);
    composed_ = composite ? composite : base;
    composition_key_ = std::move(key);
    if (!bracket_frames_.empty())
        frame_->metadata["exposure_bracket"] = bracket_reports_.at(edits.primary_algorithm());
    ++counters_.compositions;
    return composed_;
}
std::shared_ptr<const Image> Session::prepare(const Edits &edits, const CancelCheck &cancel) {
    auto image = compose(edits, cancel);
    StageClock timing(timings);
    const auto previous = counters_.detail_passes;
    if (edits.noise.active() ||
        (edits.sharpening.enabled && (edits.sharpening.amount != 0 || edits.sharpening.clarity != 0))) {
        const auto key = std::make_pair(edits.noise, edits.sharpening);
        if (details_input_ != image || !details_key_ || *details_key_ != key) {
            details_ =
                std::make_shared<const Image>(apply_details(*image, edits.noise, edits.sharpening, cancel));
            details_input_ = image;
            details_key_ = key;
            ++counters_.detail_passes;
        }
        image = details_;
    }
    timing.mark("Detail filters", previous == counters_.detail_passes);
    return image;
}
MaskSpace pixel_space(const Edits &edits, const RawFrame &frame) {
    return {edits.lens, edits.ca, edits.geometry, frame.metadata.value("orientation_libraw", 0), sampling_scale(frame)};
}
std::vector<LocatedPixel> locate_pixels(const Edits &edits, const RawFrame &frame, Size storage, int orientation) {
    std::vector<LocatedPixel> result;
    const auto current = pixel_space(edits, frame);
    std::optional<MaskGeometry> mapping;
    const auto size = oriented_size(storage.width, storage.height, orientation);
    for (int i = 0; i < int(edits.pixels.size()); ++i) {
        const auto &pixel = edits.pixels[i];
        Coordinate p{pixel.x + .5, pixel.y + .5};
        if (current != pixel.space) {
            if (!mapping)
                mapping.emplace(frame, current);
            p = mapping->outof(pixel.space, p);
        }
        if (!(p[0] >= 0 && p[0] < size.width && p[1] >= 0 && p[1] < size.height))
            continue;
        const auto q = display_to_sensor({std::floor(p[0]) + .5, std::floor(p[1]) + .5}, storage.width,
                                         storage.height, orientation);
        result.push_back({int(q.x), int(q.y), i});
    }
    return result;
}
std::shared_ptr<const Image> apply_pixel_edits(std::shared_ptr<const Image> image, const Edits &edits,
                                               const RawFrame &frame, int orientation) {
    if (edits.pixels.empty())
        return image;
    const auto sites = locate_pixels(edits, frame, {image->width, image->height}, orientation);
    if (sites.empty())
        return image;
    auto output = std::make_shared<Image>(*image);
    for (const auto &site : sites)
        output->pixels[size_t(site.y) * output->width + site.x] = edits.pixels[site.index].rgb;
    return output;
}
std::shared_ptr<const Image> Session::develop(const Edits &edits, const CancelCheck &cancel) {
    auto image = prepare(edits, cancel);
    StageClock timing(timings);
    const auto previous = counters_;
    const auto color_key = std::make_tuple(edits.grade, edits.white_balance, edits.vignette, edits.defringe);
    if (color_input_ != image || !color_key_ || *color_key_ != color_key) {
        const bool neutral_wb =
            !edits.white_balance.enabled ||
            (edits.white_balance.kelvin == 0 && edits.white_balance.temperature == 0 &&
             edits.white_balance.tint == 0 && edits.white_balance.neutral_gains == Rgb{1, 1, 1});
        if (grade_identity(edits.grade) && neutral_wb && !edits.defringe.enabled &&
            (!edits.vignette.enabled || edits.vignette.amount == 0))
            color_ = image;
        else {
            color_ = std::make_shared<const Image>(apply_color(
                *image, edits.grade, edits.white_balance, edits.vignette, frame(), cancel, edits.defringe));
            ++counters_.color_passes;
        }
        color_input_ = image;
        color_key_ = color_key;
    }
    timing.mark("Global color", previous.color_passes == counters_.color_passes);
    image = color_;
    const bool masks_cached = mask_input_ == image && mask_key_ && *mask_key_ == edits.masks;
    if (!edits.masks.empty()) {
        if (mask_input_ != image || !mask_key_ || *mask_key_ != edits.masks) {
            masked_ = std::make_shared<const Image>(apply_masks(*image, edits.masks, frame(), cancel,
                                                                composed_.get(), edits.lens, edits.ca,
                                                                mask_cache_.get()));
            mask_input_ = image;
            mask_key_ = edits.masks;
        }
        image = masked_;
    } else {
        masked_.reset();
        mask_input_.reset();
        mask_key_.reset();
    }
    timing.mark("Local masks", edits.masks.empty() || masks_cached);
    layered_.reset();
    for (const auto &layer : edits.layers) {
        if (!layer.enabled)
            continue;
        check_cancelled(cancel);
        const auto &a = layer.adjustments;
        const auto source = image;
        if (a.noise.active() || a.sharpening.enabled)
            image = std::make_shared<Image>(apply_details(*image, a.noise, a.sharpening, cancel));
        image = std::make_shared<Image>(apply_color(*image, a.grade, a.white_balance, a.vignette,
                                                    frame(), cancel, a.defringe));
        if (!a.masks.empty())
            image = std::make_shared<Image>(apply_masks(*image, a.masks, frame(), cancel, source.get(),
                                                        edits.lens, edits.ca));
        layered_ = image;
        timing.mark("Layer " + layer.name);
    }
    if (geometry_active(edits.geometry)) {
        if (geometry_input_ != image || !geometry_key_ || *geometry_key_ != edits.geometry) {
            geometry_ = std::make_shared<const Image>(apply_geometry(
                *image, edits.geometry, frame().metadata.value("orientation_libraw", 0), cancel));
            geometry_input_ = image;
            geometry_key_ = edits.geometry;
            ++counters_.geometry_passes;
        }
        image = geometry_;
    }
    timing.mark("Output geometry", previous.geometry_passes == counters_.geometry_passes);
    if (edits.pixels.empty()) {
        pixel_key_.clear();
        pixel_output_.reset();
        pixel_input_.reset();
    } else {
        const auto space = pixel_space(edits, frame());
        if (pixel_input_ != image || pixel_key_ != edits.pixels || pixel_space_ != space) {
            pixel_output_ = apply_pixel_edits(image, edits, frame(), output_orientation(edits));
            pixel_input_ = image;
            pixel_key_ = edits.pixels;
            pixel_space_ = space;
        }
        image = pixel_output_;
    }
    check_cancelled(cancel);
    return image;
}
float Session::sample_curve(const Edits &edits, int group, int channel, int x, int y,
                            const CancelCheck &cancel) {
    const auto input = prepare(edits, cancel);
    if (!group)
        return curve_input_at(*input, edits.grade, edits.white_balance, edits.vignette, edits.defringe,
                              frame(), x, y, channel, cancel);
    develop(edits, cancel);
    MaskCurveProbe probe{group, channel, x, y};
    apply_masks(*color_, edits.masks, frame(), cancel, composed_.get(), edits.lens, edits.ca,
                mask_cache_.get(), &probe);
    if (!probe.sampled)
        throw std::runtime_error("The local adjustment set is no longer available");
    return probe.value;
}
int Session::output_orientation(const Edits &edits) const {
    return geometry_active(edits.geometry) ? 0 : frame().metadata.value("orientation_libraw", 0);
}
Preview Session::preview(const Image &composed, const Grade &grade, const View &view,
                         const CancelCheck &cancel, int orientation) const {
    validate_grade(grade);
    if (!std::isfinite(view.zoom) || view.zoom < 0.005 || view.zoom > max_pixel_zoom || !std::isfinite(view.center_x) ||
        !std::isfinite(view.center_y) || std::abs(view.center_x) > 60000 || std::abs(view.center_y) > 60000)
        throw std::invalid_argument("Invalid viewport");
    const auto flip = orientation >= 0 ? orientation : frame().metadata.value("orientation_libraw", 0);
    const auto size = oriented_size(composed.width, composed.height, flip);
    Preview result(view.width, view.height);
    const double left = view.center_x - view.width / (2 * view.zoom);
    const double top = view.center_y - view.height / (2 * view.zoom);
    for (int py = 0; py < view.height; ++py) {
        check_cancelled(cancel);
        for (int px = 0; px < view.width; ++px) {
            const auto out = static_cast<std::size_t>(py) * view.width + px;
            if (view.zoom >= 1) {
                // No interpolation at 100% and above: exact pixel inspection.
                const auto dx = static_cast<int>(std::floor(left + (px + 0.5) / view.zoom));
                const auto dy = static_cast<int>(std::floor(top + (py + 0.5) / view.zoom));
                if (dx < 0 || dy < 0 || dx >= size.width || dy >= size.height)
                    continue;
                const auto p = display_to_sensor({dx + 0.5, dy + 0.5}, composed.width, composed.height, flip);
                result.image.pixels[out] = grade_pixel(
                    composed.pixels[static_cast<std::size_t>(p.y) * composed.width + static_cast<int>(p.x)],
                    grade);
                result.alpha[out] = 255;
            } else {
                // Area average in scene-linear RGB. All alternatives use the
                // same sampling footprint, including non-integer fit scales.
                auto p = display_to_sensor({left + px / view.zoom, top + py / view.zoom}, composed.width,
                                           composed.height, flip);
                auto q = display_to_sensor({left + (px + 1) / view.zoom, top + (py + 1) / view.zoom},
                                           composed.width, composed.height, flip);
                const double x0 = std::clamp(std::min(p.x, q.x), 0.0, double(composed.width));
                const double x1 = std::clamp(std::max(p.x, q.x), 0.0, double(composed.width));
                const double y0 = std::clamp(std::min(p.y, q.y), 0.0, double(composed.height));
                const double y1 = std::clamp(std::max(p.y, q.y), 0.0, double(composed.height));
                const double area = (x1 - x0) * (y1 - y0);
                if (area <= 0)
                    continue;
                std::array<double, 3> sum{};
                for (int y = static_cast<int>(y0); y < static_cast<int>(std::ceil(y1)); ++y)
                    for (int x = static_cast<int>(x0); x < static_cast<int>(std::ceil(x1)); ++x) {
                        const double weight = (std::min(x + 1.0, x1) - std::max(double(x), x0)) *
                                              (std::min(y + 1.0, y1) - std::max(double(y), y0));
                        const auto &v = composed.pixels[static_cast<std::size_t>(y) * composed.width + x];
                        for (int c = 0; c < 3; ++c)
                            sum[c] += v[c] * weight;
                    }
                Rgb value{};
                for (int c = 0; c < 3; ++c)
                    value[c] = static_cast<float>(sum[c] / area);
                result.image.pixels[out] = grade_pixel(value, grade);
                result.alpha[out] = static_cast<unsigned char>(
                    std::lround(std::min(1.0, area * view.zoom * view.zoom) * 255));
            }
        }
    }
    return result;
}
Image Session::export_image(const Image &composed, const Grade &grade, const CancelCheck &cancel,
                            int orientation) const {
    validate_grade(grade);
    const auto flip = orientation >= 0 ? orientation : frame().metadata.value("orientation_libraw", 0);
    const auto size = oriented_size(composed.width, composed.height, flip);
    Image result(size.width, size.height);
    for (int y = 0; y < size.height; ++y) {
        check_cancelled(cancel);
        for (int x = 0; x < size.width; ++x) {
            const auto p = display_to_sensor({x + 0.5, y + 0.5}, composed.width, composed.height, flip);
            result.pixels[static_cast<std::size_t>(y) * size.width + x] = grade_pixel(
                composed.pixels[static_cast<std::size_t>(p.y) * composed.width + static_cast<int>(p.x)],
                grade);
        }
    }
    return result;
}
}

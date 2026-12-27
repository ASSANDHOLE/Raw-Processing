// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once

#include <array>
#include <cstddef>
#include <filesystem>
#include <span>
#ifdef __APPLE__
#include <memory_resource>
#endif
#include <vector>
#include <nlohmann/json.hpp>

namespace rawdev {
using Rgb = std::array<float, 3>;
using Matrix3 = std::array<std::array<double, 3>, 3>;

struct Image {
    int width{};
    int height{};
#ifdef __APPLE__
    std::pmr::vector<Rgb> pixels;
    Image(int width, int height, std::pmr::memory_resource *storage);
#else
    std::vector<Rgb> pixels;
#endif
    Image(int width, int height);
};

// All Image values are scene-linear BT.2020, D65. Negative and >1 values are valid.
std::size_t pixel_count(int width, int height);
Rgb transform(const Matrix3& matrix, const Rgb& value);
Rgb srgb_to_rec2020(const Rgb& value);
Rgb rec2020_to_srgb(const Rgb& value);
// Apply to linear RGB in output primaries before its transfer function.
Rgb output_highlights(Rgb rgb, float peak_ratio, bool hdr);
void apply_exposure(Image& image, float stops);
Image blend(const Image& base, const Image& alternative, std::span<const float> mask, float strength);
void validate_finite(const Image& image);
nlohmann::json statistics(const Image& image);
nlohmann::json difference(const Image& a, const Image& b);
// Explicit SDR diagnostic: linear Rec.2020 -> linear sRGB -> clamp -> sRGB OETF.
// No tone mapping, auto brightness or mutation of the processing image.
void write_preview(const std::filesystem::path& path, const Image& image, int max_edge = 1600);
void write_exr(const std::filesystem::path& path, const Image& image, const nlohmann::json& provenance);
Image read_exr(const std::filesystem::path& path);
}

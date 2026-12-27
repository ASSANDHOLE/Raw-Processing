// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "rawdev/image.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <opencv2/core/utility.hpp>
#include <stdexcept>

namespace rawdev {
std::size_t pixel_count(int width, int height) {
    if (width <= 0 || height <= 0 || width > 30000 || height > 30000 ||
        static_cast<std::size_t>(width) * height > 150000000)
        throw std::invalid_argument("Invalid or unsupported image dimensions (limit: 150 MP)");
    return static_cast<std::size_t>(width) * height;
}
Image::Image(int w, int h) : width(w), height(h), pixels(pixel_count(w, h)) {}
#ifdef __APPLE__
Image::Image(int w, int h, std::pmr::memory_resource *storage)
    : width(w), height(h), pixels(pixel_count(w, h), storage) {}
#endif

Rgb transform(const Matrix3& matrix, const Rgb& value) {
    Rgb result{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            result[r] += static_cast<float>(matrix[r][c] * value[c]);
    return result;
}
Rgb srgb_to_rec2020(const Rgb& v) {
    // Derived from the BT.709 and BT.2020 primary chromaticities, both D65.
    constexpr Matrix3 m{{{0.627403896, 0.329283038, 0.043313066},
                         {0.069097289, 0.919540395, 0.011362316},
                         {0.016391439, 0.088013308, 0.895595253}}};
    return transform(m, v);
}
Rgb output_highlights(Rgb rgb, float peak_ratio, bool hdr) {
    if (peak_ratio <= 0)
        return rgb;
    const float peak = hdr ? peak_ratio : 1.f;
    const float knee = hdr && peak > 1.f ? std::max(1.f, .8f * peak) : .8f * peak;
    const float brightest = std::max({rgb[0], rgb[1], rgb[2]});
    if (brightest <= knee)
        return rgb;
    const float excess = brightest - knee, span = peak - knee;
    const float gain = (knee + span * (excess / (span + excess))) / brightest;
    for (auto &channel : rgb)
        channel *= gain;
    return rgb;
}
Rgb rec2020_to_srgb(const Rgb& v) {
    constexpr Matrix3 m{{{1.660491002, -0.587641139, -0.072849863},
                         {-0.124550475, 1.132899897, -0.008349423},
                         {-0.018150763, -0.100578898, 1.118729661}}};
    return transform(m, v);
}
void apply_exposure(Image& image, float stops) {
    if (!std::isfinite(stops) || stops < -20 || stops > 20)
        throw std::invalid_argument("Exposure must be finite and between -20 and 20 stops");
    const float scale = std::exp2(stops);
    for (auto& pixel : image.pixels)
        for (auto& channel : pixel) channel *= scale;
}
Image blend(const Image& base, const Image& alternative, std::span<const float> mask, float strength) {
    if (base.width != alternative.width || base.height != alternative.height ||
        mask.size() != base.pixels.size() || !std::isfinite(strength) || strength < 0 || strength > 1)
        throw std::invalid_argument("Incompatible blend dimensions or strength");
    Image result(base.width, base.height);
    for (std::size_t i = 0; i < mask.size(); ++i) {
        if (!std::isfinite(mask[i]) || mask[i] < 0 || mask[i] > 1)
            throw std::invalid_argument("Mask values must be finite and in [0,1]");
        const float weight = mask[i] * strength;
        // Preserve endpoint bits, including pixels outside the selection.
        if (weight == 0) result.pixels[i] = base.pixels[i];
        else if (weight == 1) result.pixels[i] = alternative.pixels[i];
        else for (int c = 0; c < 3; ++c)
            result.pixels[i][c] = std::lerp(base.pixels[i][c], alternative.pixels[i][c], weight);
    }
    return result;
}
void validate_finite(const Image& image) {
    if (image.pixels.size() != pixel_count(image.width, image.height))
        throw std::invalid_argument("Image dimensions differ from its pixel buffer");
    cv::parallel_for_(cv::Range(0, image.height), [&](const cv::Range& rows) {
        const auto first = image.pixels.begin() + size_t(rows.start) * image.width;
        const auto end = image.pixels.begin() + size_t(rows.end) * image.width;
        if (!std::all_of(first, end, [](const Rgb& p) {
                return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
            }))
            throw std::runtime_error("Processing produced non-finite RGB");
    }, 8);
}
nlohmann::json statistics(const Image& image) {
    std::array<double, 3> sum{}, lo{}, hi{};
    lo.fill(std::numeric_limits<double>::infinity());
    hi.fill(-std::numeric_limits<double>::infinity());
    std::size_t above = 0, below = 0;
    for (const auto& p : image.pixels) for (int c = 0; c < 3; ++c) {
        if (!std::isfinite(p[c])) throw std::runtime_error("Processing produced non-finite RGB");
        sum[c] += p[c]; lo[c] = std::min(lo[c], double(p[c])); hi[c] = std::max(hi[c], double(p[c]));
        above += p[c] > 1; below += p[c] < 0;
    }
    for (auto& v : sum) v /= static_cast<double>(image.pixels.size());
    return {{"width", image.width}, {"height", image.height}, {"min_rgb", lo}, {"max_rgb", hi},
            {"mean_rgb", sum}, {"samples_above_one", above}, {"samples_below_zero", below}, {"all_finite", true}};
}
nlohmann::json difference(const Image& a, const Image& b) {
    if (a.width != b.width || a.height != b.height) throw std::invalid_argument("Difference dimensions differ");
    double sum = 0, sum2 = 0, maximum = 0;
    std::size_t changed = 0;
    for (std::size_t i = 0; i < a.pixels.size(); ++i) {
        bool different = false;
        for (int c = 0; c < 3; ++c) {
            if (!std::isfinite(a.pixels[i][c]) || !std::isfinite(b.pixels[i][c]))
                throw std::runtime_error("Cannot compare non-finite values");
            double d = std::abs(double(a.pixels[i][c]) - b.pixels[i][c]);
            sum += d; sum2 += d * d; maximum = std::max(maximum, d); different |= d > 0;
        }
        changed += different;
    }
    double count = 3.0 * static_cast<double>(a.pixels.size());
    return {{"mean_absolute_error", sum / count}, {"rmse", std::sqrt(sum2 / count)},
            {"max_absolute_error", maximum}, {"changed_pixels", changed}};
}
void write_preview(const std::filesystem::path& path, const Image& image, int max_edge) {
    if (max_edge < 1) throw std::invalid_argument("Invalid preview size");
    const int step = std::max(1, (std::max(image.width, image.height) + max_edge - 1) / max_edge);
    const int width = (image.width + step - 1) / step, height = (image.height + step - 1) / step;
    std::ofstream stream(path, std::ios::binary);
    stream.exceptions(std::ios::badbit | std::ios::failbit);
    stream << "P6\n# SDR sRGB diagnostic; explicit clipping; box-filtered preview\n" << width << ' ' << height << "\n255\n";
    for (int y = 0; y < image.height; y += step) for (int x = 0; x < image.width; x += step) {
        Rgb value{};
        int count = 0;
        for (int sy = y; sy < std::min(y + step, image.height); ++sy)
            for (int sx = x; sx < std::min(x + step, image.width); ++sx) {
                auto& p = image.pixels[static_cast<std::size_t>(sy) * image.width + sx];
                for (int c = 0; c < 3; ++c) value[c] += p[c];
                ++count;
            }
        for (auto& v : value) v /= count;
        value = rec2020_to_srgb(value);
        for (float v : value) {
            v = std::clamp(v, 0.0f, 1.0f);
            v = v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
            stream.put(static_cast<char>(std::lround(v * 255)));
        }
    }
    stream.close();
}
}

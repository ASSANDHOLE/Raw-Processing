// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "rawdev/patch_denoise.hpp"
#include "rawdev/editor.hpp"
#include <algorithm>
#include <cmath>
#include <opencv2/core.hpp>

namespace rawdev {
namespace {
constexpr float floor_y = .0064f;
float luma(const Rgb &p) {
    return .2627f * p[0] + .6780f * p[1] + .0593f * p[2];
}
// A signed square-root brightness transform tames shot noise in bright areas.
// The chroma denominator has a floor to keep deep shadows and negative RGB finite.
cv::Vec4f guide(const Rgb &p) {
    const float y = luma(p), s = std::sqrt(std::abs(y) + floor_y);
    const float v = y / (s + .08f);
    return {v, (p[0] - y) / s, (p[2] - y) / s, v};
}
Rgb finish(const Rgb &p, const cv::Vec4f &v, const NoiseReduction &n) {
    const auto orig = guide(p);
    const float old = luma(p), y = v[3] == orig[0] ? old : v[3] * (std::abs(v[3]) + .16f);
    const float s = std::sqrt(std::abs(y) + floor_y);
    const float r = y + s * std::lerp(orig[1], v[1], n.chroma);
    const float b = y + s * std::lerp(orig[2], v[2], n.chroma);
    return {r, (y - .2627f * r - .0593f * b) / .6780f, b};
}
constexpr int offsets[]{-6, -3, -1, 0, 1, 3, 6};
constexpr float kernel[]{1, 4, 6, 4, 1};

// Directional consistency distinguishes an eyelash or repeating fine line from isotropic grain.
float structure(const float tensor[3], float invY) {
    const float trace = tensor[0] + tensor[2];
    const float diff = tensor[0] - tensor[2];
    const float coherence = std::sqrt((diff * diff + 4 * tensor[1] * tensor[1]) / (trace * trace + 1e-16f));
    return std::clamp((coherence - .16f) * 1.7f, 0.f, 1.f) * trace / (trace + .4f / invY);
}
void add_gradient(float tensor[3], float dx, float dy) {
    tensor[0] += dx * dx;
    tensor[1] += dx * dy;
    tensor[2] += dy * dy;
}
void match_patches(const cv::Mat &in, cv::Mat &out, const Rgb &inv, const NoiseReduction &n,
                   const std::function<bool()> &cancel) {
    cv::Mat distances(in.size(), CV_32FC2), shape(in.size(), CV_32FC4);
    out.setTo(0);
    constexpr int pad = patch_search_halo;
    for (int y = pad; y < in.rows - pad; ++y) {
        auto *weights = shape.ptr<cv::Vec4f>(y);
        for (int x = pad; x < in.cols - pad; ++x) {
            float tensor[3]{};
            for (int j = -4; j <= 4; j += 2)
                for (int i = -4; i <= 4; i += 2) {
                    const int sx = x + i, sy = y + j;
                    add_gradient(tensor, in.ptr<cv::Vec4f>(sy)[sx + 1][3] - in.ptr<cv::Vec4f>(sy)[sx - 1][3],
                                 in.ptr<cv::Vec4f>(sy + 1)[sx][3] - in.ptr<cv::Vec4f>(sy - 1)[sx][3]);
                }
            const float coherence = structure(tensor, inv[0]);
            const float xx = tensor[0] - tensor[2], xy = 2 * tensor[1];
            const float scale = .5f * coherence / std::max(std::hypot(xx, xy), 1e-8f);
            // Penalize displacements across the dominant gradient while allowing matches along it.
            weights[x] = {coherence, .5f * coherence + scale * xx, scale * xy, .5f * coherence - scale * xx};
        }
    }
    for (int dy : offsets) {
        check_cancelled(cancel);
        for (int dx : offsets) {
            if (dx == 0 && dy == 0)
                continue;
            // One distance image per displacement; adjacent patches reuse these distances.
            for (int y = pad - 1; y < in.rows - pad + 1; ++y) {
                const auto *a = in.ptr<cv::Vec4f>(y), *b = in.ptr<cv::Vec4f>(y + dy);
                auto *d = distances.ptr<cv::Vec2f>(y);
                for (int x = pad - 1; x < in.cols - pad + 1; ++x) {
                    const auto diff = b[x + dx] - a[x];
                    d[x] = {diff[0] * diff[0] * inv[0] +
                                .18f * (diff[1] * diff[1] * inv[1] + diff[2] * diff[2] * inv[2]),
                            diff[3] * diff[3] * inv[0]};
                }
            }
            const float spatial = 1.f / (1.f + .025f * (dx * dx + dy * dy));
            for (int y = pad; y < in.rows - pad; ++y) {
                const auto *center = distances.ptr<cv::Vec2f>(y), *up = distances.ptr<cv::Vec2f>(y - 1),
                           *down = distances.ptr<cv::Vec2f>(y + 1);
                const auto *a = in.ptr<cv::Vec4f>(y), *b = in.ptr<cv::Vec4f>(y + dy);
                auto *sum = out.ptr<cv::Vec4f>(y);
                for (int x = pad; x < in.cols - pad; ++x) {
                    const auto parts = (2 * center[x] + center[x - 1] + center[x + 1] + up[x] + down[x]) / 6;
                    const auto shapeAt = shape.ptr<cv::Vec4f>(y)[x];
                    const float distance = parts[0] + (1.5f + 22.f * shapeAt[0]) * parts[1];
                    const float excess = .6f * std::max(0.f, distance - 1.5f);
                    const float across =
                        std::max(0.f, dx * dx * shapeAt[1] + 2 * dx * dy * shapeAt[2] + dy * dy * shapeAt[3]);
                    const float weight = spatial / ((1 + excess * excess) * (1 + .65f * across));
                    for (int c = 0; c < 3; ++c)
                        sum[x][c] += weight * (b[x + dx][c] - a[x][c]);
                    sum[x][3] += weight;
                }
            }
        }
    }
    for (int y = patch_search_halo; y < out.rows - patch_search_halo; ++y) {
        auto *row = out.ptr<cv::Vec4f>(y);
        const auto *orig = in.ptr<cv::Vec4f>(y);
        for (int x = patch_search_halo; x < out.cols - patch_search_halo; ++x) {
            const auto delta = row[x] * (1.f / (1 + row[x][3]));
            row[x] = {orig[x][0] + delta[0], orig[x][1] + delta[1], orig[x][2] + delta[2],
                      orig[x][0] +
                          n.luminance * (1 - .75f * n.detail * shape.ptr<cv::Vec4f>(y)[x][0]) * delta[0]};
        }
    }
}
// Accumulate only the selected fraction of each brightness band in alpha. This lets
// medium-scale smoothing operate independently of how much fine texture was retained.
void broader_band(const cv::Mat &in, cv::Mat &out, int border, int spacing, float amount, const Rgb &inv) {
    for (int y = border; y < in.rows - border; ++y) {
        auto *dst = out.ptr<cv::Vec4f>(y);
        for (int x = border; x < in.cols - border; ++x) {
            const auto center = in.ptr<cv::Vec4f>(y)[x];
            const float rel = .032f * (std::abs(center[0]) + .08f);
            const float iy = 1.f / std::max(1.15f / inv[0], rel * rel);
            float total = 0, delta = 0;
            float local[5][5];
            for (int j = -2; j <= 2; ++j) {
                const auto *row = in.ptr<cv::Vec4f>(y + j * spacing);
                for (int i = -2; i <= 2; ++i) {
                    const auto diff = row[x + i * spacing] - center;
                    local[j + 2][i + 2] = diff[0];
                    const float d = diff[0] * diff[0] * iy +
                                    .05f * (diff[1] * diff[1] * inv[1] + diff[2] * diff[2] * inv[2]);
                    const float weight = kernel[i + 2] * kernel[j + 2] / (1 + d * d);
                    total += weight;
                    delta += weight * diff[0];
                }
            }
            const float step = delta / total;
            float tensor[3]{};
            for (int j = 1; j <= 3; ++j)
                for (int i = 1; i <= 3; ++i)
                    add_gradient(tensor, local[j][i + 1] - local[j][i - 1],
                                 local[j + 1][i] - local[j - 1][i]);
            const float strength = amount * (1.f - .85f * structure(tensor, inv[0]));
            dst[x] = {center[0] + step, center[1], center[2], center[3] + strength * step};
        }
    }
}
}
Rgb estimate_patch_noise(const Image &im, const std::function<bool()> &cancel) {
    Rgb result{.001f, .002f, .002f};
    if (im.width < 5 || im.height < 5)
        return result;
    std::array<std::vector<float>, 3> samples;
    const int nx = std::min(96, im.width - 4), ny = std::min(96, im.height - 4);
    for (int j = 0; j < ny; ++j) {
        check_cancelled(cancel);
        const int y = 2 + int((j + .5) * (im.height - 4) / ny);
        for (int i = 0; i < nx; ++i) {
            const int x = 2 + int((i + .5) * (im.width - 4) / nx);
            const auto at = [&](int dx, int dy) {
                return guide(im.pixels[size_t(y + dy) * im.width + x + dx]);
            };
            const auto diff = at(-1, -1) + at(1, 1) - at(1, -1) - at(-1, 1);
            for (int c = 0; c < 3; ++c)
                samples[c].push_back(std::abs(diff[c]));
        }
    }
    for (int c = 0; c < 3; ++c) {
        auto &s = samples[c];
        auto middle = s.begin() + s.size() / 2;
        std::nth_element(s.begin(), middle, s.end());
        // MAD of the mixed difference (four samples) in the stabilized domain.
        result[c] = std::clamp(.7413f * *middle, result[c], c == 0 ? .15f : .4f);
    }
    return result;
}
Rgb patch_inverse_variances(Rgb sigma, const NoiseReduction &n) {
    for (int c = 0; c < 3; ++c) {
        const float h = sigma[c] * (c == 0 ? 1.65f : 1.85f) *
                        std::exp2(2.f * (.5f - (c == 0 ? n.detail : n.chroma_detail)));
        sigma[c] = 1.f / (h * h);
    }
    return sigma;
}
Image patch_denoise(const Image &input, const NoiseReduction &n, const std::function<bool()> &cancel) {
    const auto inv = patch_inverse_variances(estimate_patch_noise(input, cancel), n);
    Image result(input.width, input.height);
    const int pad = patch_search_halo + (n.coarse > 0 ? patch_scale_halo : 0);
    constexpr int rows = 96;
    cv::parallel_for_(cv::Range(0, (input.height + rows - 1) / rows), [&](const cv::Range &range) {
        for (int band = range.start; band < range.end; ++band) {
            const int top = band * rows, height = std::min(rows, input.height - top);
            cv::Mat a(height + 2 * pad, input.width + 2 * pad, CV_32FC4), b(a.size(), a.type());
            for (int y = 0; y < a.rows; ++y) {
                const int sy = cv::borderInterpolate(y + top - pad, input.height, cv::BORDER_REFLECT_101);
                auto *row = a.ptr<cv::Vec4f>(y);
                for (int x = 0; x < a.cols; ++x) {
                    const int sx = cv::borderInterpolate(x - pad, input.width, cv::BORDER_REFLECT_101);
                    row[x] = guide(input.pixels[size_t(sy) * input.width + sx]);
                }
            }
            // Patch means retain coherent, low-contrast lines at a better SNR than individual samples.
            for (int y = 1; y < a.rows - 1; ++y) {
                auto *row = a.ptr<cv::Vec4f>(y);
                for (int x = 1; x < a.cols - 1; ++x) {
                    float mean = 0;
                    for (int j = -1; j <= 1; ++j)
                        for (int i = -1; i <= 1; ++i)
                            mean += (2 - std::abs(i)) * (2 - std::abs(j)) * a.ptr<cv::Vec4f>(y + j)[x + i][0];
                    row[x][3] = mean / 16.f;
                }
            }
            match_patches(a, b, inv, n, cancel);
            if (n.coarse > 0) {
                check_cancelled(cancel);
                broader_band(b, a, patch_search_halo + 4, 2, n.coarse, inv);
                broader_band(a, b, pad, 4, n.coarse, inv);
            }
            for (int y = 0; y < height; ++y) {
                const auto *row = b.ptr<cv::Vec4f>(y + pad) + pad;
                for (int x = 0; x < input.width; ++x) {
                    const size_t pos = size_t(top + y) * input.width + x;
                    result.pixels[pos] = finish(input.pixels[pos], row[x], n);
                }
            }
        }
    });
    return result;
}
}

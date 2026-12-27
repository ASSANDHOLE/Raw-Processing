// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "rawnind.hpp"
#include <algorithm>
#include <cmath>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

namespace rawdev {
namespace {
float y_of(const Rgb &p) {
    return .2627f * p[0] + .6780f * p[1] + .0593f * p[2];
}
int reflect(int x, int size) {
    const int period = 2 * (size - 1);
    x %= period;
    if (x < 0)
        x += period;
    return std::min(x, period - x);
}
float smooth_unit(float t) {
    t = std::clamp(t, 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}
}

Image predict_rawnind(const RawFrame &frame, const CancelCheck &cancel) {
    constexpr int tile = 512, halo = 64, core = tile - 2 * halo, out = tile * 2;
    int rx = -1, ry = -1;
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x)
            if (frame.cfa[y][x] == 0) {
                rx = x;
                ry = y;
            }
    if (rx < 0 || frame.cfa[1 - ry][1 - rx] != 2 || frame.cfa[ry][1 - rx] != 1 || frame.cfa[1 - ry][rx] != 1)
        throw std::invalid_argument("RawNIND requires a Bayer mosaic");
    const auto whites = prepared_phase_whites(frame);
    const int w = frame.width, h = frame.height, pw = (w + rx + 1) / 2, ph = (h + ry + 1) / 2;
    Image prediction(w, h);
    std::vector<float> input(4 * tile * tile), output(3 * out * out);
    for (int y = 0; y < ph; y += core) {
        for (int x = 0; x < pw; x += core) {
            check_cancelled(cancel);
            for (int c = 0; c < 4; ++c) {
                const int ox = c % 2 - rx, oy = c / 2 - ry;
                const float inv = 1.f / whites[2 * ((oy + 2) % 2) + (ox + 2) % 2];
                int columns[tile];
                for (int i = 0; i < tile; ++i)
                    columns[i] = reflect(2 * reflect(x + i - halo, pw) + ox, w);
                for (int j = 0; j < tile; ++j) {
                    const auto *row =
                        frame.mosaic.data() + size_t(reflect(2 * reflect(y + j - halo, ph) + oy, h)) * w;
                    auto *dest = input.data() + (c * tile + j) * tile;
                    for (int i = 0; i < tile; ++i)
                        dest[i] = std::clamp(row[columns[i]] * inv, 0.f, 1.f);
                }
            }
            run_rawnind_tile(input, output);
            check_cancelled(cancel);
            const int left = 2 * x - rx, top = 2 * y - ry;
            for (int py = std::max(0, top); py < std::min(h, top + 2 * core); ++py)
                for (int px = std::max(0, left); px < std::min(w, left + 2 * core); ++px) {
                    const int i = (py - top + 2 * halo) * out + (px - left + 2 * halo);
                    prediction.pixels[size_t(py) * w + px] = {output[i], output[out * out + i],
                                                              output[2 * out * out + i]};
                }
        }
    }
    validate_finite(prediction);
    return prediction;
}

void restore_rawnind_texture(const RawFrame &frame, RawNindBasis &basis, const CancelCheck &cancel) {
    const auto clean = apply_details(basis.native, NoiseReduction::portrait_reference(), {}, cancel);
    const auto noise = estimate_cfa_variance(frame, cancel);
    const auto whites = prepared_phase_whites(frame);
    const int w = frame.width, h = frame.height;
    cv::Mat signal((h + 1) / 2, (w + 1) / 2, CV_32F), variance(signal.size(), CV_32F),
        headroom(signal.size(), CV_32F);
    float coefficients[3];
    for (int c = 0; c < 3; ++c) {
        Rgb unit{};
        unit[c] = (c == 1 ? .5f : 1.f);
        coefficients[c] = y_of(srgb_to_rec2020(transform(frame.camera_to_srgb, unit)));
    }
    for (int y = 0; y < h; y += 2) {
        check_cancelled(cancel);
        for (int x = 0; x < w; x += 2) {
            float s = 0, v = 0, peak = 0;
            for (int k = 0; k < 4; ++k) {
                const int dy = k / 2, dx = k % 2;
                const int py = y + dy < h ? y + dy : y - 1, px = x + dx < w ? x + dx : x - 1;
                const float code = std::max(0.f, frame.mosaic[size_t(py) * w + px]);
                const float coeff = coefficients[frame.cfa[dy][dx]];
                s += code * coeff;
                v += coeff * coeff * noise[dy][dx] * (code + .004f * whites[k]);
                peak = std::max(peak, code / whites[k]);
            }
            signal.at<float>(y / 2, x / 2) = s;
            variance.at<float>(y / 2, x / 2) = v;
            headroom.at<float>(y / 2, x / 2) = 1.f - smooth_unit((peak - .92f) / .07f);
        }
    }
    cv::GaussianBlur(signal, signal, {}, 2);
    cv::GaussianBlur(variance, variance, {}, 2);
    for (int y = 0; y < signal.rows; ++y)
        for (int x = 0; x < signal.cols; ++x) {
            const float snr = signal.at<float>(y, x) / std::sqrt(std::max(variance.at<float>(y, x), 1e-9f));
            signal.at<float>(y, x) =
                smooth_unit(std::log2(std::max(1.f, snr) / 4.f) / std::log2(5.f)) * headroom.at<float>(y, x);
        }
    cv::Mat weight;
    cv::resize(signal, weight, {w, h}, 0, 0, cv::INTER_LINEAR);
    cv::Mat residual(h, w, CV_32F), low;
    // Preserve the unfiltered RCD endpoint at zero strength. Taper the
    // returned fine luminance with model strength through the ordinary mix.
    Image &endpoint = basis.learned;
    for (int y = 0; y < h; ++y) {
        check_cancelled(cancel);
        for (int x = 0; x < w; ++x) {
            const size_t i = size_t(y) * w + x;
            residual.at<float>(y, x) = y_of(clean.pixels[i]) - y_of(endpoint.pixels[i]);
        }
    }
    cv::GaussianBlur(residual, low, {}, 2.5);
    for (int y = 0; y < h; ++y) {
        check_cancelled(cancel);
        for (int x = 0; x < w; ++x) {
            const float detail = weight.at<float>(y, x) * (residual.at<float>(y, x) - low.at<float>(y, x));
            for (auto &c : endpoint.pixels[size_t(y) * w + x])
                c += detail;
        }
    }
}

void protect_rawnind_edges(RawNindBasis &basis, const CancelCheck &cancel) {
    // On narrow reflections the model can spread individual color channels differently.
    // Protect only strong transitions where its color exceeds the local RCD color range.
    const int w = basis.native.width, h = basis.native.height;
    const auto structureKernel = cv::getStructuringElement(cv::MORPH_RECT, {5, 5});
    const auto colorKernel = cv::getStructuringElement(cv::MORPH_RECT, {3, 3});
    const auto coverageKernel = cv::getStructuringElement(cv::MORPH_RECT, {7, 7});
    // Same-phase mixed differences reject ramps. In square-root light the noise
    // scale is less dependent on brightness. An odd sampling stride visits all phases.
    const auto stable = [](float y) { return 2.f * std::sqrt(std::max(0.f, y) + .004f); };
    const int stride = std::max(3, (std::max(w, h) / 256) | 1);
    std::vector<float> deviations;
    for (int y = 0; y + 2 < h; y += stride) {
        check_cancelled(cancel);
        for (int x = 0; x + 2 < w; x += stride) {
            const auto *p = basis.native.pixels.data() + size_t(y) * w + x;
            deviations.push_back(.5f * std::abs(stable(y_of(p[0])) + stable(y_of(p[2 * w + 2])) -
                                                stable(y_of(p[2])) - stable(y_of(p[2 * w]))));
        }
    }
    auto mid = deviations.begin() + deviations.size() / 2;
    std::nth_element(deviations.begin(), mid, deviations.end());
    const float sigma = std::max(.0005f, *mid / .67449f);
    const auto chroma = [](const Rgb &p, float y) -> cv::Vec2f {
        const float inv = 1.f / (.018f + std::max(0.f, y));
        return {(p[0] - y) * inv, (p[2] - y) * inv};
    };
    // Two-pixel Gaussian support + two-pixel contrast radius + three-pixel
    // fringe coverage + two-pixel feather. Delay writes until all halos have been read.
    constexpr int halo = 9;
    cv::Mat protection(h, w, CV_8U);
    for (int start = 0; start < h; start += 128) {
        check_cancelled(cancel);
        const int end = std::min(h, start + 128), top = std::max(0, start - halo),
                  bottom = std::min(h, end + halo);
        cv::Mat guide(bottom - top, w, CV_32F), ref(guide.size(), CV_32FC2), learned(guide.size(), CV_32FC2);
        for (int y = top; y < bottom; ++y) {
            auto *g = guide.ptr<float>(y - top);
            auto *a = ref.ptr<cv::Vec2f>(y - top), *b = learned.ptr<cv::Vec2f>(y - top);
            for (int x = 0; x < w; ++x) {
                const size_t i = size_t(y) * w + x;
                const auto &native = basis.native.pixels[i], &prediction = basis.learned.pixels[i];
                const float ny = y_of(native);
                g[x] = std::max(0.f, ny);
                a[x] = chroma(native, ny);
                b[x] = chroma(prediction, y_of(prediction));
            }
        }
        cv::GaussianBlur(guide, guide, {5, 5}, .8);
        cv::GaussianBlur(ref, ref, {5, 5}, .65);
        cv::GaussianBlur(learned, learned, {5, 5}, .65);
        cv::Mat hi, lo, colorHi, colorLo;
        cv::dilate(guide, hi, structureKernel);
        cv::erode(guide, lo, structureKernel);
        cv::dilate(ref, colorHi, colorKernel);
        cv::erode(ref, colorLo, colorKernel);
        for (int y = 0; y < guide.rows; ++y) {
            const auto *high = hi.ptr<float>(y), *low = lo.ptr<float>(y);
            const auto *upper = colorHi.ptr<cv::Vec2f>(y), *lower = colorLo.ptr<cv::Vec2f>(y),
                       *pred = learned.ptr<cv::Vec2f>(y);
            auto *weight = guide.ptr<float>(y);
            for (int x = 0; x < w; ++x) {
                // The shadow floor and low-pass guide keep ordinary sensor grain out of the mask.
                const float edge = smooth_unit(((high[x] - low[x]) / (high[x] + .016f) - .30f) / .30f);
                if (edge == 0) {
                    weight[x] = 0;
                    continue;
                }
                const float confidence =
                    smooth_unit(((stable(high[x]) - stable(low[x])) / sigma - 5.f) / 4.f);
                float excess2 = 0;
                for (int c = 0; c < 2; ++c) {
                    // Include neutral so removing existing color speckles is allowed.
                    const float excess = std::max({0.f, pred[x][c] - std::max(upper[x][c], 0.f),
                                                   std::min(lower[x][c], 0.f) - pred[x][c]});
                    excess2 += excess * excess;
                }
                weight[x] = confidence * edge * smooth_unit((std::sqrt(excess2) - .03f) / .12f);
            }
        }
        cv::dilate(guide, guide, coverageKernel);
        cv::GaussianBlur(guide, guide, {5, 5}, .70);
        guide.rowRange(start - top, end - top).convertTo(protection.rowRange(start, end), CV_8U, 255.);
    }
    for (int y = 0; y < h; ++y) {
        check_cancelled(cancel);
        const auto *mask = protection.ptr<unsigned char>(y);
        for (int x = 0; x < w; ++x) {
            if (!mask[x])
                continue;
            const size_t i = size_t(y) * w + x;
            auto &p = basis.learned.pixels[i];
            for (int c = 0; c < 3; ++c)
                p[c] = std::lerp(p[c], basis.native.pixels[i][c], float(mask[x]) / 255.f);
        }
    }
}

Image mix_rawnind(const RawNindBasis &basis, const RawDetail &detail, const CancelCheck &cancel) {
    Image result(basis.native.width, basis.native.height);
    for (int y = 0; y < result.height; ++y) {
        check_cancelled(cancel);
        for (int x = 0; x < result.width; ++x) {
            const size_t i = size_t(y) * result.width + x;
            const auto &a = basis.native.pixels[i], &b = basis.learned.pixels[i];
            const float dy = (detail.rawnind_strength - detail.rawnind_color) * (y_of(b) - y_of(a));
            for (int c = 0; c < 3; ++c)
                result.pixels[i][c] = std::lerp(a[c], b[c], detail.rawnind_color) + dy;
        }
    }
    return result;
}
}

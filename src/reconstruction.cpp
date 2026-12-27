// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "rawdev/reconstruction.hpp"
#include "rawdev/editor.hpp"
#include <cmath>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
namespace rawdev {
namespace {
float luminance(const Rgb &v) {
    return .2627f * v[0] + .6780f * v[1] + .0593f * v[2];
}
}
Image blend_demosaic(const Image &detail, const Image &smooth, float threshold, const CancelCheck &cancel) {
    if (detail.width != smooth.width || detail.height != smooth.height || !std::isfinite(threshold) ||
        threshold < .001f || threshold > .25f)
        throw std::invalid_argument("Invalid dual demosaic inputs");
    Image result(detail.width, detail.height);
    // A local gradient-energy mask in approximately variance-stabilized luminance.
    // Strip halos cover Sobel (1 px) and smoothing (3 px), including image borders.
    for (int row = 0; row < detail.height; row += 128) {
        check_cancelled(cancel);
        const int end = std::min(row + 128, detail.height);
        const int top = std::max(0, row - 4), bottom = std::min(detail.height, end + 4);
        cv::Mat guide(bottom - top, detail.width, CV_32F), dx, dy, energy;
        for (int y = top; y < bottom; ++y)
            for (int x = 0; x < detail.width; ++x)
                guide.ptr<float>(y - top)[x] =
                    2 *
                    std::sqrt(std::max(0.f, luminance(detail.pixels[size_t(y) * detail.width + x])) + .004f);
        cv::Sobel(guide, dx, CV_32F, 1, 0, 3, .125);
        cv::Sobel(guide, dy, CV_32F, 0, 1, 3, .125);
        cv::magnitude(dx, dy, energy);
        cv::Mat localMean;
        cv::GaussianBlur(guide, localMean, {3, 3}, .8);
        cv::max(energy, cv::abs(guide - localMean),
                energy); // Include alternating fine lines missed by a central derivative.
        cv::GaussianBlur(energy, energy, {7, 7}, 1.25);
        for (int y = row; y < end; ++y)
            for (int x = 0; x < detail.width; ++x) {
                const size_t i = size_t(y) * detail.width + x;
                float t = std::clamp((energy.ptr<float>(y - top)[x] - threshold) / (2 * threshold), 0.f, 1.f);
                t = t * t * (3 - 2 * t);
                for (int c = 0; c < 3; ++c)
                    result.pixels[i][c] = std::lerp(smooth.pixels[i][c], detail.pixels[i][c], t);
            }
    }
    return result;
}
Rgb replace_chroma(Rgb current, Rgb alternative) {
    const float delta = luminance(current) - luminance(alternative);
    for (auto &c : alternative)
        c += delta;
    return alternative;
}
Image suppress_chroma(const Image &input, float scale, const std::function<bool()> &cancel) {
    if (!std::isfinite(scale) || scale < .5f || scale > 32)
        throw std::invalid_argument("Chroma scale must be 0.5..32 image pixels");
    const int w = input.width, h = input.height;
    cv::Mat guide(h, w, CV_32F), chroma(h, w, CV_32FC2);
    const auto rows = [&](const auto &fn) {
        cv::parallel_for_(cv::Range(0, h), [&](const cv::Range &r) {
            for (int y = r.start; y < r.end; ++y) {
                check_cancelled(cancel);
                for (int x = 0; x < w; ++x)
                    fn(y, x, std::size_t(y) * w + x);
            }
        });
    };
    rows([&](int y, int x, std::size_t i) {
        const auto &p = input.pixels[i];
        const float l = luminance(p), norm = std::abs(l) + .05f;
        guide.at<float>(y, x) = std::asinh(l / .18f);
        chroma.at<cv::Vec2f>(y, x) = {(p[0] - l) / norm, (p[2] - l) / norm};
    });
    const auto blur = [&](const cv::Mat &src) {
        cv::Mat out;
        cv::GaussianBlur(src, out, {}, scale, scale, cv::BORDER_REFLECT_101);
        check_cancelled(cancel);
        return out;
    };
    auto mean = blur(guide);
    cv::Mat square = guide.mul(guide);
    cv::Mat variance = blur(square) - mean.mul(mean);
    square.release();
    Image result = input;
    for (int channel = 0; channel < 2; ++channel) {
        cv::Mat c;
        cv::extractChannel(chroma, c, channel);
        auto mean_c = blur(c);
        cv::Mat covariance = blur(guide.mul(c)) - mean.mul(mean_c);
        cv::Mat a = covariance / (variance + .01f), b = mean_c - a.mul(mean);
        a = blur(a);
        b = blur(b);
        rows([&](int y, int x, std::size_t i) {
            const float l = luminance(input.pixels[i]);
            result.pixels[i][channel == 0 ? 0 : 2] =
                l + (a.at<float>(y, x) * guide.at<float>(y, x) + b.at<float>(y, x)) * (std::abs(l) + .05f);
        });
    }
    rows([&](int, int, std::size_t i) {
        auto &p = result.pixels[i];
        p[1] = (luminance(input.pixels[i]) - .2627f * p[0] - .0593f * p[2]) / .6780f;
    });
    return result;
}
}

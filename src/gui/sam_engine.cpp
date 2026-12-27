// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "sam_engine.hpp"
#include "rawdev/editor.hpp"
#include "sam_inference.hpp"
#include "segmentation_backend.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <opencv2/core/utility.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
namespace rawdev::gui {
namespace {
QImage cpu_preview(const Image &input, int flip, QSize target, const GpuFrame *patched = nullptr,
                   size_t level = 0) {
    QImage result(target, QImage::Format_RGB888);
    const auto size = oriented_size(input.width, input.height, flip);
    if (result.isNull())
        throw std::bad_alloc();
    // Detach once, then write independent rows. QImage::scanLine() would
    // otherwise attempt a non-const detach from every worker.
    auto *base = result.bits();
    const auto stride = result.bytesPerLine();
    cv::parallel_for_(cv::Range(0, target.height()), [&](const cv::Range &rows) {
        for (int y = rows.start; y < rows.end; ++y) {
            auto *row = base + y * stride;
            for (int x = 0; x < target.width(); ++x) {
                const auto p = display_to_sensor(
                    {(x + .5) * size.width / target.width(), (y + .5) * size.height / target.height()},
                    input.width, input.height, flip);
                const int sx = std::clamp(int(p.x), 0, input.width - 1),
                          sy = std::clamp(int(p.y), 0, input.height - 1);
                const uint32_t index = sy * input.width + sx;
                auto rgb = rec2020_to_srgb(patched ? patched->sample(level, index) : input.pixels[index]);
                const float luminance = std::max(0.f, .2126f * rgb[0] + .7152f * rgb[1] + .0722f * rgb[2]);
                auto *destination = row + 3 * x;
                for (int c = 0; c < 3; ++c) {
                    float v = std::clamp(rgb[c] / (1 + luminance), 0.f, 1.f);
                    v = v <= .0031308f ? 12.92f * v : 1.055f * std::pow(v, 1 / 2.4f) - .055f;
                    destination[c] = static_cast<uchar>(std::clamp(std::lround(v * 255), 0l, 255l));
                }
            }
        }
    }, 32);
    return result;
}
}
QImage segmentation_preview(std::shared_ptr<const GpuFrame> frame, const Image *cpu, int orientation,
                            QSize target) {
    if (target.width() < 1 || target.height() < 1 || target.width() > 16384 || target.height() > 16384 ||
        size_t(target.width()) * target.height() > 64u * 1024 * 1024)
        throw std::runtime_error("Selection reference exceeds 64 megapixels");
    if (frame && !frame->levels.empty()) {
        const auto ratio =
            std::max(frame->width, frame->height) / double(std::max(target.width(), target.height()));
        const int level = std::clamp(int(std::floor(std::log2(ratio))), 0, int(frame->levels.size()) - 1);
        return cpu_preview(*frame->levels[level], frame->orientation, target,
                           frame->patches.empty() ? nullptr : frame.get(), level);
    }
    if (!frame) {
        if (!cpu)
            throw std::runtime_error("The developed photograph is unavailable");
        return cpu_preview(*cpu, orientation, target);
    }
    if (!frame->native)
        throw std::runtime_error("Developed frame has no native image");
    return native_segmentation_preview(*frame, target);
}
SamEngine::SamEngine(const QString &weights) : backend_(make_sam_inference(weights)) {}
SamEngine::~SamEngine() = default;
QString SamEngine::device() const {
    return backend_->device();
}
void SamEngine::encode(const QImage &input) {
    auto image = input.convertToFormat(QImage::Format_RGB888)
                     .scaled(1024, 1024, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    std::vector<float> pixels(3 * 1024 * 1024);
    const float mean[]{.485f, .456f, .406f}, deviation[]{.229f, .224f, .225f};
    for (int y = 0; y < 1024; ++y)
        for (int x = 0; x < 1024; ++x)
            for (int c = 0; c < 3; ++c)
                pixels[c * 1024 * 1024 + y * 1024 + x] =
                    (image.constScanLine(y)[x * 3 + c] / 255.f - mean[c]) / deviation[c];
    backend_->encode(pixels);
    encoded_ = true;
}
SamPrediction SamEngine::predict(const std::vector<SamPoint> &points, QSizeF size) {
    if (points.empty() || !encoded_)
        return {};
    if (points.size() > 128)
        throw std::runtime_error("Maximum 128 selection points");
    std::vector<float> coords;
    std::vector<int64_t> labels;
    for (const auto &p : points) {
        coords.push_back(float(p.position.x() / size.width() * 1024));
        coords.push_back(float(p.position.y() / size.height() * 1024));
        labels.push_back(p.include ? 1 : 0);
    }
    const auto batch = backend_->decode(coords, labels);
    const auto w = batch.width, h = batch.height;
    const size_t count = batch.scores.size();
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || !count || count > 16 ||
        batch.values.size() != count * size_t(w) * h)
        throw std::runtime_error("Unexpected SAM mask dimensions");
    const auto *values = batch.values.data(), *scores = batch.scores.data();
    SamPrediction result;
    for (size_t k = 0; k < count; ++k) {
        constexpr int resolution = 1024;
        auto pixels = std::make_shared<std::vector<unsigned char>>(resolution * resolution);
        const auto *logits = values + k * w * h;
        MaskSource source;
        source.width = w;
        source.height = h;
        source.logits = std::make_shared<const std::vector<float>>(logits, logits + w * h);
        result.sources.push_back(std::move(source));
        for (int y = 0; y < resolution; ++y)
            for (int x = 0; x < resolution; ++x) {
                const float sx = std::clamp((x + .5f) * w / resolution - .5f, 0.f, float(w - 1)),
                            sy = std::clamp((y + .5f) * h / resolution - .5f, 0.f, float(h - 1));
                const int a = int(sx), b = int(sy), c = std::min(a + 1, w - 1), d = std::min(b + 1, h - 1);
                const float value =
                    std::lerp(std::lerp(logits[b * w + a], logits[b * w + c], sx - a),
                              std::lerp(logits[d * w + a], logits[d * w + c], sx - a), sy - b);
                (*pixels)[y * resolution + x] = value > 0 ? 255 : 0;
            }
        result.masks.push_back({resolution, resolution, pixels});
        result.scores.push_back(scores[k]);
    }
    return result;
}
}

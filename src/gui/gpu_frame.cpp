// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "gpu_frame.hpp"
#include "gpu_processor.hpp"
#ifdef Q_OS_MACOS
#include "../platform/macos/frame_storage.hpp"
#endif
#include "rawdev/editor.hpp"
#include <QColorSpace>
#include <opencv2/imgproc.hpp>

namespace rawdev::gui {
namespace {
std::shared_ptr<const Image> stagePixels(const GpuPreview &render, int width, int height,
                                         const CancelCheck &cancel) {
    if (render.host_image)
        return render.host_image;
    // Backends returning a full oriented RGBA readback need the sensor layout
    // again for the next pass's masks. No display transform is applied here.
    auto image = std::make_shared<Image>(width, height);
    const auto size = oriented_size(width, height, render.orientation);
    if (render.linear.size() != QSize(size.width, size.height) ||
        render.linear.format() != QImage::Format_RGBA32FPx4)
        throw GpuRequestError("Layer did not produce a full linear image");
    for (int y = 0; y < size.height; ++y) {
        check_cancelled(cancel);
        const auto *row = reinterpret_cast<const float *>(render.linear.constScanLine(y));
        for (int x = 0; x < size.width; ++x) {
            const auto p = display_to_sensor({x + .5, y + .5}, width, height, render.orientation);
            image->pixels[size_t(p.y) * width + int(p.x)] = {row[4*x], row[4*x+1], row[4*x+2]};
        }
    }
    return image;
}
}
GpuPreview GpuProcessor::process(std::shared_ptr<const Image> input, const Edits &edits, const RawFrame &frame,
                                 View view, bool fit, const CancelCheck &cancel, bool direct, bool full,
                                 int scopeId, bool validated, bool acceptHost, int editLayer) {
#ifdef Q_OS_WIN
    output_in_other_ = false;
#endif
    if (edits.layers.empty()) {
        other_.reset();
        prefix_key_.reset();
        prefix_result_.reset();
        return processStage(input, edits, frame, view, fit, cancel, direct, full, scopeId, validated, acceptHost);
    }
    if (!input)
        throw GpuRequestError("Missing layer input");
    if (!validated)
        validate_edits(edits, input->width, input->height);
    std::vector<int> passes{0};
    for (const auto &layer : edits.layers)
        if (layer.enabled)
            passes.push_back(layer.id);
    if (std::find(passes.begin(), passes.end(), editLayer) == passes.end()) {
        editLayer = passes.back();
        scopeId = 0;
    }
    if (passes.size() == 1)
        other_.reset();
    else if (!other_)
        other_ = std::make_unique<GpuProcessor>();
    std::vector<StageTiming> timings;
    StageClock clock(timings);
    // Cache one snapshot immediately before the selected pass. Changing its
    // sliders reuses the previous result even with a long stack.
    auto current = input;
    std::shared_ptr<const Image> editingInput;
    std::shared_ptr<const Scopes> local;
    auto start = passes.begin();
    if (editLayer) {
        auto key = edits.stage(0);
        key.pixels.clear();
        key.geometry = {};
        for (const auto &layer : edits.layers) {
            if (layer.id == editLayer)
                break;
            if (layer.enabled)
                key.layers.push_back(layer);
        }
        const bool cached = prefix_source_.lock() == input && prefix_key_ && *prefix_key_ == key;
        if (cached) {
            current = prefix_result_;
            start = std::find(passes.begin(), passes.end(), editLayer);
        } else {
            prefix_key_.reset();
            prefix_result_.reset();
            for (; *start != editLayer; ++start) {
                check_cancelled(cancel);
                const auto stage = key.stage(*start);
                const auto result = other_->processStage(current, stage, frame, view, false, cancel,
                                                          false, true, 0, false, true);
                current = stagePixels(result, input->width, input->height, cancel);
            }
            prefix_source_ = input;
            prefix_result_ = current;
            prefix_key_ = std::move(key);
        }
        clock.mark("Earlier editing layers", cached);
    } else {
        prefix_key_.reset();
        prefix_result_.reset();
    }
    for (auto it = start; it != passes.end(); ++it) {
        check_cancelled(cancel);
        auto stage = edits.stage(*it);
        const bool selected = *it == editLayer;
        const bool last = std::next(it) == passes.end();
        if (!last) {
            stage.geometry = {};
            stage.pixels.clear();
        }
        auto &processor = selected ? *this : *other_;
        auto result = processor.processStage(current, stage, frame, view, last && fit, cancel,
                                              last && direct, last ? full : true, selected ? scopeId : 0,
                                              false, !last || acceptHost);
        if (selected) {
            editingInput = current;
            local = result.local_scopes;
        }
        if (last) {
#ifdef Q_OS_WIN
            output_in_other_ = !selected;
#endif
            result.layer_input = editingInput;
            result.local_scopes = local;
            result.timings.insert(result.timings.begin(), timings.begin(), timings.end());
            return result;
        }
        current = stagePixels(result, input->width, input->height, cancel);
        clock.mark(*it ? "Editing layer " + std::to_string(*it) : "Base adjustments");
    }
    throw std::logic_error("Empty layer stack");
}

void GpuFrame::buildLevels(std::shared_ptr<const Image> full, const CancelCheck &cancel,
                           const LevelAllocator &allocate) {
    width = full->width;
    height = full->height;
    patches.clear();
    levels = {std::move(full)};
    while (levels.back()->width > 1 || levels.back()->height > 1) {
        check_cancelled(cancel);
        const auto &src = *levels.back();
        const int w = std::max(1, src.width / 2), h = std::max(1, src.height / 2);
#ifdef Q_OS_MACOS
        auto dst = allocate ? allocate(levels.size(), w, h) : make_frame_image(w, h);
#else
        auto dst = allocate ? allocate(levels.size(), w, h) : std::make_shared<Image>(w, h);
#endif
        cv::Mat a(src.height, src.width, CV_32FC3, const_cast<Rgb *>(src.pixels.data()));
        cv::Mat b(dst->height, dst->width, CV_32FC3, dst->pixels.data());
        cv::resize(a, b, b.size(), 0, 0, cv::INTER_AREA);
        levels.push_back(std::move(dst));
    }
}
namespace {
auto patchPosition(auto &patches, uint32_t index) {
    return std::lower_bound(patches.begin(), patches.end(), index,
                            [](const GpuFrame::Patch &p, uint32_t i) { return p.index < i; });
}

// Use exact rational coverage for the same area filter as the dense pyramid.
// With odd dimensions a changed source texel can contribute to two neighbors per axis.
Rgb reducePixel(const GpuFrame &frame, size_t level, uint32_t index) {
    const auto &src = *frame.levels[level - 1], &dst = *frame.levels[level];
    const int64_t sw = src.width, sh = src.height, dw = dst.width, dh = dst.height;
    const int64_t left = (index % dw) * sw, top = (index / dw) * sh;
    const auto &changes = frame.patches[level - 1];
    std::array<double, 3> sum{};
    bool patched = false;
    for (int y = top / dh; y <= (top + sh - 1) / dh; ++y) {
        const auto wy = std::min(top + sh, (y + 1) * dh) - std::max(top, y * dh);
        for (int x = left / dw; x <= (left + sw - 1) / dw; ++x) {
            const auto wx = std::min(left + sw, (x + 1) * dw) - std::max(left, x * dw);
            const uint32_t i = y * sw + x;
            auto it = patchPosition(changes, i);
            const bool replaced = it != changes.end() && it->index == i;
            patched |= replaced;
            const auto &v = replaced ? it->rgb : src.pixels[i];
            for (int c = 0; c < 3; ++c)
                sum[c] += double(wx * wy) * v[c];
        }
    }
    if (!patched)
        return dst.pixels[index]; // Restore the dense filter's exact result on undo.
    Rgb rgb;
    for (int c = 0; c < 3; ++c)
        rgb[c] = float(sum[c] / double(sw * sh));
    return rgb;
}
}

Rgb GpuFrame::sample(size_t level, uint32_t index) const {
    if (!patches.empty()) {
        const auto &changes = patches[level];
        auto it = patchPosition(changes, index);
        if (it != changes.end() && it->index == index)
            return it->rgb;
    }
    return levels[level]->pixels[index];
}

std::vector<uint32_t> GpuFrame::setPatches(std::vector<Patch> changes, const CancelCheck &cancel,
                                           const GpuFrame *previous) {
    if (!previous || previous->levels != levels)
        patches.clear();
    else if (previous != this)
        patches = previous->patches;
    if (changes.empty() && patches.empty())
        return {};
    patches.resize(levels.size());
    // Preserve last-write-wins when several authored edits map to one displayed pixel.
    std::stable_sort(changes.begin(), changes.end(), [](auto &a, auto &b) { return a.index < b.index; });
    std::vector<Patch> next;
    for (const auto &p : changes) {
        if (p.index >= levels[0]->pixels.size())
            throw std::out_of_range("Pixel outside developed image");
        if (!next.empty() && next.back().index == p.index)
            next.back() = p;
        else
            next.push_back(p);
    }
    std::erase_if(next, [&](const auto &p) { return p.rgb == levels[0]->pixels[p.index]; });
    std::vector<uint32_t> dirty;
    const auto &old = patches[0];
    size_t i = 0, j = 0;
    while (i < old.size() || j < next.size()) {
        if (j == next.size() || (i < old.size() && old[i].index < next[j].index))
            dirty.push_back(old[i++].index);
        else if (i == old.size() || next[j].index < old[i].index)
            dirty.push_back(next[j++].index);
        else {
            if (old[i].rgb != next[j].rgb)
                dirty.push_back(next[j].index);
            ++i;
            ++j;
        }
    }
    if (next.empty()) {
        patches.clear();
        return dirty;
    }
    patches[0] = std::move(next);
    const auto changedPixels = dirty;
    for (size_t l = 1; l < levels.size() && !dirty.empty(); ++l) {
        check_cancelled(cancel);
        const auto &src = *levels[l - 1], &dst = *levels[l];
        std::vector<uint32_t> parents;
        for (uint32_t index : dirty) {
            const int64_t x = index % src.width, y = index / src.width;
            for (int row = y * dst.height / src.height; row <= ((y + 1) * dst.height - 1) / src.height; ++row)
                for (int col = x * dst.width / src.width; col <= ((x + 1) * dst.width - 1) / src.width; ++col)
                    parents.push_back(row * dst.width + col);
        }
        std::sort(parents.begin(), parents.end());
        parents.erase(std::unique(parents.begin(), parents.end()), parents.end());
        dirty.clear();
        auto &table = patches[l];
        for (auto index : parents) {
            const auto rgb = reducePixel(*this, l, index);
            auto it = patchPosition(table, index);
            const bool found = it != table.end() && it->index == index;
            const auto &base = dst.pixels[index];
            if (rgb == (found ? it->rgb : base))
                continue;
            dirty.push_back(index);
            if (rgb == base)
                table.erase(it);
            else if (found)
                it->rgb = rgb;
            else
                table.insert(it, {index, rgb});
        }
    }
    return changedPixels;
}

std::shared_ptr<const Image> GpuFrame::materialize(size_t level) const {
    if (patches.empty() || patches[level].empty())
        return levels[level];
    auto image = std::make_shared<Image>(*levels[level]);
    for (const auto &p : patches[level])
        image->pixels[p.index] = p.rgb;
    return image;
}

QImage GpuFrame::renderView(const View &view, const CancelCheck &cancel) const {
    const int level = std::clamp(int(std::lround(std::log2(1 / view.zoom))), 0, int(levels.size()) - 1);
    const auto &image = *levels[level];
    const auto size = oriented_size(width, height, orientation);
    QImage out(view.width, view.height, QImage::Format_RGBA32FPx4);
    if (out.isNull())
        throw std::bad_alloc();
    out.fill(Qt::transparent);
    for (int y = 0; y < view.height; ++y) {
        check_cancelled(cancel);
        auto *row = reinterpret_cast<float *>(out.scanLine(y));
        for (int x = 0; x < view.width; ++x) {
            const Point q{view.center_x + (x + .5 - view.width * .5) / view.zoom,
                          view.center_y + (y + .5 - view.height * .5) / view.zoom};
            if (q.x < 0 || q.y < 0 || q.x >= size.width || q.y >= size.height)
                continue;
            if (view.zoom >= 1) {
                const auto s = display_to_sensor({std::floor(q.x) + .5, std::floor(q.y) + .5}, width, height,
                                                 orientation);
                const auto rgb = sample(level, uint32_t(s.y) * width + int(s.x));
                std::copy(rgb.begin(), rgb.end(), row + 4 * x);
            } else {
                const auto s = display_to_sensor(q, width, height, orientation);
                const double sx = std::clamp(s.x * image.width / width - .5, 0., double(image.width - 1));
                const double sy = std::clamp(s.y * image.height / height - .5, 0., double(image.height - 1));
                const int ax = int(sx), ay = int(sy), bx = std::min(ax + 1, image.width - 1),
                          by = std::min(ay + 1, image.height - 1);
                const auto a = sample(level, ay * image.width + ax), b = sample(level, ay * image.width + bx);
                const auto c = sample(level, by * image.width + ax), d = sample(level, by * image.width + bx);
                for (int channel = 0; channel < 3; ++channel)
                    row[4 * x + channel] =
                        std::lerp(std::lerp(a[channel], b[channel], float(sx - ax)),
                                  std::lerp(c[channel], d[channel], float(sx - ax)), float(sy - ay));
            }
            row[4 * x + 3] = 1;
        }
    }
    out.setColorSpace(QColorSpace(QColorSpace::Primaries::Bt2020, QColorSpace::TransferFunction::Linear));
    return out;
}
}

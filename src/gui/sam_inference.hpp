// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include <QString>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>
namespace rawdev::gui {
struct SamLogits {
    int width{}, height{};
    std::vector<float> values, scores;
};
class SamInference {
  public:
    virtual ~SamInference() = default;
    virtual QString device() const = 0;
    virtual void encode(std::span<float> image) = 0;
    virtual SamLogits decode(std::span<float> coords, std::span<int64_t> labels) = 0;
};
std::unique_ptr<SamInference> make_sam_inference(const QString &weights);
}

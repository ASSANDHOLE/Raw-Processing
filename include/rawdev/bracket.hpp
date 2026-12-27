// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/raw.hpp"
#include <functional>
#include <memory>

namespace rawdev {
struct BracketSettings {
    bool enabled{true}, align{true}, match_exposure{true};
    float deghost{.5f}; // 0 disables consistency rejection; 1 favors the reference most strongly.
    int reference{-1};  // -1 selects the median metadata exposure.
    std::vector<float> exposure_bias; // Extra input exposure, stops; empty means all zero.
    bool operator==(const BracketSettings &) const = default;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(BracketSettings, enabled, align, match_exposure, deghost,
                                                reference, exposure_bias)
void validate_bracket(const BracketSettings &settings, std::size_t count = 0);
double capture_exposure(const RawFrame &frame);
int bracket_reference(const std::vector<std::shared_ptr<RawFrame>> &frames, const BracketSettings &settings);
void validate_bracket_sources(const std::vector<std::shared_ptr<RawFrame>> &frames);
struct BracketMerge {
    std::shared_ptr<const Image> image;
    nlohmann::json report;
};
BracketMerge merge_bracket(const std::vector<std::shared_ptr<RawFrame>> &frames,
                           const std::vector<std::shared_ptr<const Image>> &images,
                           const BracketSettings &settings, const std::function<bool()> &cancel = {});
}

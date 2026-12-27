// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/adjustments.hpp"

namespace rawdev {
// Source-pixel support of the 3x3 patch comparisons and the two broader bands.
inline constexpr int patch_search_halo = 8;
inline constexpr int patch_scale_halo = 2 * (2 + 4);
Rgb estimate_patch_noise(const Image &input, const std::function<bool()> &cancel);
Rgb patch_inverse_variances(Rgb sigma, const NoiseReduction &settings);
Image patch_denoise(const Image &input, const NoiseReduction &settings, const std::function<bool()> &cancel);
}

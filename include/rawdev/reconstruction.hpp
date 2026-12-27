// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/image.hpp"
#include <functional>
namespace rawdev {
// Replace chroma while retaining scene-linear Rec.2020 luminance, including signed/HDR values.
Image blend_demosaic(const Image &detail, const Image &smooth, float threshold,
                     const std::function<bool()> &cancel = {});
Rgb replace_chroma(Rgb current, Rgb alternative);
Image suppress_chroma(const Image &input, float scale, const std::function<bool()> &cancel = {});
}

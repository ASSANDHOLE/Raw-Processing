// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/editor.hpp"

namespace rawdev {
// Each invocation returns one CHW camera-RGB tile, 1024 x 1024, from a packed
// RGGB 512 x 512 FP32 tile. The platform owns device selection and the session.
void run_rawnind_tile(std::span<float> packed, std::span<float> camera);
Image predict_rawnind(const RawFrame &, const CancelCheck &);
void restore_rawnind_texture(const RawFrame &, RawNindBasis &, const CancelCheck &);
void protect_rawnind_edges(RawNindBasis &, const CancelCheck &);
Image mix_rawnind(const RawNindBasis &, const RawDetail &, const CancelCheck &);
}

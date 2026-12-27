// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/raw.hpp"

namespace rawdev {
void decode_apple_raw(const std::filesystem::path &path, RawFrame &frame, const char *kind);
}

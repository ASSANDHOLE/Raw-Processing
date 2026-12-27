// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "gpu_frame.hpp"


namespace rawdev::gui {
QImage native_segmentation_preview(const GpuFrame &frame, QSize target);
}

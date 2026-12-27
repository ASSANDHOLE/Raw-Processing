// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/masks.hpp"
#include <QByteArray>
#include <QByteArrayView>

namespace rawdev::gui {
QByteArray encodeZ85(QByteArrayView bytes);
QByteArray decodeZ85(QByteArrayView text, qsizetype bytes);
QByteArray encodeMaskPlane(const RasterMask &mask, const RasterMask *reference);
RasterMask decodeMaskPlane(QByteArrayView data, int w, int h, const RasterMask *reference);
}

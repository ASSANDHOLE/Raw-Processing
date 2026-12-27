// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "model_store.hpp"

#ifdef Q_OS_MACOS
namespace rawdev::gui {
ModelDownload vitmatte_fp16();
QString convert_vitmatte(const QString &directory, const std::atomic_bool &stop);
bool remove_verified_fp16(const QString &directory);
}
#endif

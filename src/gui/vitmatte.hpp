// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/masks.hpp"
#include <QImage>
#include <QString>

namespace rawdev::gui {
class VitMatte {
  public:
    explicit VitMatte(const QString &weights, const std::function<bool()> &cancel = {});
    ~VitMatte();
    RasterMask refine(const QImage &photo, const RasterMask &seed, int radius,
                      const std::function<bool()> &cancel, const std::function<void(int, int)> &progress);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}

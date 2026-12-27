// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include <cstddef>
#include <filesystem>
#include <memory>

namespace rawdev {
std::filesystem::path lens_database_directory();
class MosaicStorage {
  public:
    MosaicStorage();
    ~MosaicStorage();
    void allocate(std::size_t count, const std::filesystem::path &root);
    float *data() const;
  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}

// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/image.hpp"
#include <memory>
#include <sys/mman.h>
#include <unistd.h>

namespace rawdev::gui {
// Metal's bytesNoCopy buffers require a whole page-aligned VM allocation.
// Only display-frame images opt into this allocator.
class FramePages final : public std::pmr::memory_resource {
  public:
    static FramePages &instance() {
        static FramePages pages;
        return pages;
    }
    size_t extent(size_t bytes) const {
        return (bytes + pageSize - 1) / pageSize * pageSize;
    }

  private:
    const size_t pageSize = size_t(getpagesize());
    void *do_allocate(size_t bytes, size_t alignment) override {
        if (alignment > pageSize || bytes > SIZE_MAX - pageSize)
            throw std::bad_alloc();
        void *p = mmap(nullptr, extent(bytes), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (p == MAP_FAILED)
            throw std::bad_alloc();
        return p;
    }
    void do_deallocate(void *p, size_t bytes, size_t) override {
        munmap(p, extent(bytes));
    }
    bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override {
        return this == &other;
    }
};
inline std::shared_ptr<Image> make_frame_image(int w, int h) {
    if (size_t(w) * h * sizeof(Rgb) < 16384)
        return std::make_shared<Image>(w, h);
    return std::make_shared<Image>(w, h, &FramePages::instance());
}
}

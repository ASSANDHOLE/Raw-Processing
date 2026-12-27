// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "engine_files.hpp"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

namespace rawdev {
std::filesystem::path lens_database_directory() {

#ifdef _WIN32
    std::wstring executable(32768, L'\0');
    const auto size = GetModuleFileNameW(nullptr, executable.data(), DWORD(executable.size()));
    if (size && size < executable.size()) {
        executable.resize(size);
        const auto bundled = std::filesystem::path(executable).parent_path() / "lensfun" / "version_1";
        if (std::filesystem::is_directory(bundled))
            return bundled;
    }
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> executable(size);
    if (size && _NSGetExecutablePath(executable.data(), &size) == 0) {
        std::error_code error;
        const auto directory = std::filesystem::canonical(executable.data(), error).parent_path();
        for (const auto &base : {directory.parent_path() / "Resources", directory}) {
            const auto database = base / "lensfun" / "version_1";
            if (std::filesystem::is_directory(database, error))
                return database;
        }
    }
#endif
    return RAWDEV_LENSFUN_DB;
}
struct MosaicStorage::Impl {
    float *data{};
    std::size_t bytes{};
    std::vector<float> memory;
    std::filesystem::path path;
#ifdef _WIN32
    HANDLE file{INVALID_HANDLE_VALUE}, mapping{};
#else
    int file{-1};
#endif
    void allocate(std::size_t count, const std::filesystem::path &root) {
        if (root.empty()) {
            memory.resize(count);
            data = memory.data();
            return;
        }
        std::filesystem::create_directories(root);
        static std::atomic_uint64_t serial{};
        path = root / ("pxs-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                       "-" + std::to_string(++serial) + ".cache");
        bytes = count * sizeof(float);
#ifdef _WIN32
        file =
            CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE,
                        nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            throw std::runtime_error("Cannot create private pixel-shift cache");
        LARGE_INTEGER size;
        size.QuadPart = LONGLONG(bytes);
        if (!SetFilePointerEx(file, size, nullptr, FILE_BEGIN) || !SetEndOfFile(file))
            throw std::runtime_error("Not enough space for pixel-shift CFA cache");
        mapping =
            CreateFileMappingW(file, nullptr, PAGE_READWRITE, DWORD(bytes >> 32), DWORD(bytes), nullptr);
        if (mapping)
            data = static_cast<float *>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, bytes));
#else
        file = ::open(path.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
        if (file >= 0 && ftruncate(file, off_t(bytes)) == 0) {
            auto p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
            if (p != MAP_FAILED)
                data = static_cast<float *>(p);
        }
#endif
        if (!data)
            throw std::runtime_error("Cannot map pixel-shift CFA cache");
    }
    ~Impl() {
        if (!memory.empty())
            return;
#ifdef _WIN32
        if (data)
            UnmapViewOfFile(data);
        if (mapping)
            CloseHandle(mapping);
        if (file != INVALID_HANDLE_VALUE)
            CloseHandle(file);
#else
        if (data)
            munmap(data, bytes);
        if (file >= 0) {
            ::close(file);
            std::error_code ec;
            std::filesystem::remove(path, ec);
        }
#endif
    }
};
MosaicStorage::MosaicStorage() : impl_(std::make_unique<Impl>()) {}
MosaicStorage::~MosaicStorage() = default;
void MosaicStorage::allocate(std::size_t count, const std::filesystem::path &root) {
    auto storage = std::make_unique<Impl>();
    storage->allocate(count, root);
    impl_ = std::move(storage);
}
float *MosaicStorage::data() const { return impl_->data; }
}

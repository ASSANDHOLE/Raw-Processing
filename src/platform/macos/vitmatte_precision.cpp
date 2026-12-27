// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "vitmatte_precision.hpp"
#include <QDir>
#include <QFileInfo>
#include <QLockFile>
#include <QTemporaryFile>
#include <array>
#include <cstring>
#include <sys/stat.h>

namespace rawdev::gui {
ModelDownload vitmatte_fp16() {
    return {"ViTMatte-B FP16", "vitmatte-base", "vitmatte-b.fp16.bin", {},
            "b085ac35e05b29a461e6e451714fe1b51aca20b914ca34053d37e39be83ea5e5", 193376770};
}
namespace {
struct Range {
    qint64 source, destination, count;
};
constexpr Range ranges[] = {
#include "../../../assets/vitmatte-base/fp16-ranges.inc"
};
static_assert(std::size(ranges) == 250 && sizeof(__fp16) == 2 && sizeof(float) == 4);

bool verified(QFile &file, const ModelDownload &model, const std::atomic_bool &stop) {
    if (!file.isOpen() || file.size() != model.bytes || !file.seek(0))
        return false;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (!file.atEnd() && !stop) {
        auto part = file.read(1024 * 1024);
        if (part.isEmpty())
            return false;
        hash.addData(part);
    }
    return !stop && hash.result().toHex() == model.sha256;
}
bool unchanged(QFile &file, const struct stat &original) {
    struct stat current{};
    return lstat(QFile::encodeName(file.fileName()).constData(), &current) == 0 &&
           S_ISREG(current.st_mode) && original.st_dev == current.st_dev && original.st_ino == current.st_ino &&
           original.st_size == current.st_size && original.st_mtimespec.tv_sec == current.st_mtimespec.tv_sec &&
           original.st_mtimespec.tv_nsec == current.st_mtimespec.tv_nsec;
}
}

bool remove_verified_fp16(const QString &directory) {
    const auto model = vitmatte_fp16();
    QFile file(QDir(directory).filePath(model.filename));
    struct stat before{};
    return file.open(QIODevice::ReadOnly) && !fstat(file.handle(), &before) &&
           verified(file, model, false) && unchanged(file, before) && file.remove();
}

QString convert_vitmatte(const QString &directory, const std::atomic_bool &stop) {
    const QDir dir(directory);
    QLockFile lock(dir.filePath("model-install.lock"));
    if (!lock.tryLock(0))
        return "Another editor is installing this model. Try again after it finishes.";
    const auto full = vitmatte_model_download(), half = vitmatte_fp16();
    QFile source(dir.filePath(full.filename));
    struct stat before{};
    if (!source.open(QIODevice::ReadOnly) || fstat(source.handle(), &before) ||
        !unchanged(source, before) || !verified(source, full, stop))
        return "Conversion requires the verified original FP32 file in this folder. Check for links or replaced files.";

    // Keep the original intact until an independently verified file is in place.
    // A previous interruption may have left both complete files on disk.
    QFile target(dir.filePath(half.filename));
    if (!target.exists()) {
        QTemporaryFile output(dir.filePath(".vitmatte-XXXXXX"));
        if (!output.open() || !output.resize(half.bytes))
            return "Cannot create the 193.4 MB FP16 file. Check available space and folder permissions.";
        const auto *data = source.map(0, source.size());
        if (!data)
            return "Could not read the FP32 weights.";
        std::array<__fp16, 32768> buffer;
        for (const auto &r : ranges) {
            if (r.source < 0 || r.destination < 0 || r.count <= 0 || r.source + 4*r.count > full.bytes ||
                r.destination + 2*r.count > half.bytes || !output.seek(r.destination))
                return "Invalid ViTMatte weight range.";
            for (qint64 first = 0; first < r.count; first += buffer.size()) {
                if (stop)
                    return "Conversion cancelled.";
                const auto n = std::min<qint64>(buffer.size(), r.count - first);
                const auto *src = data + r.source + first * 4;
                for (qint64 i = 0; i < n; ++i) {
                    float value;
                    std::memcpy(&value, src + i * 4, 4);
                    buffer[i] = static_cast<__fp16>(value);
                }
                if (output.write(reinterpret_cast<const char *>(buffer.data()), 2*n) != 2*n)
                    return "Cannot write FP16 weights. Check free space.";
            }
        }
        if (!output.flush() || !verified(output, half, stop))
            return "The converted FP16 file failed verification. The original is unchanged.";
        if (stop || !output.rename(target.fileName()))
            return "Cannot install the converted model. The original is unchanged.";
        output.setAutoRemove(false);
    }
    if (!target.open(QIODevice::ReadOnly) || QFileInfo(target).isSymLink() || !verified(target, half, stop))
        return "The FP16 file in this folder could not be verified. The original is unchanged.";
    if (stop || !unchanged(source, before) || !source.remove())
        return "The FP32 file could not be retired. Both models have been left in place.";
    return {};
}
}

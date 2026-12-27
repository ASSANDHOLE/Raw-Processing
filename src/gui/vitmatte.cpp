// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "vitmatte.hpp"
#include "rawdev/editor.hpp"
#include "model_store.hpp"
#include "vitmatte_precision.hpp"
#include <onnxruntime_cxx_api.h>
#include <QCryptographicHash>
#include <QDebug>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#ifdef Q_OS_MACOS
#include <QLockFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStorageInfo>
#include <future>
#endif
#include <cmath>
#include <numbers>
#include <opencv2/imgproc.hpp>

namespace rawdev::gui {
#ifdef Q_OS_WIN
QString configure_sam_gpu(Ort::SessionOptions &);
#endif
namespace {
constexpr int side = 1024, overlap = 256, plane = side * side;
struct Axis {
    std::vector<int> starts{0};
    std::vector<float> sums;
    std::array<float, overlap> ramp{};
    explicit Axis(int size) : sums(size, 0) {
        for (int index = 0; index < overlap; ++index) {
            const double value = std::sin((index + .5) * std::numbers::pi / (2 * overlap));
            ramp[index] = float(value * value);
        }
        while (starts.back() + side < size) {
            const int next = std::min(starts.back() + side - overlap, size - side);
            if (starts.size() > 1 && next - starts.back() < 64)
                starts.pop_back();
            starts.push_back(next);
        }
        for (int start : starts)
            for (int offset = 0; offset < std::min(side, size - start); ++offset)
                sums[start + offset] += weight(start, offset);
    }
    float weight(int start, int offset) const {
        if (start && offset < overlap)
            return ramp[offset];
        if (start + side < int(sums.size()) && offset >= side - overlap)
            return ramp[side - 1 - offset];
        return 1;
    }
};
}

struct VitMatte::Impl {
    Ort::Env env{ORT_LOGGING_LEVEL_WARNING, "Raw Processing ViTMatte"};
    QFile weights;
    Ort::Session session{nullptr};
    Ort::MemoryInfo memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    std::vector<float> input = std::vector<float>(4 * plane);
    std::vector<float> output = std::vector<float>(plane);
    Impl(const QString &file, const CancelCheck &cancel) : weights(file) {
        env.DisableTelemetryEvents();
        if (!weights.open(QIODevice::ReadOnly))
            throw std::runtime_error("Cannot open ViTMatte weights. Check the model location.");
        auto expected = vitmatte_model_download();
        const bool half = QFileInfo(file).fileName() == vitmatte_fp16().filename;
        if (half)
            expected = vitmatte_fp16();
        if (weights.size() != expected.bytes)
            throw std::runtime_error("Unexpected ViTMatte size. Verify the model before using it.");
        auto *data = weights.map(0, weights.size());
        if (!data)
            throw std::runtime_error("Cannot map ViTMatte weights.");
        // Check the actual file opened for this session, even if the user replaced
        // it after the installer finished. The checkpoint is never deserialized.
        const QByteArrayView bytes(reinterpret_cast<const char *>(data), weights.size());
        if (QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex() != expected.sha256)
            throw std::runtime_error("ViTMatte verification failed. Choose the correct file in AI model.");
        QDir root(QCoreApplication::applicationDirPath());
#ifdef Q_OS_MACOS
        if (root.dirName() == "MacOS")
            root = QDir(root.filePath("../Resources"));
#endif
#ifdef Q_OS_WIN
        const auto halfGraph = "models/vitmatte-base/alpha-fp16-dml.onnx";
        const auto halfHash = "59ab9c160fc6ed8810eb6ffc7af501af1f53cd7b658bec61f2424104562e8212";
#else
        const auto halfGraph = "models/vitmatte-base/alpha-fp16.onnx";
        const auto halfHash = "78713893d2ce0bb12bed14b5f58bdd041120374e26a7caa7d3f1263269a43237";
#endif
        auto path = root.filePath(half ? halfGraph : "models/vitmatte-base/alpha.onnx");
        check_cancelled(cancel);
        QFile graph(path);
        if (!graph.open(QIODevice::ReadOnly))
            throw std::runtime_error("Cannot open the bundled ViTMatte graph.");
        const auto graphBytes = graph.readAll();
        const auto graphHash = half ? halfHash
                                    : "e12032c4b25c5378a42b71fe30b9d783d5e4bfd733b3f898af731693b2a4e6e6";
        if (QCryptographicHash::hash(graphBytes, QCryptographicHash::Sha256).toHex() != graphHash)
            throw std::runtime_error("ViTMatte graph verification failed.");
#ifdef Q_OS_MACOS
        // Cache only the graph compiled by Core ML. A cache hit never replaces
        // verification of the original checkpoint. No image data is cached here.
        // Both the directory and the graph path influence ONNX Runtime's Core ML
        // cache key. Keep them stable across app names, upgrades and test builds.
        const auto shared = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation);
        const auto base = qEnvironmentVariable("RAWDEV_VITMATTE_CACHE",
            shared.isEmpty() ? QString() : QDir(shared).filePath("RawProcessing"));
        const auto cache = QDir(base).filePath(half ? "vitmatte/ort-1.24.4-78713893-b085ac35"
                                                    : "vitmatte/ort-1.24.4-e12032c4-b2521bcc");
        QLockFile lock(QDir(cache).filePath("compile.lock"));
        const auto graphPath = QDir(cache).filePath("alpha.onnx");
        bool useCache = !base.isEmpty() && QDir().mkpath(cache) && lock.tryLock(0);
        if (useCache) {
            QFile cached(graphPath);
            if (!cached.open(QIODevice::ReadOnly) || cached.size() != graphBytes.size() || cached.readAll() != graphBytes) {
                cached.close();
                QSaveFile copy(graphPath);
                useCache = QStorageInfo(cache).bytesAvailable() > 3LL * 1024 * 1024 * 1024 &&
                           copy.open(QIODevice::WriteOnly) && copy.write(graphBytes) == graphBytes.size() &&
                           copy.commit();
            }
            if (useCache)
                path = graphPath;
        }
#endif
        const auto load = [&](bool accelerated) {
            Ort::SessionOptions options;
            options.DisableMemPattern();
            options.SetExecutionMode(ORT_SEQUENTIAL);
#ifdef Q_OS_MACOS
            options.SetIntraOpNumThreads(8);
            options.SetInterOpNumThreads(1);
            if (accelerated) {
                std::unordered_map<std::string, std::string> config{
                    {"MLComputeUnits", "CPUAndGPU"}, {"ModelFormat", "MLProgram"}, {"RequireStaticInputShapes", "1"}};
                if (useCache)
                    config.emplace("ModelCacheDirectory", cache.toStdString());
                options.AppendExecutionProvider("CoreML", config);
            }
#else
            (void)accelerated;
            options.AddConfigEntry("session.disable_cpu_ep_fallback", "1");
            configure_sam_gpu(options);
#endif
            options.AddExternalInitializersFromFilesInMemory({ORT_TSTR("pytorch_model.bin")},
                {reinterpret_cast<char *>(data)}, {size_t(weights.size())});
            const auto create = [&] { return Ort::Session(env, QFileInfo(path).filesystemFilePath().c_str(), options); };
#ifdef Q_OS_MACOS
            if (cancel) {
                auto loading = std::async(std::launch::async, create);
                while (loading.wait_for(std::chrono::milliseconds(100)) != std::future_status::ready) {
                    if (cancel()) {
                        options.SetLoadCancellationFlag(true);
                        break;
                    }
                }
                auto loaded = loading.get();
                check_cancelled(cancel);
                return loaded;
            }
#endif
            return create();
        };
#ifdef Q_OS_MACOS
        try {
            session = load(true);
        } catch (const Ort::Exception &error) {
            check_cancelled(cancel);
            if (half)
                throw std::runtime_error("Core ML could not load FP16. Retry or restore FP32 via AI model.");
            qWarning() << "ViTMatte Core ML initialization failed, using CPU" << error.what();
            session = load(false);
        }
#else
        try {
            session = load(true);
        } catch (const Ort::Exception &error) {
            if (half)
                throw std::runtime_error(std::string("DirectML could not load FP16. Restore FP32 via AI model. ") + error.what());
            throw;
        }
#endif
    }
    void run() {
        constexpr int64_t dims[]{1,4,side,side}, result[]{1,1,side,side};
        auto tile = Ort::Value::CreateTensor<float>(memory, input.data(), input.size(), dims, 4);
        auto alpha = Ort::Value::CreateTensor<float>(memory, output.data(), output.size(), result, 4);
        const char *inputs[]{"tile"}, *outputs[]{"alpha"};
        session.Run(Ort::RunOptions{}, inputs, &tile, 1, outputs, &alpha, 1);
    }
};
VitMatte::VitMatte(const QString &weights, const CancelCheck &cancel) : impl_(std::make_unique<Impl>(weights, cancel)) {}
VitMatte::~VitMatte() = default;

RasterMask VitMatte::refine(const QImage &photo, const RasterMask &seed, int radius,
                            const std::function<bool()> &cancel, const std::function<void(int, int)> &progress) {
    const int width = seed.width, height = seed.height;
    if (photo.isNull() || photo.size() != QSize(width,height) || !seed.pixels ||
        seed.pixels->size() != size_t(width)*height || radius < 1 || radius > 256)
        throw std::invalid_argument("Invalid ViTMatte input");
    check_cancelled(cancel);
    const auto rgb = photo.convertToFormat(QImage::Format_RGB888);
    if (rgb.isNull())
        throw std::bad_alloc();
    const cv::Mat mask(height, width, CV_8U, const_cast<uchar *>(seed.pixels->data()));
    cv::Mat trimap = mask.clone();
    {
        cv::Mat distance;
        const auto markBoundary = [&](const cv::Mat &region) {
            check_cancelled(cancel);
            cv::distanceTransform(region, distance, cv::DIST_L2, 5);
            double depth = 0;
            cv::minMaxLoc(distance, nullptr, &depth);
            const auto band = depth > radius ? double(radius) : .6 * depth;
            trimap.setTo(128, (distance > 0) & (distance <= band));
        };
        markBoundary(mask);
        markBoundary(255 - mask);
    }
    check_cancelled(cancel);
    const Axis horizontal(width), vertical(height);
    std::vector<cv::Rect> tiles;
    for (int top : vertical.starts)
        for (int left : horizontal.starts) {
            const cv::Rect area(left, top, std::min(side,width-left), std::min(side,height-top));
            if (cv::countNonZero(trimap(area)==128))
                tiles.push_back(area);
        }
    if (tiles.empty())
        throw std::runtime_error("No boundary to refine. Select an object with a visible edge first.");
    cv::Mat total = cv::Mat::zeros(height, width, CV_32F);
    int done = 0;
    for (const auto &area : tiles) {
        check_cancelled(cancel);
        if (progress)
            progress(done, int(tiles.size()));
        check_cancelled(cancel);
        for (int row = 0; row < side; ++row) {
            const int sy = area.y + std::min(row,area.height-1);
            const auto *src = rgb.constScanLine(sy);
            const auto *guide = trimap.ptr<uchar>(sy);
            auto *dest = impl_->input.data() + row * side;
            for (int col = 0; col < side; ++col) {
                const int sx = area.x + std::min(col,area.width-1);
                dest[col] = (src[3*sx] - 123.675f) / 58.395f;
                dest[plane+col] = (src[3*sx+1] - 116.28f) / 57.12f;
                dest[2*plane+col] = (src[3*sx+2] - 103.53f) / 57.375f;
                dest[3*plane+col] = guide[sx] == 128 ? .5f : float(guide[sx] == 255);
            }
        }
        impl_->run();
        check_cancelled(cancel);
        for (int row = 0; row < area.height; ++row) {
            const float blend = vertical.weight(area.y,row);
            auto *dest = total.ptr<float>(area.y+row) + area.x;
            for (int col = 0; col < area.width; ++col)
                dest[col] += impl_->output[row*side+col] * blend * horizontal.weight(area.x,col);
        }
        ++done;
    }
    if (progress)
        progress(done, done);
    auto result = std::make_shared<std::vector<uchar>>(*seed.pixels);
    for (int row = 0; row < height; ++row) {
        if (row % 64 == 0)
            check_cancelled(cancel);
        auto *dest = result->data() + size_t(row)*width;
        const auto *guide = trimap.ptr<uchar>(row);
        const auto *values = total.ptr<float>(row);
        for (int col = 0; col < width; ++col) {
            if (guide[col] != 128)
                continue;
            const float alpha = values[col] / (horizontal.sums[col]*vertical.sums[row]);
            if (!std::isfinite(alpha))
                throw std::runtime_error("ViTMatte returned an invalid mask");
            dest[col] = static_cast<uchar>(std::lround(std::clamp(alpha,0.f,1.f)*255));
        }
    }
    return {width,height,std::move(result)};
}
}

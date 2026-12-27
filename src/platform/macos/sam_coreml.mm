// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "sam_inference.hpp"
#include "segmentation_backend.hpp"
#import <CoreML/CoreML.h>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <array>
#include <cstring>
#include <limits>
#include <nlohmann/json.hpp>

namespace rawdev::gui {
namespace {
using Json = nlohmann::json;
void require(bool ok, const char *message, NSError *error = nil) {
    if (!ok)
        throw std::runtime_error(std::string(message) +
                                 (error ? ": " + std::string(error.localizedDescription.UTF8String) : ""));
}
QByteArray readFile(const QString &path) {
    QFile f(path);
    require(f.open(QIODevice::ReadOnly), "Cannot open Core ML model recipe");
    return f.readAll();
}
// A verified safetensors mapping supplies the trainable tensors. The bundled
// residual contains the Core ML blob headers, padding and converted constants.
void expandBlob(const QString &recipeDir, const QString &destination, const uchar *weights, quint64 size) {
    const auto recipe = Json::parse(readFile(recipeDir + "/recipe.json").toStdString());
    const QByteArray residual = qUncompress(readFile(recipeDir + "/constants.z"));
    QFile out(destination);
    require(out.open(QIODevice::WriteOnly | QIODevice::NewOnly), "Cannot create Core ML weight file");
    QCryptographicHash hash(QCryptographicHash::Sha256);
    auto write = [&](const char *p, qsizetype n) {
        require(n >= 0 && out.write(p, n) == n, "Cannot write Core ML weights");
        hash.addData(QByteArrayView(p, n));
    };
    qsizetype pos = 0;
    std::vector<quint16> half(65536);
    std::vector<float> floats(65536);
    for (const auto &s : recipe.at("segments")) {
        const auto offset = s.at("target").get<qint64>(), length = s.at("length").get<qint64>();
        const qint64 gap = offset - out.pos();
        require(gap >= 0 && gap <= residual.size() - pos, "Invalid Core ML template gap");
        write(residual.constData() + pos, gap);
        pos += gap;
        const bool toHalf = s.at("half").get<bool>();
        const auto src = s.at("source").get<quint64>(), cols = s.at("columns").get<quint64>();
        require(length > 0 && length % (toHalf ? 2 : 4) == 0, "Invalid tensor length");
        const quint64 elements = length / (toHalf ? 2 : 4);
        require(src <= size && elements <= (size - src) / 4 && (!cols || elements % cols == 0),
                "Invalid external tensor range");
        const quint64 rows = cols ? elements / cols : 0;
        for (quint64 begin = 0; begin < elements;) {
            const size_t n = std::min<quint64>(half.size(), elements - begin);
            for (size_t j = 0; j < n; ++j) {
                const quint64 i = begin + j, index = cols ? (i % rows) * cols + i / rows : i;
                float v;
                std::memcpy(&v, weights + src + index * 4, 4);
                if (toHalf) {
                    const __fp16 h = v;
                    std::memcpy(&half[j], &h, 2);
                } else
                    floats[j] = v;
            }
            if (toHalf)
                write(reinterpret_cast<const char *>(half.data()), n * 2);
            else
                write(reinterpret_cast<const char *>(floats.data()), n * 4);
            begin += n;
        }
    }
    write(residual.constData() + pos, residual.size() - pos);
    require(out.pos() == recipe.at("size").get<qint64>() &&
                hash.result().toHex().toStdString() == recipe.at("sha256").get<std::string>(),
            "Expanded Core ML weights did not pass verification");
    require(out.flush(), "Cannot flush expanded Core ML weights");
}
class CoreSam final : public SamInference {
    QTemporaryDir workspace;
    MLModel *encoder = nil, *decoder = nil;
    NSDictionary<NSString *, MLMultiArray *> *features = nil;
    MLModel *load(const QString &root, const QString &name, const uchar *mapping, quint64 size) {
        const QString recipe = root + "/" + name, package = workspace.filePath(name + ".mlpackage");
        const QString data = package + "/Data/com.apple.CoreML";
        require(QDir().mkpath(data + "/weights") &&
                    QFile::copy(recipe + "/Manifest.json", package + "/Manifest.json") &&
                    QFile::copy(recipe + "/model.mlmodel", data + "/model.mlmodel"),
                "Cannot stage Core ML package");
        expandBlob(recipe, data + "/weights/weight.bin", mapping, size);
        NSError *err = nil;
        NSURL *compiled = [MLModel compileModelAtURL:[NSURL fileURLWithPath:package.toNSString()] error:&err];
        require(compiled != nil, "Compile SAM model", err);
        NSURL *url = [NSURL fileURLWithPath:workspace.filePath(name + ".mlmodelc").toNSString()];
        BOOL moved = [[NSFileManager defaultManager] moveItemAtURL:compiled toURL:url error:&err];
        if (!moved)
            [[NSFileManager defaultManager] removeItemAtURL:compiled error:nullptr];
        require(moved, "Stage compiled SAM model", err);
        auto cfg = [MLModelConfiguration new];
        cfg.computeUnits = MLComputeUnitsCPUAndGPU;
        MLModel *model = [MLModel modelWithContentsOfURL:url configuration:cfg error:&err];
        require(model != nil, "Load SAM model on Apple GPU", err);
        return model;
    }
    static MLMultiArray *array(NSArray<NSNumber *> *shape, MLMultiArrayDataType type) {
        NSError *err = nil;
        auto a = [[MLMultiArray alloc] initWithShape:shape dataType:type error:&err];
        require(a != nil, "Allocate SAM tensor", err);
        return a;
    }
    static id<MLFeatureProvider> run(MLModel *model, NSDictionary *inputs) {
        NSError *err = nil;
        auto feed = [[MLDictionaryFeatureProvider alloc] initWithDictionary:inputs error:&err];
        require(feed != nil, "Prepare SAM inputs", err);
        auto result = [model predictionFromFeatures:feed error:&err];
        require(result != nil, "Run SAM prediction", err);
        return result;
    }

  public:
    explicit CoreSam(const QString &file) {
        @autoreleasepool {
            QFile weights(file);
            require(weights.open(QIODevice::ReadOnly) && weights.size() == 323476296,
                    "Incorrect SAM model file");
            QCryptographicHash verify(QCryptographicHash::Sha256);
            require(verify.addData(&weights) &&
                        verify.result().toHex() ==
                            "2012733a0de5d03efd1bba550a2847c4551be9ef2e0d497c83074df66189f780",
                    "SAM model verification failed");
            auto data = weights.map(0, weights.size());
            require(data && workspace.isValid(), "Map SAM model and create workspace");
            QString root =
                QDir(QCoreApplication::applicationDirPath()).filePath("../Resources/models/sam2-coreml");
            if (!QFile::exists(root + "/encoder/recipe.json"))
                root = QDir(QCoreApplication::applicationDirPath()).filePath("models/sam2-coreml");
            encoder = load(root, "encoder", data, weights.size());
            decoder = load(root, "decoder", data, weights.size());
        }
    }
    QString device() const override {
        return "Core ML CPU + Apple GPU";
    }
    void encode(std::span<float> input) override {
        @autoreleasepool {
            auto image = array(@[ @1, @3, @1024, @1024 ], MLMultiArrayDataTypeFloat32);
            require(input.size() == NSUInteger(image.count), "Unexpected encoder image size");
            std::memcpy(image.dataPointer, input.data(), input.size_bytes());
            auto result = run(encoder, @{@"image" : image});
            NSMutableDictionary *cached = [NSMutableDictionary dictionary];
            for (NSString *key in @[ @"feature0", @"feature1", @"embedding" ]) {
                auto tensor = [result featureValueForName:key].multiArrayValue;
                require(tensor != nil, "Missing SAM encoder feature");
                cached[key] = tensor;
            }
            features = cached;
        }
    }
    SamLogits decode(std::span<float> coords, std::span<int64_t> labels) override {
        @autoreleasepool {
            auto count = @(labels.size());
            auto points = array(@[ @1, @1, count, @2 ], MLMultiArrayDataTypeFloat32);
            auto prompt = array(@[ @1, @1, count ], MLMultiArrayDataTypeInt32);
            std::memcpy(points.dataPointer, coords.data(), coords.size_bytes());
            auto *l = static_cast<int32_t *>(prompt.dataPointer);
            for (size_t i = 0; i < labels.size(); ++i)
                l[i] = int32_t(labels[i]);
            NSMutableDictionary *feed = [features mutableCopy];
            feed[@"points"] = points;
            feed[@"labels"] = prompt;
            auto result = run(decoder, feed);
            MLMultiArray *m = [result featureValueForName:@"masks"].multiArrayValue,
                         *s = [result featureValueForName:@"scores"].multiArrayValue;
            require(m.shape.count == 5 && s.shape.count == 3 && m.dataType == MLMultiArrayDataTypeFloat32 &&
                        s.dataType == MLMultiArrayDataTypeFloat32,
                    "Invalid SAM output features");
            SamLogits out;
            out.width = m.shape[4].intValue;
            out.height = m.shape[3].intValue;
            const auto k = m.shape[2].intValue;
            require(k == 3 && s.count == k && out.width == 256 && out.height == 256,
                    "Invalid SAM output dimensions");
            const auto *v = static_cast<const float *>(m.dataPointer),
                       *scores = static_cast<const float *>(s.dataPointer);
            const auto sk = m.strides[2].integerValue, sy = m.strides[3].integerValue,
                       sx = m.strides[4].integerValue;
            out.values.reserve(size_t(k) * out.height * out.width);
            for (int n = 0; n < k; ++n) {
                out.scores.push_back(scores[n * s.strides[2].integerValue]);
                for (int y = 0; y < out.height; ++y)
                    for (int x = 0; x < out.width; ++x)
                        out.values.push_back(v[n * sk + y * sy + x * sx]);
            }
            return out;
        }
    }
};
}
std::unique_ptr<SamInference> make_sam_inference(const QString &file) {
    return std::make_unique<CoreSam>(file);
}
QImage native_segmentation_preview(const GpuFrame &, QSize) {
    throw std::runtime_error("Missing host-backed Metal selection frame");
}
}

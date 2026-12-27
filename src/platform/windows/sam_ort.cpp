// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "sam_inference.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <onnxruntime_cxx_api.h>
namespace rawdev::gui {
QString configure_sam_gpu(Ort::SessionOptions &);
struct OrtSam final : SamInference {
    explicit OrtSam(const QString &);
    QString device() const override {
        return adapter;
    }
    void encode(std::span<float>) override;
    SamLogits decode(std::span<float>, std::span<int64_t>) override;
    Ort::Env env{ORT_LOGGING_LEVEL_ERROR, "RawProcessing selection"};
    QFile weights;
    uchar *mapping{};
    QString adapter;
    std::unique_ptr<Ort::Session> encoder, decoder;
    std::vector<Ort::Value> features;
    ~OrtSam() {
        features.clear();
        decoder.reset();
        encoder.reset();
        if (mapping)
            weights.unmap(mapping);
    }
};
OrtSam::OrtSam(const QString &weights) {
    auto &p = *this;
    p.env.DisableTelemetryEvents();
    p.weights.setFileName(weights);
    if (!p.weights.open(QIODevice::ReadOnly))
        throw std::runtime_error("Cannot open installed SAM model");
    p.mapping = p.weights.map(0, p.weights.size());
    if (!p.mapping)
        throw std::runtime_error("Cannot map installed model weights");
    const auto graphs = QDir(QCoreApplication::applicationDirPath()).filePath("models/sam2-base-plus");
    Ort::SessionOptions options;
    options.SetIntraOpNumThreads(8);
    options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    options.DisableMemPattern();
    options.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
    p.adapter = configure_sam_gpu(options);
    options.AddExternalInitializersFromFilesInMemory(
        {ORT_TSTR("model.safetensors")}, {reinterpret_cast<char *>(p.mapping)}, {size_t(p.weights.size())});
    p.encoder = std::make_unique<Ort::Session>(
        p.env, QFileInfo(QDir(graphs).filePath("encoder.onnx")).filesystemFilePath().c_str(), options);
    p.decoder = std::make_unique<Ort::Session>(
        p.env, QFileInfo(QDir(graphs).filePath("decoder.onnx")).filesystemFilePath().c_str(), options);
}
void OrtSam::encode(std::span<float> pixels) {
    const std::array<int64_t, 4> size{1, 3, 1024, 1024};
    auto tensor =
        Ort::Value::CreateTensor<float>(Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault),
                                        pixels.data(), pixels.size(), size.data(), size.size());
    const char *names[]{"image"}, *outputs[]{"feature0", "feature1", "embedding"};
    features = encoder->Run(Ort::RunOptions{}, names, &tensor, 1, outputs, 3);
}
SamLogits OrtSam::decode(std::span<float> coords, std::span<int64_t> labels) {
    const std::array<int64_t, 4> ps{1, 1, int64_t(labels.size()), 2};
    const std::array<int64_t, 3> ls{1, 1, int64_t(labels.size())};
    const auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    std::vector<Ort::Value> input;
    for (auto &f : features) {
        const auto info = f.GetTensorTypeAndShapeInfo();
        const auto shape = info.GetShape();
        input.push_back(Ort::Value::CreateTensor<float>(memory, f.GetTensorMutableData<float>(),
                                                        info.GetElementCount(), shape.data(), shape.size()));
    }
    input.push_back(
        Ort::Value::CreateTensor<float>(memory, coords.data(), coords.size(), ps.data(), ps.size()));
    input.push_back(
        Ort::Value::CreateTensor<int64_t>(memory, labels.data(), labels.size(), ls.data(), ls.size()));
    const char *names[]{"feature0", "feature1", "embedding", "points", "labels"},
        *outputs[]{"masks", "scores"};
    auto results = decoder->Run(Ort::RunOptions{}, names, input.data(), input.size(), outputs, 2);
    const auto shape = results[0].GetTensorTypeAndShapeInfo().GetShape();
    const int w = int(shape.back()), h = int(shape[shape.size() - 2]);
    const auto count = results[1].GetTensorTypeAndShapeInfo().GetElementCount();
    const auto *values = results[0].GetTensorData<float>(), *scores = results[1].GetTensorData<float>();
    return {w, h, {values, values + count * size_t(w) * h}, {scores, scores + count}};
}
std::unique_ptr<SamInference> make_sam_inference(const QString &file) {
    return std::make_unique<OrtSam>(file);
}
}

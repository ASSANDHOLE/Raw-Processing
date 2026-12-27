// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "../../rawnind.hpp"
#include <dml_provider_factory.h>
#include <memory>
#include <mutex>
#include <onnxruntime_cxx_api.h>
#include <windows.h>

namespace rawdev {
namespace {
struct BayerRuntime {
    Ort::Env env{ORT_LOGGING_LEVEL_WARNING, "RawNIND Bayer"};
    Ort::Session session{nullptr};
    Ort::MemoryInfo memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    BayerRuntime() {
        std::wstring exe(32768, L'\0');
        auto n = GetModuleFileNameW(nullptr, exe.data(), DWORD(exe.size()));
        if (!n || n >= exe.size())
            throw std::runtime_error("Cannot locate the RawNIND installation");
        exe.resize(n);
        const auto path =
            std::filesystem::path(exe).parent_path() / L"models/rawnind-bayer-v1/model_bayer.onnx";
        if (!std::filesystem::is_regular_file(path))
            throw std::runtime_error(
                "Bundled RawNIND Bayer model is missing. Repair the Raw Processing installation.");
        env.DisableTelemetryEvents();
        Ort::SessionOptions options;
        options.DisableMemPattern();
        options.SetExecutionMode(ORT_SEQUENTIAL);
        options.AddConfigEntry("session.disable_cpu_ep_fallback", "1");
        const OrtDmlApi *dml{};
        Ort::ThrowOnError(Ort::GetApi().GetExecutionProviderApi("DML", ORT_API_VERSION,
                                                                reinterpret_cast<const void **>(&dml)));
        OrtDmlDeviceOptions gpu{OrtDmlPerformancePreference::HighPerformance, OrtDmlDeviceFilter::Gpu};
        Ort::ThrowOnError(dml->SessionOptionsAppendExecutionProvider_DML2(options, &gpu));
        session = Ort::Session(env, path.c_str(), options);
    }
};
}
void run_rawnind_tile(std::span<float> packed, std::span<float> camera) {
    // The Qt pool retires idle workers. Releasing an ORT session from a Windows TLS
    // destructor can wait on other threads while the loader lock is held. Keep a
    // process-owned session and serialize Run, as required by DirectML.
    static std::mutex mutex;
    static std::unique_ptr<BayerRuntime> runtime;
    std::lock_guard lock(mutex);
    try {
        if (!runtime)
            runtime = std::make_unique<BayerRuntime>();
        constexpr int64_t is[] = {1, 4, 512, 512}, os[] = {1, 3, 1024, 1024};
        auto input = Ort::Value::CreateTensor<float>(runtime->memory, packed.data(), packed.size(), is, 4);
        auto output = Ort::Value::CreateTensor<float>(runtime->memory, camera.data(), camera.size(), os, 4);
        const char *inputs[] = {"input"}, *outputs[] = {"output"};
        runtime->session.Run(Ort::RunOptions{}, inputs, &input, 1, outputs, &output, 1);
    } catch (const Ort::Exception &e) {
        runtime.reset();
        throw std::runtime_error(std::string("RawNIND Bayer GPU inference failed: ") + e.what());
    }
}
}

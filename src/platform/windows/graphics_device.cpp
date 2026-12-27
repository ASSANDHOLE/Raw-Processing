// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "graphics_device.hpp"
#include <stdexcept>

namespace rawdev::gui {
Microsoft::WRL::ComPtr<IDXGIAdapter1> hardware_adapter() {
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        throw std::runtime_error("Cannot enumerate graphics adapters");
    ComPtr<IDXGIFactory6> preferred;
    factory.As(&preferred);
    constexpr D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    for (UINT index = 0;; ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        const auto hr = preferred
            ? preferred->EnumAdapterByGpuPreference(index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter))
            : factory->EnumAdapters1(index, &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND)
            break;
        if (FAILED(hr))
            throw std::runtime_error("Graphics adapter enumeration failed");
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
            SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &level, 1,
                                        D3D11_SDK_VERSION, nullptr, nullptr, nullptr)))
            return adapter;
    }
    throw std::runtime_error("A hardware adapter supporting Direct3D 11 feature level 11.0 is required.");
}
}

// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

namespace rawdev::gui {
Microsoft::WRL::ComPtr<IDXGIAdapter1> hardware_adapter();
struct NativeGpuImage {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    HANDLE handle{};
    unsigned key{};
    ~NativeGpuImage() {
        if (handle)
            CloseHandle(handle);
    }
};
}

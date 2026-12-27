// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/editor.hpp"
#include <d3d11.h>
#include <wrl/client.h>

namespace rawdev::gui {
class GpuOptics {
  public:
    explicit GpuOptics(ID3D11Device *device);
    std::shared_ptr<const Image> correct(ID3D11Device *device, ID3D11DeviceContext *context,
                                         std::shared_ptr<const Image> source, const OpticalMap &map,
                                         const RawFrame &frame, float strength, const CancelCheck &cancel);

  private:
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> prepare_, warp_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> constants_;
};
}

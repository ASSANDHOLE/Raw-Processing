// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "gpu_optics.hpp"
#include "gpu_optics_parameters.hpp"
#include "optics_shader.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <d3dcompiler.h>
#include <sstream>

namespace rawdev::gui {
using Microsoft::WRL::ComPtr;
namespace {
void check(HRESULT hr, const char *stage) {
    if (FAILED(hr)) {
        std::ostringstream msg;
        msg << stage << " (0x" << std::hex << unsigned(hr) << ")";
        throw std::runtime_error(msg.str());
    }
}
struct Buffer {
    ComPtr<ID3D11Buffer> data;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    Buffer(ID3D11Device *dev, unsigned count, unsigned stride, UINT bind, bool staging = false) {
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = count * stride;
        d.Usage = staging ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT;
        d.BindFlags = bind;
        d.CPUAccessFlags = staging ? D3D11_CPU_ACCESS_READ : 0;
        d.MiscFlags = staging ? 0 : D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        d.StructureByteStride = staging ? 0 : stride;
        check(dev->CreateBuffer(&d, nullptr, &data), "Allocate optical band");
        if (bind & D3D11_BIND_SHADER_RESOURCE) {
            D3D11_SHADER_RESOURCE_VIEW_DESC v{};
            v.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
            v.Buffer.NumElements = count;
            check(dev->CreateShaderResourceView(data.Get(), &v, &srv), "Create optical input view");
        }
        if (bind & D3D11_BIND_UNORDERED_ACCESS) {
            D3D11_UNORDERED_ACCESS_VIEW_DESC v{};
            v.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            v.Buffer.NumElements = count;
            check(dev->CreateUnorderedAccessView(data.Get(), &v, &uav), "Create optical output view");
        }
    }
    void upload(ID3D11DeviceContext *ctx, const void *src, size_t bytes) {
        D3D11_BOX box{0, 0, 0, UINT(bytes), 1, 1};
        ctx->UpdateSubresource(data.Get(), 0, &box, src, 0, 0);
    }
};
ComPtr<ID3D11ComputeShader> compile(ID3D11Device *dev, const char *entry) {
    ComPtr<ID3DBlob> code, errors;
    const auto hr =
        D3DCompile(optics_shader, sizeof(optics_shader) - 1, "optics", nullptr, nullptr, entry, "cs_5_0",
                   D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
    if (FAILED(hr) && errors)
        throw std::runtime_error(
            std::string(static_cast<const char *>(errors->GetBufferPointer()), errors->GetBufferSize()));
    check(hr, "Compile optical correction");
    ComPtr<ID3D11ComputeShader> shader;
    check(dev->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader),
          "Create optical shader");
    return shader;
}

}
GpuOptics::GpuOptics(ID3D11Device *dev) : prepare_(compile(dev, "prepare")), warp_(compile(dev, "warp")) {
    D3D11_BUFFER_DESC d{};
    d.ByteWidth = sizeof(OpticsParameters);
    d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    check(dev->CreateBuffer(&d, nullptr, &constants_), "Create optical parameters");
}
std::shared_ptr<const Image> GpuOptics::correct(ID3D11Device *dev, ID3D11DeviceContext *ctx,
                                                std::shared_ptr<const Image> src, const OpticalMap &map,
                                                const RawFrame &frame, float strength,
                                                const CancelCheck &cancel) {
    check_cancelled(cancel);
    if (!src || !std::isfinite(strength) || strength < 0 || strength > 1)
        throw std::invalid_argument("Invalid lens correction source or shading strength");
    const auto cal = map.sampling_calibration(frame);
    const bool shading = strength > 0 && (!cal.transmission.x.empty() || cal.profile_gain);
    if (!cal.warp && !shading)
        return src;
    const int w = src->width, h = src->height;
    if (w != frame.width || h != frame.height || src->pixels.size() != pixel_count(w, h))
        throw std::invalid_argument("Lens correction requires a full sensor-space image");
    // Limit scratch on 2x pixel-shift frames as well as conventional photos. A large
    // warp can span multiple input slabs; each contributes only taps in its own rows.
    const int src_rows = std::min(h, std::max(1, int((24u << 20) / (sizeof(Rgb) * w))));
    const int dst_rows = std::min({h, 256, std::max(1, int((8u << 20) / (sizeof(Rgb) * w)))});
    Buffer input(dev, w * src_rows, sizeof(Rgb), D3D11_BIND_SHADER_RESOURCE);
    Buffer prepared(dev, w * src_rows, sizeof(Rgb), D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
    Buffer result(dev, w * dst_rows, sizeof(Rgb), D3D11_BIND_UNORDERED_ACCESS);
    Buffer staging(dev, w * dst_rows, sizeof(Rgb), 0, true);
    std::optional<Buffer> coordinates, gains;
    std::vector<float> xy;
    std::vector<Rgb> gain;
    if (cal.profile_map)
        coordinates.emplace(dev, unsigned(w * dst_rows), unsigned(6 * sizeof(float)), D3D11_BIND_SHADER_RESOURCE);
    if (cal.profile_gain && shading) {
        gains.emplace(dev, unsigned(w * src_rows), unsigned(sizeof(Rgb)), D3D11_BIND_SHADER_RESOURCE);
        gain.resize(size_t(w) * src_rows);
    }
    OpticsParameters p{};
    std::vector<std::array<float,2>> points;
    fill_optics_parameters(p, points, cal, w, h, shading, strength);
    Buffer tables(dev, unsigned(points.size()), 2 * sizeof(float), D3D11_BIND_SHADER_RESOURCE);
    tables.upload(ctx, points.data(), points.size() * sizeof(points[0]));
    auto dispatch = [&](ID3D11ComputeShader *shader, Buffer &out,
                        std::array<ID3D11ShaderResourceView *, 5> views, int rows) {
        ctx->UpdateSubresource(constants_.Get(), 0, nullptr, &p, 0, 0);
        auto *cb = constants_.Get();
        auto *target = out.uav.Get();
        ctx->CSSetShader(shader, nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, &cb);
        ctx->CSSetShaderResources(0, UINT(views.size()), views.data());
        ctx->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
        ctx->Dispatch((w + 15) / 16, (rows + 7) / 8, 1);
        views.fill(nullptr);
        target = nullptr;
        ctx->CSSetShaderResources(0, UINT(views.size()), views.data());
        ctx->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
    };
    auto out = std::make_shared<Image>(w, h);
    for (int y = 0; y < h; y += dst_rows) {
        check_cancelled(cancel);
        const int n = std::min(dst_rows, h - y);
        p.image[2] = y;
        p.image[3] = n;
        if (coordinates) {
            xy.resize(size_t(w) * n * 6);
            map.coordinate_rows(y, n, xy);
            coordinates->upload(ctx, xy.data(), xy.size() * sizeof(float));
        }
        const auto [first, end] = source_rows(cal, y, n, h, xy);
        for (int sy = first; sy < end; sy += src_rows) {
            check_cancelled(cancel);
            const int m = std::min(src_rows, end - sy);
            p.slab[0] = sy;
            p.slab[1] = m;
            p.slab[2] = sy == first;
            p.slab[3] = sy + m == end;
            const auto bytes = size_t(m) * w * sizeof(Rgb);
            input.upload(ctx, src->pixels.data() + size_t(sy) * w, bytes);
            if (gains) {
                for (int r = 0; r < m; ++r)
                    map.profile_gain_row(sy + r, std::span<Rgb>(gain).subspan(size_t(r) * w, w));
                gains->upload(ctx, gain.data(), bytes);
            }
            dispatch(
                prepare_.Get(), prepared,
                {input.srv.Get(), tables.srv.Get(), gains ? gains->srv.Get() : nullptr, nullptr, nullptr}, m);
            dispatch(warp_.Get(), result,
                     {nullptr, tables.srv.Get(), nullptr, coordinates ? coordinates->srv.Get() : nullptr,
                      prepared.srv.Get()},
                     n);
        }
        D3D11_BOX box{0, 0, 0, UINT(size_t(w) * n * sizeof(Rgb)), 1, 1};
        ctx->CopySubresourceRegion(staging.data.Get(), 0, 0, 0, 0, result.data.Get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        check(ctx->Map(staging.data.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Read GPU-corrected lens band");
        std::memcpy(out->pixels.data() + size_t(w) * y, mapped.pData, box.right);
        ctx->Unmap(staging.data.Get(), 0);
    }
    check_cancelled(cancel);
    validate_finite(*out);
    return out;
}
}

// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "segmentation_backend.hpp"
#include <onnxruntime_cxx_api.h>
#include "graphics_device.hpp"
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <dml_provider_factory.h>
#include <algorithm>
#include <cstring>
#include <cmath>
namespace rawdev::gui {
using Microsoft::WRL::ComPtr;
namespace {
void check(HRESULT hr, const char *message) {
    if (FAILED(hr))
        throw std::runtime_error(message);
}
}
QImage native_segmentation_preview(const GpuFrame &frame, QSize target) {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    check(D3D11CreateDevice(hardware_adapter().Get(), D3D_DRIVER_TYPE_UNKNOWN,
                            nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context),
          "Cannot create segmentation preview GPU");
    ComPtr<ID3D11Device1> device1;
    check(device.As(&device1), "Cannot open shared photo");
    ComPtr<ID3D11Texture2D> source;
    check(device1->OpenSharedResource1(frame.native->handle, IID_PPV_ARGS(&source)),
          "Cannot access developed photo");
    D3D11_TEXTURE2D_DESC desc{};
    source->GetDesc(&desc);
    desc.MipLevels = 0;
    desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> photo;
    check(device->CreateTexture2D(&desc, nullptr, &photo), "Cannot allocate inference preview");
    ComPtr<IDXGIKeyedMutex> mutex;
    check(source.As(&mutex), "Cannot synchronize photo");
    if (mutex->AcquireSync(1, 3000) != S_OK)
        throw std::runtime_error("Photo is still being published; try selection again");
    context->CopySubresourceRegion(photo.Get(), 0, 0, 0, 0, source.Get(), 0, nullptr);
    check(mutex->ReleaseSync(1), "Cannot release photo");
    ComPtr<ID3D11ShaderResourceView> view;
    check(device->CreateShaderResourceView(photo.Get(), nullptr, &view), "Cannot sample photo");
    context->GenerateMips(view.Get());
    constexpr char code[] = R"(
Texture2D<float4> photo:register(t0); SamplerState sampling:register(s0);
RWTexture2D<float4> output:register(u0); cbuffer Params:register(b0){ uint flip; float mip; uint2 size; };
[numthreads(16,16,1)] void main(uint3 p:SV_DispatchThreadID) {
 if(any(p.xy>=size))return;
 float2 uv=(float2(p.xy)+.5)/float2(size);
 if(flip&4) uv=uv.yx; if(flip&1) uv.x=1-uv.x; if(flip&2) uv.y=1-uv.y;
 float3 a=photo.SampleLevel(sampling,uv,mip).rgb;
 float3 c=float3(dot(a,float3(1.660491002,-.587641139,-.072849863)),
 dot(a,float3(-.124550475,1.132899897,-.008349423)),dot(a,float3(-.018150763,-.100578898,1.118729661)));
 c=saturate(c/(1+max(0,dot(c,float3(.2126,.7152,.0722)))));
 c=float3(c.r<=.0031308?12.92*c.r:1.055*pow(c.r,1/2.4)-.055,
 c.g<=.0031308?12.92*c.g:1.055*pow(c.g,1/2.4)-.055,
 c.b<=.0031308?12.92*c.b:1.055*pow(c.b,1/2.4)-.055);
 output[p.xy]=float4(c,1);
})";
    ComPtr<ID3DBlob> blob, error;
    check(D3DCompile(code, sizeof(code), nullptr, nullptr, nullptr, "main", "cs_5_0",
                     D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &error),
          "Cannot compile model preview");
    ComPtr<ID3D11ComputeShader> shader;
    check(device->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &shader),
          "Cannot create model preview shader");
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    ComPtr<ID3D11SamplerState> sampler;
    check(device->CreateSamplerState(&sd, &sampler), "Cannot create model sampler");
    struct Parameters {
        unsigned flip;
        float mip;
        unsigned size[2]{};
    } parameters{unsigned(frame.orientation),
                 std::max(0.f, std::log2(float(std::max(frame.width, frame.height)) /
                                         std::max(target.width(), target.height()))),
                 {unsigned(target.width()), unsigned(target.height())}};
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(parameters);
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = &parameters;
    ComPtr<ID3D11Buffer> constants;
    check(device->CreateBuffer(&bd, &init, &constants), "Cannot create model parameters");
    desc = {};
    desc.Width = target.width();
    desc.Height = target.height();
    desc.ArraySize = desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    ComPtr<ID3D11Texture2D> output, staging;
    check(device->CreateTexture2D(&desc, nullptr, &output), "Cannot allocate model thumbnail");
    ComPtr<ID3D11UnorderedAccessView> uav;
    check(device->CreateUnorderedAccessView(output.Get(), nullptr, &uav), "Cannot write model thumbnail");
    context->CSSetShader(shader.Get(), nullptr, 0);
    auto *s = sampler.Get();
    context->CSSetSamplers(0, 1, &s);
    auto *v = view.Get();
    context->CSSetShaderResources(0, 1, &v);
    auto *u = uav.Get();
    context->CSSetUnorderedAccessViews(0, 1, &u, nullptr);
    auto *b = constants.Get();
    context->CSSetConstantBuffers(0, 1, &b);
    context->Dispatch((target.width() + 15) / 16, (target.height() + 15) / 16, 1);
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(device->CreateTexture2D(&desc, nullptr, &staging), "Cannot read model thumbnail");
    context->CopyResource(staging.Get(), output.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Cannot read developed model input");
    QImage result(target, QImage::Format_RGBA8888);
    for (int y = 0; y < target.height(); ++y)
        std::memcpy(result.scanLine(y), static_cast<const char *>(mapped.pData) + y * mapped.RowPitch,
                    target.width() * 4);
    context->Unmap(staging.Get(), 0);
    return result;
}
QString configure_sam_gpu(Ort::SessionOptions &options) {
    const auto preferred = hardware_adapter();
    ComPtr<IDXGIFactory1> factory;
    check(preferred->GetParent(IID_PPV_ARGS(&factory)), "Cannot enumerate inference adapters");
    DXGI_ADAPTER_DESC1 target{};
    check(preferred->GetDesc1(&target), "Cannot identify inference adapter");
    for (UINT index = 0;; ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        check(factory->EnumAdapters1(index, &adapter), "Cannot locate hardware inference adapter");
        DXGI_ADAPTER_DESC1 info{};
        check(adapter->GetDesc1(&info), "Cannot identify inference adapter");
        if (info.AdapterLuid.LowPart == target.AdapterLuid.LowPart &&
            info.AdapterLuid.HighPart == target.AdapterLuid.HighPart) {
            Ort::ThrowOnError(OrtSessionOptionsAppendExecutionProvider_DML(options, int(index)));
            return "DirectML GPU · " + QString::fromWCharArray(info.Description);
        }
    }
}
}

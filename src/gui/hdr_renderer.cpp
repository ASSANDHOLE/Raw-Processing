// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "hdr_renderer.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <list>
#include <stdexcept>
#include <vector>

#ifdef Q_OS_WIN
#include "graphics_device.hpp"
#include <QWidget>
#include <QGuiApplication>
#include "rawdev/editor.hpp"
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <qfloat16.h>
#include <windows.h>
#include <wrl/client.h>

namespace rawdev::gui {
using Microsoft::WRL::ComPtr;
namespace {
void check(HRESULT status, const char *stage) {
    if (FAILED(status))
        throw std::runtime_error(
            QString("%1 (0x%2)").arg(stage).arg(unsigned(status), 8, 16, QChar('0')).toStdString());
}
ComPtr<IDXGIFactory2> factory() {
    ComPtr<IDXGIFactory2> value;
    check(CreateDXGIFactory1(IID_PPV_ARGS(&value)), "Create DXGI factory");
    return value;
}
float white_level(const wchar_t *device_name) {
    // The display topology can change between size query and enumeration.
    for (int retry = 0; retry < 3; ++retry) {
        UINT paths_count{}, modes_count{};
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths_count, &modes_count) != ERROR_SUCCESS)
            break;
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(paths_count);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(modes_count);
        const auto status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths_count, paths.data(),
                                               &modes_count, modes.data(), nullptr);
        if (status == ERROR_INSUFFICIENT_BUFFER)
            continue;
        if (status != ERROR_SUCCESS)
            break;
        paths.resize(paths_count);
        for (const auto &path : paths) {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
            source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
                             path.sourceInfo.adapterId, path.sourceInfo.id};
            if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
                _wcsicmp(source.viewGdiDeviceName, device_name) != 0)
                continue;
            DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
            white.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof(white),
                            path.targetInfo.adapterId, path.targetInfo.id};
            if (DisplayConfigGetDeviceInfo(&white.header) == ERROR_SUCCESS && white.SDRWhiteLevel > 0)
                return float(white.SDRWhiteLevel) * 0.08f;
        }
    }
    return 0;
}
// Use a full-screen triangle. Direct presentation samples the entire developed
// linear-light image pyramid; legacy readback previews use the same display transform.
constexpr char shader[] = R"hlsl(
Texture2D<float4> photo : register(t0);
Texture2D<float4> overlay : register(t1);
SamplerState image_sampler : register(s0);
cbuffer Parameters : register(b0) { float4 image_rect; float4 display; float4 source; float4 highlights; float4 overlay_offset; };
float4 vs_main(uint id : SV_VertexID) : SV_Position {
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p.x * 2 - 1, 1 - p.y * 2, 0, 1);
}
float3 linear_srgb(float3 x) {
    return float3(x.r <= 0.04045 ? x.r / 12.92 : pow((x.r + 0.055) / 1.055, 2.4),
                  x.g <= 0.04045 ? x.g / 12.92 : pow((x.g + 0.055) / 1.055, 2.4),
                  x.b <= 0.04045 ? x.b / 12.92 : pow((x.b + 0.055) / 1.055, 2.4));
}
float3 shoulder(float3 rgb) {
    float peak=highlights.x;
    if(peak<=0) return rgb;
    float knee=display.z>.5 && peak>1 ? max(1.,.8*peak) : .8*peak;
    float m=max(rgb.r,max(rgb.g,rgb.b));
    if(m<=knee) return rgb;
    float span=peak-knee, excess=m-knee;
    return rgb*((knee+span*(excess/(span+excess)))/m);
}
float4 ps_main(float4 position : SV_Position) : SV_Target {
    float3 rgb = linear_srgb(highlights.yzw) * source.z;
    float2 canvas_position = position.xy - overlay_offset.zw;
    float2 uv = (canvas_position - image_rect.xy) / max(image_rect.zw, 0.0001);
    if (all(uv >= 0) && all(uv < 1) && all(image_rect.zw > 0)) {
        uint orientation = uint(source.x);
        float4 p;
        if (source.y == 0) {
            uint width, height;
            photo.GetDimensions(width, height);
            int2 size = (orientation & 4) ? int2(height,width) : int2(width,height);
            // Select the oriented pixel before mirroring. Integer Load avoids
            // normalized-coordinate rounding at 100%/200% pixel boundaries.
            int2 q = clamp(int2(floor((canvas_position-image_rect.xy)*(float2(size)/image_rect.zw))),0,size-1);
            if (orientation & 4) q = q.yx;
            if (orientation & 1) q.x = int(width) - 1 - q.x;
            if (orientation & 2) q.y = int(height) - 1 - q.y;
            p = photo.Load(int3(q,0));
        } else {
            if (orientation & 4) uv = uv.yx;
            if (orientation & 1) uv.x = 1 - uv.x;
            if (orientation & 2) uv.y = 1 - uv.y;
            if (source.w != 0) {
                uint width, height;
                photo.GetDimensions(width,height);
                float2 xy = clamp(uv*float2(width,height)-.5, 0, float2(width-1,height-1));
                int2 a = int2(floor(xy)), b = min(a+1,int2(width-1,height-1));
                float2 f = xy-a;
                p = lerp(lerp(photo.Load(int3(a,0)),photo.Load(int3(b.x,a.y,0)),f.x),
                         lerp(photo.Load(int3(a.x,b.y,0)),photo.Load(int3(b,0)),f.x),f.y);
            } else {
                p = photo.SampleLevel(image_sampler, uv, display.w);
            }
        }
        if (display.z > .5) p.rgb=shoulder(p.rgb);
        float3 wide = float3(dot(p.rgb, float3(1.660491002, -0.587641139, -0.072849863)),
                            dot(p.rgb, float3(-0.124550475, 1.132899897, -0.008349423)),
                            dot(p.rgb, float3(-0.018150763, -0.100578898, 1.118729661)));
        if (display.z < 0.5) wide = saturate(shoulder(wide));
        rgb = lerp(rgb, wide * display.x, p.a);
    }
    float4 ui = overlay.Load(int3(int2(position.xy) + int2(overlay_offset.xy), 0));
    rgb = lerp(rgb, linear_srgb(ui.rgb) * display.y, ui.a);
    // Bound only to finite FP16 representability, never to SDR [0,1].
    return float4(clamp(rgb, -65504.0, 65504.0), 1);
}
)hlsl";
ComPtr<ID3DBlob> compile(const char *entry, const char *target) {
    ComPtr<ID3DBlob> code, error;
    const auto status =
        D3DCompile(shader, sizeof(shader) - 1, "rawdev_hdr", nullptr, nullptr, entry, target,
                   D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &error);
    if (FAILED(status) && error)
        throw std::runtime_error(
            std::string(static_cast<const char *>(error->GetBufferPointer()), error->GetBufferSize()));
    check(status, "Compile HDR shader");
    return code;
}
}

DisplayInfo query_display(std::uintptr_t window) {
    const auto monitor = MonitorFromWindow(reinterpret_cast<HWND>(window), MONITOR_DEFAULTTONEAREST);
    auto current = factory(); // A fresh factory avoids stale output capabilities after HDR changes.
    for (UINT a = 0;; ++a) {
        ComPtr<IDXGIAdapter1> adapter;
        const auto status = current->EnumAdapters1(a, &adapter);
        if (status == DXGI_ERROR_NOT_FOUND)
            break;
        check(status, "Enumerate display adapter");
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIOutput> output;
            const auto found = adapter->EnumOutputs(i, &output);
            if (found == DXGI_ERROR_NOT_FOUND)
                break;
            check(found, "Enumerate display");
            DXGI_OUTPUT_DESC desc{};
            check(output->GetDesc(&desc), "Read display");
            if (desc.Monitor != monitor)
                continue;
            DisplayInfo info;
            info.name = QString::fromWCharArray(desc.DeviceName);
            DXGI_ADAPTER_DESC1 ad{};
            check(adapter->GetDesc1(&ad), "Read display adapter");
            info.adapter = QString::fromWCharArray(ad.Description);
            ComPtr<IDXGIOutput6> output6;
            if (SUCCEEDED(output.As(&output6))) {
                DXGI_OUTPUT_DESC1 extended{};
                check(output6->GetDesc1(&extended), "Read HDR capabilities");
                info.hdr = extended.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
                info.peak_nits = extended.MaxLuminance;
                info.bits_per_color = extended.BitsPerColor;
            }
            if (info.hdr) {
                const auto white = white_level(desc.DeviceName);
                info.white_known = white > 0 && std::isfinite(white);
                info.white_nits = info.white_known ? white : 80.0f;
            }
            return info;
        }
    }
    return {};
}

struct HdrRenderer::Impl {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain3> swapchain;
    ComPtr<ID3D11Texture2D> target, photo, overlay;
    ComPtr<ID3D11RenderTargetView> target_view;
    ComPtr<ID3D11ShaderResourceView> photo_view, overlay_view;
    ComPtr<ID3D11VertexShader> vertex;
    ComPtr<ID3D11PixelShader> pixel;
    ComPtr<ID3D11Buffer> parameters;
    ComPtr<ID3D11SamplerState> point, linear;
    HANDLE frame_ready{};
    bool frame_slot{};
    ~Impl() { if (frame_ready) CloseHandle(frame_ready); }
    QSize size, target_size;
    QPoint read_origin;
    struct PanStyle {
        QSizeF image_size;
        float white, ui_white, mip_level, peak;
        bool hdr, smooth;
        QColor background;
        qint64 overlay;
        bool operator==(const PanStyle &) const = default;
    };
    std::optional<PanStyle> pan_style;
    QPointF pan_anchor;
    QPoint pan_overlay_offset;
    qint64 photo_key{}, overlay_key{};
    std::shared_ptr<const GpuFrame> frame;
    ComPtr<ID3D11Texture2D> probe;
    QPoint probe_at{-1, -1};
    ComPtr<ID3D11RasterizerState> scissor;
    struct Tile {
        int level{}, x{}, y{};
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11ShaderResourceView> view;
    };
    std::list<Tile> tiles;
    ID3D11ShaderResourceView *visibleTile(int level, int x, int y, QRect area) {
        auto it = std::find_if(tiles.begin(), tiles.end(),
                               [&](const Tile &t) { return t.level == level && t.x == x && t.y == y; });
        if (it != tiles.end()) {
            tiles.splice(tiles.begin(), tiles, it);
            return tiles.front().view.Get();
        }
        // 32 RGBA32F tiles of at most 514 x 514, including the filtering border.
        if (tiles.size() == 32)
            tiles.splice(tiles.begin(), tiles, std::prev(tiles.end()));
        else
            tiles.emplace_front();
        auto &t = tiles.front();
        const auto &image = *frame->levels[level];
        QImage pixels(area.size(), QImage::Format_RGBA32FPx4);
        if (pixels.isNull())
            throw std::bad_alloc();
        for (int row = 0; row < area.height(); ++row) {
            auto *dest = reinterpret_cast<float *>(pixels.scanLine(row));
            const auto *src = image.pixels.data() + size_t(area.y() + row) * image.width + area.x();
            for (int col = 0; col < area.width(); ++col, dest += 4) {
                std::memcpy(dest, src[col].data(), sizeof(Rgb));
                dest[3] = 1.f;
            }
        }
        texture(pixels, DXGI_FORMAT_R32G32B32A32_FLOAT, t.texture, t.view);
        t.level = level;
        t.x = x;
        t.y = y;
        return t.view.Get();
    }
    std::uint64_t frames{};
    void texture(const QImage &image, DXGI_FORMAT format, ComPtr<ID3D11Texture2D> &texture,
                 ComPtr<ID3D11ShaderResourceView> &view) {
        D3D11_TEXTURE2D_DESC desc{};
        if (texture)
            texture->GetDesc(&desc);
        if (!texture || desc.Width != UINT(image.width()) || desc.Height != UINT(image.height())) {
            view.Reset();
            texture.Reset();
            desc = {};
            desc.Width = image.width();
            desc.Height = image.height();
            desc.MipLevels = desc.ArraySize = 1;
            desc.Format = format;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            check(device->CreateTexture2D(&desc, nullptr, &texture), "Create HDR input texture");
            check(device->CreateShaderResourceView(texture.Get(), nullptr, &view), "Create HDR texture view");
        }
        context->UpdateSubresource(texture.Get(), 0, nullptr, image.constBits(), UINT(image.bytesPerLine()),
                                   0);
    }
    void resize(QSize dimensions) {
        if (size == dimensions)
            return;
        context->OMSetRenderTargets(0, nullptr, nullptr);
        check(swapchain->ResizeBuffers(2, dimensions.width(), dimensions.height(),
                                       DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT),
              "Resize HDR swap chain");
        size = dimensions;
        pan_style.reset();
    }
    void ensureTarget(QSize dimensions) {
        if (target_size == dimensions)
            return;
        target_view.Reset();
        target.Reset();
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = dimensions.width();
        desc.Height = dimensions.height();
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        check(device->CreateTexture2D(&desc, nullptr, &target), "Create HDR target");
        check(device->CreateRenderTargetView(target.Get(), nullptr, &target_view), "Create HDR target view");
        target_size = dimensions;
    }
};
bool native_presentation_available() {
    return QGuiApplication::platformName() == "windows";
}
void configure_presenter_widget(QWidget &widget, bool painting) {
    if (native_presentation_available())
        widget.setAttribute(Qt::WA_NativeWindow);
    widget.setAttribute(Qt::WA_PaintOnScreen, painting);
    widget.setAttribute(Qt::WA_NoSystemBackground, painting);
}
HdrRenderer::HdrRenderer(std::uintptr_t window) : impl_(std::make_unique<Impl>()) {
    auto &p = *impl_;
    auto preferred = hardware_adapter();
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
    check(D3D11CreateDevice(preferred.Get(), D3D_DRIVER_TYPE_UNKNOWN,
                            nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 1, D3D11_SDK_VERSION,
                            &p.device, nullptr, &p.context),
          "Create HDR device");
    ComPtr<IDXGIDevice> dxgi_device;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> dxgi_factory;
    check(p.device.As(&dxgi_device), "Get DXGI device");
    check(dxgi_device->GetAdapter(&adapter), "Get HDR adapter");
    check(adapter->GetParent(IID_PPV_ARGS(&dxgi_factory)), "Get HDR factory");
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = desc.Height = 1;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    ComPtr<IDXGISwapChain1> chain;
    const auto hwnd = reinterpret_cast<HWND>(window);
    check(dxgi_factory->CreateSwapChainForHwnd(p.device.Get(), hwnd, &desc, nullptr, nullptr, &chain),
          "Create FP16 HDR swap chain");
    check(chain.As(&p.swapchain), "Get HDR swap chain");
    check(p.swapchain->SetMaximumFrameLatency(1), "Set presentation queue depth");
    p.frame_ready = p.swapchain->GetFrameLatencyWaitableObject();
    if (!p.frame_ready)
        throw std::runtime_error("Missing presentation readiness handle");
    UINT support{};
    check(p.swapchain->CheckColorSpaceSupport(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, &support),
          "Check scRGB support");
    if (!(support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT))
        throw std::runtime_error("scRGB presentation is unavailable");
    check(p.swapchain->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709), "Set scRGB color space");
    check(dxgi_factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER), "Configure windowed HDR");
    const auto vertex = compile("vs_main", "vs_5_0"), pixel = compile("ps_main", "ps_5_0");
    check(
        p.device->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), nullptr, &p.vertex),
        "Create HDR vertex shader");
    check(p.device->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr, &p.pixel),
          "Create HDR pixel shader");
    D3D11_BUFFER_DESC buffer{};
    buffer.ByteWidth = 80;
    buffer.Usage = D3D11_USAGE_DEFAULT;
    buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    check(p.device->CreateBuffer(&buffer, nullptr, &p.parameters), "Create HDR parameters");
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    check(p.device->CreateSamplerState(&sampler, &p.point), "Create pixel inspection sampler");
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    check(p.device->CreateSamplerState(&sampler, &p.linear), "Create interactive preview sampler");
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    raster.ScissorEnable = TRUE;
    check(p.device->CreateRasterizerState(&raster, &p.scissor), "Create visible tile rasterizer");
}
HdrRenderer::~HdrRenderer() {
    // Release all bindings before the native window can switch back to Qt raster.
    impl_->context->ClearState();
    // Flush after releasing the flip chain so immediate SDR -> HDR toggles can
    // safely create another flip chain for the same HWND.
    impl_->swapchain.Reset();
    impl_->context->Flush();
}
bool HdrRenderer::render(const QImage &photo, const QImage &overlay, const QRectF &rect, float white_nits,
                         bool smooth, bool hdr, float ui_white_nits, float mip_level, bool present,
                         QSize output_size, QColor canvas_color, bool nonblocking, float peak_ratio, QPoint overlay_offset, PanReuse pan) {
    if ((!overlay.isNull() && overlay.format() != QImage::Format_RGBA8888) ||
        (!photo.isNull() && photo.format() != QImage::Format_RGBA32FPx4) || !std::isfinite(white_nits) ||
        white_nits <= 0)
        throw std::invalid_argument("Invalid HDR presentation surface");
    auto &p = *impl_;
    p.resize(output_size.isEmpty() ? overlay.size() : output_size);
    // A rejected Present must not enqueue another full-screen draw on each retry.
    if (present && !p.frame_slot) {
        const auto ready = WaitForSingleObject(p.frame_ready, nonblocking ? 0 : 1000);
        if (ready == WAIT_TIMEOUT && nonblocking)
            return false;
        if (ready != WAIT_OBJECT_0)
            throw std::runtime_error("Timed out or failed waiting for the presentation queue");
        p.frame_slot = true;
    }
    // An integer pan of the same grade is an exact rectangular copy, including its guides.
    // Keep a small border around the displayed view to serve the next moves after idle.
    const bool cache = pan != PanReuse::Off && p.frame && p.frame->native && photo.isNull() && present;
    const auto guard = [cache](int extent) {
        return cache ? std::clamp((16384 - extent) / 2, 0, std::clamp(extent / 6, 96, 384)) : 0;
    };
    const QPoint margin(guard(p.size.width()), guard(p.size.height()));
    const Impl::PanStyle style{rect.size(), white_nits, ui_white_nits, mip_level, peak_ratio,
                               hdr, smooth, canvas_color, overlay.cacheKey()};
    const auto presentTarget = [&] {
        ComPtr<ID3D11Texture2D> back;
        check(p.swapchain->GetBuffer(0, IID_PPV_ARGS(&back)), "Get HDR presentation buffer");
        const auto at = p.read_origin;
        const D3D11_BOX area{UINT(at.x()), UINT(at.y()), 0, UINT(at.x() + p.size.width()),
                             UINT(at.y() + p.size.height()), 1};
        p.context->CopySubresourceRegion(back.Get(), 0, 0, 0, 0, p.target.Get(), 0, &area);
        const auto status = p.swapchain->Present(0, nonblocking ? DXGI_PRESENT_DO_NOT_WAIT : 0);
        if (nonblocking && status == DXGI_ERROR_WAS_STILL_DRAWING)
            return false;
        check(status, "Present HDR frame");
        p.frame_slot = false;
        ++p.frames;
        return true;
    };
    if (cache && p.pan_style && *p.pan_style == style) {
        const auto delta = p.pan_anchor - rect.topLeft();
        if (std::abs(delta.x()) <= margin.x() && std::abs(delta.y()) <= margin.y()) {
            const auto shift = delta.toPoint();
            const bool exact = std::abs(delta.x() - shift.x()) < 1e-5 && std::abs(delta.y() - shift.y()) < 1e-5;
            const auto offsetError = overlay_offset - p.pan_overlay_offset - shift;
            // On fractional desktop scales, keep the photo and guides together on the nearest
            // physical pixel during the drag. Release requests the exact final sampling phase.
            const bool moving = pan == PanReuse::Drag && !exact &&
                                std::abs(offsetError.x()) <= 1 && std::abs(offsetError.y()) <= 1;
            if ((exact && (overlay.isNull() || offsetError.isNull())) ||
                moving || (pan == PanReuse::Drag && overlay.isNull())) {
                p.read_origin = margin + shift;
                return presentTarget();
            }
        }
    }
    p.pan_style.reset();
    p.ensureTarget(p.size + QSize(2 * margin.x(), 2 * margin.y()));
    p.read_origin = margin;
    if (!photo.isNull() && p.photo_key != photo.cacheKey()) {
        p.frame.reset();
        p.texture(photo, DXGI_FORMAT_R32G32B32A32_FLOAT, p.photo, p.photo_view);
        p.photo_key = photo.cacheKey();
    }
    if (!overlay.isNull() && p.overlay_key != overlay.cacheKey()) {
        p.texture(overlay, DXGI_FORMAT_R8G8B8A8_UNORM, p.overlay, p.overlay_view);
        p.overlay_key = overlay.cacheKey();
    }
    float parameters[] = {
        float(rect.x()),
        float(rect.y()),
        float(rect.width()),
        float(rect.height()),
        white_nits / 80,
        (ui_white_nits > 0 ? ui_white_nits : white_nits) / 80,
        hdr ? 1.0f : 0.0f,
        mip_level,
        p.frame ? float(p.frame->orientation) : 0,
        smooth ? 1.f : 0.f,
        (hdr ? 203.f : (ui_white_nits > 0 ? ui_white_nits : white_nits)) / 80.f,
        0, peak_ratio, float(canvas_color.redF()), float(canvas_color.greenF()), float(canvas_color.blueF()),
        float(overlay_offset.x() - margin.x()), float(overlay_offset.y() - margin.y()), float(margin.x()), float(margin.y())};
    const D3D11_VIEWPORT viewport{0, 0, float(p.target_size.width()), float(p.target_size.height()), 0, 1};
    p.context->RSSetViewports(1, &viewport);
    p.context->OMSetRenderTargets(1, p.target_view.GetAddressOf(), nullptr);
    p.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    p.context->VSSetShader(p.vertex.Get(), nullptr, 0);
    p.context->PSSetShader(p.pixel.Get(), nullptr, 0);
    p.context->PSSetConstantBuffers(0, 1, p.parameters.GetAddressOf());
    auto *overlayView = overlay.isNull() ? nullptr : p.overlay_view.Get();
    p.context->PSSetShaderResources(1, 1, &overlayView);
    ID3D11SamplerState *sampler = smooth ? p.linear.Get() : p.point.Get();
    p.context->PSSetSamplers(0, 1, &sampler);
    const auto draw = [&](QRectF bounds, ID3D11ShaderResourceView *image) {
        parameters[0] = float(bounds.x());
        parameters[1] = float(bounds.y());
        parameters[2] = float(bounds.width());
        parameters[3] = float(bounds.height());
        p.context->UpdateSubresource(p.parameters.Get(), 0, nullptr, parameters, 0, 0);
        p.context->PSSetShaderResources(0, 1, &image);
        p.context->Draw(3, 0);
    };
    if (p.frame && !p.frame->levels.empty() && !rect.isEmpty()) {
        draw({}, nullptr);
        const auto &frame = *p.frame;
        const int level = std::clamp(int(std::lround(mip_level)), 0, int(frame.levels.size()) - 1);
        const auto &image = *frame.levels[level];
        parameters[7] = 0; // The uploaded tile already contains the chosen linear-light level.
        parameters[11] = 1;
        const int flip = frame.orientation;
        const auto size = oriented_size(image.width, image.height, flip);
        const auto screen = [&](int x, int y) {
            const auto q = sensor_to_display({double(x), double(y)}, image.width, image.height, flip);
            return QPointF(rect.x() + q.x * rect.width() / size.width,
                           rect.y() + q.y * rect.height() / size.height);
        };
        const auto sensor = [&](double x, double y) {
            return display_to_sensor(
                {(x - rect.x()) * size.width / rect.width(), (y - rect.y()) * size.height / rect.height()},
                image.width, image.height, flip);
        };
        const auto a = sensor(0, 0), b = sensor(p.size.width(), p.size.height());
        const auto boundary = [](double v, int limit) {
            return LONG(std::clamp(std::ceil(v - .5), 0., double(limit)));
        };
        constexpr int side = 512;
        const int x0 = std::clamp(int(std::floor(std::min(a.x, b.x))), 0, image.width) / side * side;
        const int y0 = std::clamp(int(std::floor(std::min(a.y, b.y))), 0, image.height) / side * side;
        p.context->RSSetState(p.scissor.Get());
        for (int y = y0; y < std::min<double>(image.height, std::max(a.y, b.y)); y += side)
            for (int x = x0; x < std::min<double>(image.width, std::max(a.x, b.x)); x += side) {
                const int endX = std::min(image.width, x + side), endY = std::min(image.height, y + side);
                const auto core = QRectF(screen(x, y), screen(endX, endY)).normalized();
                const D3D11_RECT clip{
                    boundary(core.left(), p.size.width()), boundary(core.top(), p.size.height()),
                    boundary(core.right(), p.size.width()), boundary(core.bottom(), p.size.height())};
                if (clip.left >= clip.right || clip.top >= clip.bottom)
                    continue;
                const auto area = QRect(x, y, endX - x, endY - y)
                                      .adjusted(-1, -1, 1, 1)
                                      .intersected(QRect(0, 0, image.width, image.height));
                const auto bounds =
                    QRectF(screen(area.x(), area.y()), screen(area.right() + 1, area.bottom() + 1))
                        .normalized();
                p.context->RSSetScissorRects(1, &clip);
                draw(bounds, p.visibleTile(level, x, y, area));
            }
        p.context->RSSetState(nullptr);
    } else {
        draw(rect, photo.isNull() && !p.frame ? nullptr : p.photo_view.Get());
    }
    ID3D11ShaderResourceView *empty[] = {nullptr, nullptr};
    p.context->PSSetShaderResources(0, 2, empty);
    p.context->OMSetRenderTargets(0, nullptr, nullptr);
    if (!present)
        return true;
    if (cache) {
        p.pan_style = style;
        p.pan_anchor = rect.topLeft();
        p.pan_overlay_offset = overlay_offset;
    }
    return presentTarget();
}
bool HdrRenderer::setGpuFrame(std::shared_ptr<const GpuFrame> frame, unsigned timeout_ms) {
    auto &p = *impl_;
    if (frame == p.frame)
        return true;
    p.pan_style.reset();
    p.tiles.clear();
    p.probe_at = {-1, -1};
    if (!frame || !frame->levels.empty()) {
        p.frame = std::move(frame);
        p.photo_view.Reset();
        p.photo.Reset();
        p.photo_key = 0;
        return true;
    }
    ComPtr<ID3D11Device1> device;
    check(p.device.As(&device), "Get shared texture device");
    ComPtr<ID3D11Texture2D> shared;
    if (!frame->native)
        throw std::runtime_error("Developed frame has no native image");
    check(device->OpenSharedResource1(frame->native->handle, IID_PPV_ARGS(&shared)),
          "Open developed GPU image");
    ComPtr<IDXGIKeyedMutex> mutex;
    check(shared.As(&mutex), "Get developed image mutex");
    const auto acquired = mutex->AcquireSync(1, timeout_ms);
    if (acquired == WAIT_TIMEOUT)
        return false;
    if (acquired != S_OK)
        throw std::runtime_error("Developed GPU image synchronization failed");
    try {
        D3D11_TEXTURE2D_DESC desc{}, old{};
        shared->GetDesc(&desc);
        if (p.photo)
            p.photo->GetDesc(&old);
        if (!p.photo || old.Width != desc.Width || old.Height != desc.Height ||
            !(old.MiscFlags & D3D11_RESOURCE_MISC_GENERATE_MIPS)) {
            p.photo_view.Reset();
            p.photo.Reset();
            desc.MipLevels = 0;
            desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            check(p.device->CreateTexture2D(&desc, nullptr, &p.photo), "Create presentation image pyramid");
            check(p.device->CreateShaderResourceView(p.photo.Get(), nullptr, &p.photo_view),
                  "Create presentation image view");
        }
        p.context->CopySubresourceRegion(p.photo.Get(), 0, 0, 0, 0, shared.Get(), 0, nullptr);
        check(mutex->ReleaseSync(1), "Release developed image");
    } catch (...) {
        mutex->ReleaseSync(1);
        throw;
    }
    p.context->GenerateMips(p.photo_view.Get());
    p.frame = std::move(frame);
    p.photo_key = 0;
    return true;
}
std::optional<std::array<float, 3>> HdrRenderer::trySamplePixel(const GpuFrame &frame, int x, int y) {
    auto &p = *impl_;
    if (p.frame.get() != &frame || x < 0 || y < 0 || x >= p.frame->width || y >= p.frame->height)
        return {};
    if (!p.frame->levels.empty())
        return p.frame->levels.front()->pixels[size_t(y) * p.frame->width + x];
    if (!p.probe) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = desc.Height = desc.MipLevels = desc.ArraySize = 1;
        desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        check(p.device->CreateTexture2D(&desc, nullptr, &p.probe), "Create pixel probe");
    }
    if (p.probe_at.x() >= 0) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const auto status = p.context->Map(p.probe.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
        if (status == DXGI_ERROR_WAS_STILL_DRAWING)
            return {};
        check(status, "Read pixel probe");
        const auto *pixel = static_cast<const float *>(mapped.pData);
        const std::array<float, 3> result{pixel[0], pixel[1], pixel[2]};
        p.context->Unmap(p.probe.Get(), 0);
        const bool current = p.probe_at == QPoint(x, y);
        p.probe_at = {-1, -1};
        if (current)
            return result;
    }
    const D3D11_BOX box{UINT(x), UINT(y), 0, UINT(x + 1), UINT(y + 1), 1};
    p.context->CopySubresourceRegion(p.probe.Get(), 0, 0, 0, 0, p.photo.Get(), 0, &box);
    // Submit even when the cursor stops and no more frames are presented.
    p.context->Flush();
    p.probe_at = {x, y};
    return {};
}
QImage HdrRenderer::readback() const {
    const auto &p = *impl_;
    if (!p.target)
        return {};
    D3D11_TEXTURE2D_DESC desc{};
    p.target->GetDesc(&desc);
    desc.Width = p.size.width();
    desc.Height = p.size.height();
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    check(p.device->CreateTexture2D(&desc, nullptr, &staging), "Create HDR readback");
    const auto at = p.read_origin;
    const D3D11_BOX box{UINT(at.x()), UINT(at.y()), 0, UINT(at.x()) + desc.Width, UINT(at.y()) + desc.Height, 1};
    p.context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, p.target.Get(), 0, &box);
    QImage result(p.size, QImage::Format_RGBA32FPx4);
    if (result.isNull())
        throw std::bad_alloc();
    D3D11_MAPPED_SUBRESOURCE mapped{};
    check(p.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Read HDR frame");
    for (int y = 0; y < result.height(); ++y) {
        const auto *row = static_cast<const unsigned char *>(mapped.pData) + y * mapped.RowPitch;
        auto *out = reinterpret_cast<float *>(result.scanLine(y));
        for (int x = 0; x < result.width() * 4; ++x) {
            qfloat16 value;
            std::memcpy(&value, row + x * sizeof(value), sizeof(value));
            out[x] = float(value);
        }
    }
    p.context->Unmap(staging.Get(), 0);
    return result;
}
std::optional<std::uint32_t> HdrRenderer::displayedRefresh() const {
    DXGI_FRAME_STATISTICS stats{};
    if (impl_->swapchain->GetFrameStatistics(&stats) != S_OK || !stats.PresentCount)
        return {};
    return stats.PresentRefreshCount;
}
std::uint64_t HdrRenderer::frames() const {
    return impl_->frames;
}
}
#else
namespace rawdev::gui {
DisplayInfo query_display(std::uintptr_t) {
    return {};
}
struct HdrRenderer::Impl {};
HdrRenderer::HdrRenderer(std::uintptr_t) {
    throw std::runtime_error("HDR presentation requires Windows");
}
HdrRenderer::~HdrRenderer() = default;
bool HdrRenderer::render(const QImage &, const QImage &, const QRectF &, float, bool, bool, float, float,
                         bool, QSize, QColor, bool, float, QPoint, PanReuse) {
    return false;
}
bool HdrRenderer::setGpuFrame(std::shared_ptr<const GpuFrame>, unsigned) {
    return false;
}
std::optional<std::array<float, 3>> HdrRenderer::trySamplePixel(const GpuFrame &, int, int) {
    return {};
}
QImage HdrRenderer::readback() const {
    return {};
}
std::optional<std::uint32_t> HdrRenderer::displayedRefresh() const { return {}; }
std::uint64_t HdrRenderer::frames() const {
    return 0;
}
}
#endif

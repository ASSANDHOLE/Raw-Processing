// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "gpu_processor.hpp"
#include "backend.hpp"
#include "gpu_masks.hpp"
#include "gpu_parameters.hpp"
#include "gpu_shaders.hpp"
#include "patch_denoise_shader.hpp"
#include "rawdev/patch_denoise.hpp"
#include <QColorSpace>
#include <QScopeGuard>
#include <algorithm>
#include <bit>
#include <climits>
#include <cmath>
#include <cstring>
#include <numbers>
#include <mutex>
#include <utility>
#ifdef Q_OS_WIN
#include "graphics_device.hpp"
#include "gpu_optics.hpp"
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

namespace rawdev::gui {
using Microsoft::WRL::ComPtr;
namespace {
void check(HRESULT status, const char *stage) {
    if (status == E_OUTOFMEMORY)
        throw GpuRequestError(std::string(stage) + ": GPU memory exhausted");
    if (FAILED(status))
        throw std::runtime_error(
            QString("%1 (0x%2)").arg(stage).arg(unsigned(status), 8, 16, QChar('0')).toStdString());
}
struct Surface {
    ComPtr<ID3D11Texture2D> texture, staging;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    int width{}, height{};
    void ensure(ID3D11Device *device, int w, int h, bool mips, bool readback,
                DXGI_FORMAT format = DXGI_FORMAT_R32G32B32A32_FLOAT) {
        if (texture && width == w && height == h)
            return;
        *this = {};
        if (w < 1 || h < 1 || w > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
            h > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)
            throw GpuRequestError("Image exceeds the GPU texture dimensions");
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = mips ? 0 : 1;
        desc.ArraySize = 1;
        desc.Format = format;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        if (mips) {
            desc.BindFlags |= D3D11_BIND_RENDER_TARGET;
            desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        }
        check(device->CreateTexture2D(&desc, nullptr, &texture), "Create GPU processing surface");
        check(device->CreateShaderResourceView(texture.Get(), nullptr, &srv), "Create processing SRV");
        D3D11_UNORDERED_ACCESS_VIEW_DESC access{};
        access.Format = desc.Format;
        access.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        check(device->CreateUnorderedAccessView(texture.Get(), &access, &uav), "Create processing UAV");
        if (readback) {
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            check(device->CreateTexture2D(&desc, nullptr, &staging), "Create preview readback");
        }
        width = w;
        height = h;
    }
};

}
struct GpuProcessor::Impl {
    struct MaskParameters {
        unsigned count[4]{};
        float group[4]{}, range[4]{}, extra[4]{};
        struct Shape {
            unsigned info[4]{};
            float options[4]{};
            unsigned reference[4]{};
            float feather[4]{};
        } shapes[64];
        float points[2048][4]{};
        float stops[64][16][4]{};
    } mask_params;
    struct MaskCache {
        Surface surface;
        ComPtr<ID3D11Texture2D> coordinates;
        ComPtr<ID3D11ShaderResourceView> coordinate_view;
        std::vector<const CoordinateField *> field_key;
        std::vector<RasterMask> raster_key;
        ComPtr<ID3D11Texture2D> rasters;
        ComPtr<ID3D11ShaderResourceView> raster_view;
        unsigned field_side{};
        std::optional<std::tuple<std::vector<MaskShape>, MaskRange, bool, float, bool, bool>> key;
        unsigned color_revision{};
    };
    std::map<int, MaskCache> mask_cache;
    std::unique_ptr<MaskGeometry> mask_geometry;
    MaskCache local_scope_mask;
    unsigned local_scope_revision{};
    bool scope_rolloff{}, local_scope_rolloff{};
    int local_scope_id{};
    std::shared_ptr<const Scopes> local_scopes;
    ComPtr<ID3D11ComputeShader> mask_shader_program, mask_blend_shader;
    ComPtr<ID3D11ComputeShader> exclude_shader, protect_shader;
    ComPtr<ID3D11Buffer> mask_constants;
    Surface local_adjusted, local_ping, local_pong;
    Surface clean_adjusted, clean_ping, clean_pong;
    int local_output{-1};
    std::optional<std::vector<MaskGroup>> masks_key;
    unsigned mask_color_revision{}, local_revision{};
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11ComputeShader> color_shader, geometry_shader, preview_shader, scopes_shader;
    ComPtr<ID3D11ComputeShader> opponent_shader, noise_shader, blotch_shader, blur_shader, sharp_shader;
    ComPtr<ID3D11Buffer> constants, input_buffer;
    ComPtr<ID3D11ShaderResourceView> input_view;
    ComPtr<ID3D11SamplerState> sampler;
    Surface color, geometry, preview, curve_probe;
    Surface *final_surface{};
    ComPtr<ID3D11ComputeShader> curve_samples_shader, curve_photo_shader;
    ComPtr<ID3D11ComputeShader> curve_probe_shader;
    Surface opponent, denoised, blur_scratch, fine_blur, broad_blur, sharpened;
    ComPtr<ID3D11ComputeShader> patch_guide_shader, patch_match_shader, patch_band_shader;
    std::weak_ptr<const Image> patch_noise_source;
    Rgb patch_sigma{};
    std::optional<NoiseReduction> noise_key;
    std::optional<Sharpening> sharp_key;
    std::optional<float> fine_radius;
    bool opponent_valid{}, broad_valid{};
    unsigned detail_revision{}, color_detail_revision{};
    ComPtr<ID3D11Buffer> scope_buffer, scope_readback;
    ComPtr<ID3D11UnorderedAccessView> scope_uav;
    std::shared_ptr<const Image> input;
    std::optional<std::tuple<Grade, WhiteBalance, Vignette, Defringe>> color_key;
    std::optional<Geometry> geometry_key;
    unsigned color_revision{}, geometry_color_revision{}, revision{}, scope_revision{};
    Surface pixel_output;
    unsigned pixel_revision{};
    std::vector<PixelEdit> pixel_key;
    MaskSpace pixel_space_key;
    int orientation{-1};
    std::shared_ptr<const Scopes> scopes;
    GpuCounters counters;
    std::shared_ptr<const GpuFrame> shared_frame;
    std::vector<std::shared_ptr<NativeGpuImage>> shared_pool;
    unsigned shared_revision{};
    std::unique_ptr<GpuOptics> optics;
    QString adapter;
    Parameters params;
    bool tiled{};
    std::optional<Edits> tiled_key;
    std::shared_ptr<const GpuFrame> tiled_frame;
    std::array<std::shared_ptr<const Scopes>,2> tiled_local_scopes;
    bool tiled_scope_rolloff{};
    int tiled_scope_id{};
    unsigned upload_capacity{};
    std::vector<Rgb> upload_pixels;
    ComPtr<ID3D11Texture2D> tile_readback, coverage_readback;
    Surface large_mask_tile;
    void releaseTileScratch() {
        color = {};
        opponent = {};
        denoised = {};
        sharpened = {};
        fine_blur = {};
        broad_blur = {};
        blur_scratch = {};
        local_adjusted = {};
        local_ping = {};
        local_pong = {};
        clean_adjusted = {};
        clean_ping = {};
        clean_pong = {};
        mask_cache.clear();
        local_scope_mask = {};
        tile_readback.Reset();
        coverage_readback.Reset();
        large_mask_tile = {};
        input_view.Reset();
        input_buffer.Reset();
        upload_capacity = 0;
        std::vector<Rgb>().swap(upload_pixels);
        context->Flush();
    }
    std::shared_ptr<const GpuFrame> publish(Surface &source, int image_orientation) {
        if (shared_frame && shared_revision == revision)
            return shared_frame;
        D3D11_TEXTURE2D_DESC desc{};
        source.texture->GetDesc(&desc);
        desc.MipLevels = 1;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        std::erase_if(shared_pool, [&](const auto &resource) {
            if (resource.use_count() != 1)
                return false;
            D3D11_TEXTURE2D_DESC old{};
            resource->texture->GetDesc(&old);
            return old.Width != desc.Width || old.Height != desc.Height;
        });
        std::shared_ptr<NativeGpuImage> resource;
        ComPtr<IDXGIKeyedMutex> mutex;
        for (const auto &candidate : shared_pool) {
            if (candidate.use_count() != 1)
                continue;
            D3D11_TEXTURE2D_DESC old{};
            candidate->texture->GetDesc(&old);
            if (old.Width != desc.Width || old.Height != desc.Height)
                continue;
            ComPtr<IDXGIKeyedMutex> lock;
            check(candidate->texture.As(&lock), "Get pooled image mutex");
            const auto acquired = lock->AcquireSync(candidate->key, 0);
            if (acquired == WAIT_TIMEOUT)
                continue;
            if (acquired != S_OK)
                throw std::runtime_error("Pooled GPU image synchronization failed");
            resource = candidate;
            mutex = lock;
            break;
        }
        if (!resource) {
            resource = std::make_shared<NativeGpuImage>();
            check(device->CreateTexture2D(&desc, nullptr, &resource->texture),
                  "Create shared developed image");
            ComPtr<IDXGIResource1> sharing;
            check(resource->texture.As(&sharing), "Get shared image resource");
            check(sharing->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                              nullptr, &resource->handle),
                  "Share developed image");
            check(resource->texture.As(&mutex), "Get shared image mutex");
            if (mutex->AcquireSync(0, 0) != S_OK)
                throw std::runtime_error("Cannot lock shared image for publication");
            shared_pool.push_back(resource);
        }
        context->CopySubresourceRegion(resource->texture.Get(), 0, 0, 0, 0, source.texture.Get(), 0, nullptr);
        check(mutex->ReleaseSync(1), "Publish developed image");
        resource->key = 1;
        context->Flush();
        auto frame = std::make_shared<GpuFrame>();
        frame->width = source.width;
        frame->height = source.height;
        frame->orientation = image_orientation;
        frame->native = resource;
        shared_frame = frame;
        shared_revision = revision;
        return frame;
    }
    ComPtr<ID3D11ComputeShader> compile(const char *entry) {
        // Shader bytecode belongs to this program, not to a particular photo or D3D device.
        // Cache successful compilations so changing source photos only recreates device objects.
        static std::mutex mutex;
        static std::map<std::string, ComPtr<ID3DBlob>> compiled;
        ComPtr<ID3DBlob> code;
        {
            std::lock_guard guard(mutex);
            if (auto it=compiled.find(entry); it!=compiled.end()) {
                code=it->second;
            } else {
                ComPtr<ID3DBlob> error;
                std::string shader_source = std::string("#define RAWDEV_D3D_PREVIEW 1\n") + processing_shader + mask_shader;
                if (std::string_view(entry).starts_with("patch_"))
                    shader_source += patch_shader;
                const auto status = D3DCompile(
                    shader_source.data(), shader_source.size(), "rawdev_processing", nullptr, nullptr, entry,
                    "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &error);
                if (FAILED(status) && error)
                    throw std::runtime_error(
                        std::string(static_cast<const char *>(error->GetBufferPointer()), error->GetBufferSize()));
                check(status, "Compile GPU processing shader");
                compiled.emplace(entry, code);
            }
        }
        ComPtr<ID3D11ComputeShader> shader;
        check(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader),
              "Create compute shader");
        return shader;
    }
    void dispatch(ID3D11ComputeShader *shader, Surface &output, ID3D11ShaderResourceView *image = nullptr,
                  ID3D11ShaderResourceView *fine = nullptr, ID3D11ShaderResourceView *broad = nullptr,
                  bool mask_output = false, ID3D11ShaderResourceView *coordinates = nullptr,
                  ID3D11ShaderResourceView *rasters = nullptr) {
        context->UpdateSubresource(constants.Get(), 0, nullptr, &params, 0, 0);
        context->CSSetShader(shader, nullptr, 0);
        auto *constant = constants.Get();
        context->CSSetConstantBuffers(0, 1, &constant);
        ID3D11ShaderResourceView *views[]{input_view.Get(), image, fine, broad, coordinates, rasters};
        context->CSSetShaderResources(0, 6, views);
        auto *target = output.uav.Get();
        context->CSSetUnorderedAccessViews(mask_output ? 2 : 0, 1, &target, nullptr);
        auto *sampling = sampler.Get();
        context->CSSetSamplers(0, 1, &sampling);
        context->Dispatch((output.width + 15) / 16, (output.height + 15) / 16, 1);
        ID3D11UnorderedAccessView *empty = nullptr;
        context->CSSetUnorderedAccessViews(mask_output ? 2 : 0, 1, &empty, nullptr);
        ID3D11ShaderResourceView *no_views[]{nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
        context->CSSetShaderResources(0, 6, no_views);
    }
    bool largeRasterGroup(const MaskGroup &g) const {
        size_t w = 0, h = 0, layers = 0;
        for (const auto &shape : g.shapes)
            if (shape.enabled && shape.kind == "raster") {
                w = std::max(w, size_t(shape.raster.width));
                h = std::max(h, size_t(shape.raster.height));
                ++layers;
            }
        return w * h * layers > 16u * 1024 * 1024;
    }
    void uploadMaskTile(MaskGroup g, const MaskFields &fields, const CancelCheck &cancel) {
        // A D3D texture array pads every raster to the largest width and height.
        // Sample large arrays from the original masks into a single coverage tile.
        g.range = {};
        g.opacity = 1;
        g.invert = false;
        const int w = int(params.source[0]), h = int(params.source[1]);
        std::vector<float> values(size_t(w) * h);
        const MaskLinks links(g);
        for (int y = 0; y < h; ++y) {
            check_cancelled(cancel);
            for (int x = 0; x < w; ++x)
                values[size_t(y) * w + x] = mask_group_weight(g, float(params.tile[0] + x) + .5f,
                                                              float(params.tile[1] + y) + .5f, {}, fields, &links);
        }
        large_mask_tile.ensure(device.Get(), w, h, false, false, DXGI_FORMAT_R32_FLOAT);
        context->UpdateSubresource(large_mask_tile.texture.Get(), 0, nullptr, values.data(),
                                   UINT(w * sizeof(float)), 0);
    }
    void prepareMaskShapes(const MaskGroup &g, MaskCache &cache, const MaskFields &fields) {
        auto &m = mask_params;
        std::vector<const CoordinateField *> unique;
        unsigned side = 0;
        for (const auto &field : fields)
            if (field && std::find(unique.begin(), unique.end(), field.get()) == unique.end()) {
                unique.push_back(field.get());
                side = std::max(side, unsigned(field->side));
            }
        if (unique != cache.field_key) {
            cache.field_key.clear();
            cache.field_side = 0;
            cache.coordinates.Reset();
            cache.coordinate_view.Reset();
            if (!unique.empty()) {
                std::vector<std::vector<std::array<float, 2>>> grids(unique.size());
                std::vector<D3D11_SUBRESOURCE_DATA> data(unique.size());
                for (size_t layer = 0; layer < unique.size(); ++layer) {
                    auto &grid = grids[layer];
                    grid.resize(size_t(side) * side);
                    for (unsigned y = 0; y < side; ++y)
                        for (unsigned x = 0; x < side; ++x)
                            grid[size_t(y) * side + x] = unique[layer]->at(
                                float(x) * input->width / (side - 1), float(y) * input->height / (side - 1));
                    data[layer].pSysMem = grid.data();
                    data[layer].SysMemPitch = side * sizeof(grid[0]);
                }
                D3D11_TEXTURE2D_DESC desc{};
                desc.Width = desc.Height = side;
                desc.MipLevels = 1;
                desc.ArraySize = UINT(unique.size());
                desc.Format = DXGI_FORMAT_R32G32_FLOAT;
                desc.SampleDesc.Count = 1;
                desc.Usage = D3D11_USAGE_IMMUTABLE;
                desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                check(device->CreateTexture2D(&desc, data.data(), &cache.coordinates),
                      "Upload mask geometry");
                D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
                srv.Format = desc.Format;
                srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
                srv.Texture2DArray.MipLevels = 1;
                srv.Texture2DArray.ArraySize = desc.ArraySize;
                check(device->CreateShaderResourceView(cache.coordinates.Get(), &srv, &cache.coordinate_view),
                      "Create mask geometry view");
            }
            cache.field_key = unique;
            cache.field_side = side;
        }
        m.count[1] = side;
        std::vector<RasterMask> rasters;
        unsigned rasterWidth = 0, rasterHeight = 0;
        for (const auto &s : g.shapes)
            if (s.kind == "raster" && s.enabled) {
                rasters.push_back(s.raster);
                rasterWidth = std::max(rasterWidth, unsigned(s.raster.width));
                rasterHeight = std::max(rasterHeight, unsigned(s.raster.height));
            }
        if (rasters != cache.raster_key) {
            cache.raster_key.clear();
            cache.rasters.Reset();
            cache.raster_view.Reset();
            if (!rasters.empty()) {
                std::vector<std::vector<unsigned char>> pixels(rasters.size());
                std::vector<D3D11_SUBRESOURCE_DATA> data(rasters.size());
                for (size_t layer = 0; layer < rasters.size(); ++layer) {
                    auto &p = pixels[layer];
                    p.resize(size_t(rasterWidth) * rasterHeight);
                    for (unsigned y = 0; y < rasterHeight; ++y)
                        for (unsigned x = 0; x < rasterWidth; ++x)
                            p[y * rasterWidth + x] =
                                (*rasters[layer].pixels)[std::min(y, unsigned(rasters[layer].height - 1)) *
                                                             rasters[layer].width +
                                                         std::min(x, unsigned(rasters[layer].width - 1))];
                    data[layer].pSysMem = p.data();
                    data[layer].SysMemPitch = rasterWidth;
                }
                D3D11_TEXTURE2D_DESC d{};
                d.Width = rasterWidth;
                d.Height = rasterHeight;
                d.MipLevels = 1;
                d.ArraySize = UINT(rasters.size());
                d.Format = DXGI_FORMAT_R8_UNORM;
                d.SampleDesc.Count = 1;
                d.Usage = D3D11_USAGE_IMMUTABLE;
                d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                check(device->CreateTexture2D(&d, data.data(), &cache.rasters),
                      "Upload saved segmentation masks");
                D3D11_SHADER_RESOURCE_VIEW_DESC v{};
                v.Format = d.Format;
                v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
                v.Texture2DArray.MipLevels = 1;
                v.Texture2DArray.ArraySize = d.ArraySize;
                check(device->CreateShaderResourceView(cache.rasters.Get(), &v, &cache.raster_view),
                      "Create segmentation mask view");
            }
            cache.raster_key = rasters;
        }
        const MaskLinks links(g);
        std::array<unsigned,64> gpuSlots{};
        unsigned slot = 0;
        for (size_t i = 0; i < g.shapes.size(); ++i)
            if (g.shapes[i].enabled)
                gpuSlots[i] = ++slot;
        unsigned rasterIndex = 0;
        unsigned point = 0;
        for (size_t shape_index = 0; shape_index < g.shapes.size(); ++shape_index) {
            const auto &shape = g.shapes[shape_index];
            if (!shape.enabled)
                continue;
            auto &s = m.shapes[m.count[0]++];
            s.reference[1] = shape.kind == "raster" ? ++rasterIndex : 0;
            s.reference[2] = shape.raster.width;
            s.reference[3] = shape.raster.height;
            s.reference[0] =
                fields[shape_index]
                    ? unsigned(std::find(unique.begin(), unique.end(), fields[shape_index].get()) -
                               unique.begin()) +
                          1
                    : 0;
            s.info[0] = point;
            s.info[1] = unsigned(shape.points.size());
            s.info[2] = shape.kind == "rectangle" ? 0
                        : shape.kind == "ellipse" ? 1
                        : shape.kind == "polygon" ? 2
                        : shape.kind == "brush"   ? 3
                        : shape.kind == "raster"  ? 5
                                                  : 4;
            s.info[3] = shape.operation == "add" ? 0 : shape.operation == "subtract" ? 1 : 2;
            const int clip = links.parent[shape_index];
            if (links.stencil[shape_index] || (clip >= 0 && !gpuSlots[clip]))
                s.info[3] |= 512u;
            else if (clip >= 0)
                s.info[3] |= gpuSlots[clip] << 2;
            s.options[0] = shape.feather;
            s.options[1] = shape.radius;
            s.options[2] = shape.opacity;
            s.options[3] = float(shape.invert);
            s.feather[0] = float(shape.feathering.enabled);
            s.feather[1] = shape.feathering.start;
            s.feather[2] = shape.feathering.end;
            s.feather[3] = shape.feathering.curve == "linear"  ? 1.f
                           : shape.feathering.curve == "hold"  ? 2.f
                           : shape.feathering.curve == "taper" ? 3.f
                                                               : 0.f;
            if (shape.kind == "linear") {
                s.reference[2] = unsigned(shape.gradient_stops.size());
                for (size_t k = 0; k < shape.gradient_stops.size(); ++k) {
                    auto &v = m.stops[m.count[0]-1][k];
                    v[0] = shape.gradient_stops[k].x;
                    v[1] = shape.gradient_stops[k].y;
                }
                m.points[point][2] = shape.gradient_midpoint;
                m.points[point][3] = float(shape.gradient_linear);
            }
            if (shape.kind == "ellipse") {
                const auto axis = ellipse_axis(shape.rotation);
                m.points[point][2] = axis.x;
                m.points[point][3] = axis.y;
            }
            for (const auto &p : shape.points) {
                m.points[point][0] = p.x;
                m.points[point++][1] = p.y;
            }
        }
    }
    void mask_coverage(const MaskGroup &g, MaskCache &cache, const CancelCheck &cancel = {}) {
        if (!mask_shader_program) {
            mask_shader_program = compile("mask_main");
            mask_blend_shader = compile("mask_blend_main");
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = sizeof(MaskParameters);
            desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            check(device->CreateBuffer(&desc, nullptr, &mask_constants), "Create mask parameters");
        }
        const auto key = std::make_tuple(g.shapes, g.range, g.invert, g.opacity, g.ignore_global, g.whole_image);
        if (!cache.key || *cache.key != key ||
            (!g.ignore_global && (g.range.luminance || g.range.color) &&
             cache.color_revision != color_revision)) {
            cache.key.reset();
            mask_params = {};
            auto &m = mask_params;
            m.count[3] = g.whole_image;
            m.group[0] = g.opacity;
            m.group[1] = float(g.invert);
            m.group[2] = float(g.range.luminance);
            m.group[3] = float(g.range.color);
            m.range[0] = g.range.low;
            m.range[1] = g.range.high;
            m.range[2] = g.range.softness;
            m.range[3] = g.range.hue;
            m.extra[0] = g.range.width;
            const auto fields = mask_fields(g, *mask_geometry, cancel);
            const bool fromTile = tiled && largeRasterGroup(g);
            if (fromTile) {
                uploadMaskTile(g, fields, cancel);
                m.count[0] = 1;
                m.count[2] = 1;
            } else if (!g.whole_image) {
                prepareMaskShapes(g, cache, fields);
            }
            cache.surface.ensure(device.Get(), params.source[0], params.source[1], false, false,
                                 DXGI_FORMAT_R32_FLOAT);
            context->UpdateSubresource(mask_constants.Get(), 0, nullptr, &m, 0, 0);
            auto *constant = mask_constants.Get();
            context->CSSetConstantBuffers(1, 1, &constant);
            params.source[3] = g.ignore_global ? 0 : 1;
            dispatch(mask_shader_program.Get(), cache.surface, g.ignore_global ? nullptr : color.srv.Get(),
                     fromTile ? large_mask_tile.srv.Get() : nullptr, nullptr, true,
                     cache.coordinate_view.Get(), cache.raster_view.Get());
            cache.key = key;
            cache.color_revision = color_revision;
            ++counters.mask_passes;
        }
    }
    void trim_mask_cache() {
        size_t retained = 0;
        const auto cost = [](const MaskCache &cache) {
            size_t n = size_t(cache.surface.width) * cache.surface.height * sizeof(float);
            if (cache.rasters) {
                D3D11_TEXTURE2D_DESC d{};
                cache.rasters->GetDesc(&d);
                n += size_t(d.Width) * d.Height * d.ArraySize;
            }
            n += size_t(cache.field_side) * cache.field_side * 2 * sizeof(float) * cache.field_key.size();
            return n;
        };
        for (const auto &[id, cache] : mask_cache)
            retained += cost(cache);
        while (retained > 256u * 1024 * 1024 && !mask_cache.empty()) {
            auto it = mask_cache.begin();
            retained -= cost(it->second);
            mask_cache.erase(it);
        }
    }
    Surface *process_masks(const Edits &edits, const RawFrame &frame, const CancelCheck &cancel,
                           int stop_group = 0, ComPtr<ID3D11ShaderResourceView> *stop_field = nullptr) {
        if (!stop_group && masks_key && *masks_key == edits.masks && mask_color_revision == color_revision)
            return local_output < 0 ? &color : local_output == 0 ? &local_ping : &local_pong;
        // This pass reuses the published ping/pong textures. Only a completed stack
        // may advertise its key; a retry will then advance all downstream revisions.
        masks_key.reset();
        Surface protectedWeight, remaining, combined;
        Surface *current = &color;
        Surface *clean = nullptr;
        const bool clean_stack =
            std::any_of(edits.masks.begin(), edits.masks.end(), [stop_group](const auto &g) {
                return g.ignore_global && !g.exclusive &&
                       (g.id == stop_group || (g.enabled && g.opacity > 0 && g.hasCoverage()));
            });
        if (!clean_stack) {
            clean_adjusted = {};
            clean_ping = {};
            clean_pong = {};
        }
        if (std::none_of(edits.masks.begin(), edits.masks.end(),
                         [](const auto &g) { return g.enabled && g.opacity > 0 && g.hasCoverage(); })) {
            local_adjusted = {};
            local_ping = {};
            local_pong = {};
        }
        local_output = -1;
        std::erase_if(mask_cache, [&](const auto &pair) {
            return std::none_of(edits.masks.begin(), edits.masks.end(), [&](const auto &g) {
                return g.id == pair.first && g.enabled && g.opacity > 0;
            });
        });
        for (bool exclusive : {false, true})
            for (const auto &g : edits.masks) {
                check_cancelled(cancel);
                if (g.exclusive != exclusive)
                    continue;
                const auto stopInput = exclusive ? (g.ignore_global ? nullptr : &color)
                                                 : g.ignore_global ? clean : current;
                if (g.id == stop_group && (!stop_field || !g.enabled || g.opacity == 0 || !g.hasCoverage()))
                    return stopInput;
                if (!g.enabled || g.opacity == 0 || !g.hasCoverage())
                    continue;
                auto &cache = mask_cache[g.id];
                mask_coverage(g, cache, cancel);
                auto *field = cache.surface.srv.Get();
                if (protectedWeight.texture) {
                    if (!exclude_shader)
                        exclude_shader = compile("mask_exclude_main");
                    remaining.ensure(device.Get(), params.source[0], params.source[1], false, false, DXGI_FORMAT_R32_FLOAT);
                    dispatch(exclude_shader.Get(), remaining, nullptr, field, protectedWeight.srv.Get(), true);
                    field = remaining.srv.Get();
                }
                if (g.id == stop_group) {
                    *stop_field = field;
                    return stopInput;
                }
                if (g.protect) {
                    if (!protectedWeight.texture) {
                        protectedWeight = cache.surface;
                    } else {
                        if (!protect_shader)
                            protect_shader = compile("mask_protect_main");
                        combined.ensure(device.Get(), params.source[0], params.source[1], false, false, DXGI_FORMAT_R32_FLOAT);
                        dispatch(protect_shader.Get(), combined, nullptr, field, protectedWeight.srv.Get(), true);
                        protectedWeight = std::exchange(combined, Surface{});
                    }
                }
                Edits local;
                local.grade = g.grade;
                local.white_balance = g.white_balance;
                local.defringe = g.defringe;
                fill_color_parameters(params, local, frame);
                if (clean_stack && !exclusive) {
                    params.source[3] = clean ? 1 : 0;
                    clean_adjusted.ensure(device.Get(), params.source[0], params.source[1], false, false);
                    dispatch(color_shader.Get(), clean_adjusted, clean ? clean->srv.Get() : nullptr);
                }
                ID3D11ShaderResourceView *target = clean_adjusted.srv.Get();
                if (exclusive || !g.ignore_global) {
                    params.source[3] = exclusive && g.ignore_global ? 0 : 1;
                    local_adjusted.ensure(device.Get(), params.source[0], params.source[1], false, false);
                    dispatch(color_shader.Get(), local_adjusted,
                             exclusive ? (g.ignore_global ? nullptr : color.srv.Get()) : current->srv.Get());
                    target = local_adjusted.srv.Get();
                }
                params.source[3] = 1;
                auto &next = current == &local_ping ? local_pong : local_ping;
                next.ensure(device.Get(), params.source[0], params.source[1], !tiled, false);
                dispatch(mask_blend_shader.Get(), next, current->srv.Get(), target, field);
                current = &next;
                local_output = current == &local_ping ? 0 : 1;
                if (clean_stack && !exclusive) {
                    params.source[3] = clean ? 1 : 0;
                    auto &clean_next = clean == &clean_ping ? clean_pong : clean_ping;
                    clean_next.ensure(device.Get(), params.source[0], params.source[1], false, false);
                    dispatch(mask_blend_shader.Get(), clean_next, clean ? clean->srv.Get() : nullptr,
                             clean_adjusted.srv.Get(), field);
                    clean = &clean_next;
                }
                ++counters.local_passes;
                trim_mask_cache();
            }
        if (current != &color && !tiled)
            context->GenerateMips(current->srv.Get());
        masks_key = edits.masks;
        mask_color_revision = color_revision;
        ++local_revision;
        ++revision;
        return current;
    }
    void prepare_patch_noise(const NoiseReduction &n, const CancelCheck &cancel) {
        if (patch_noise_source.lock() != input) {
            patch_sigma = estimate_patch_noise(*input, cancel);
            patch_noise_source = input;
        }
        if (!patch_guide_shader)
            patch_guide_shader = compile("patch_guide_main");
        if (!patch_match_shader)
            patch_match_shader = compile("patch_match_main");
        if (n.coarse > 0 && !patch_band_shader)
            patch_band_shader = compile("patch_band_main");
        const auto inv = patch_inverse_variances(patch_sigma, n);
        std::copy(inv.begin(), inv.end(), params.detail_options);
        params.detail_options[3] = n.detail;
        params.noise[0] = n.luminance;
        params.noise[1] = n.chroma;
        params.noise[2] = n.coarse;
        // These surfaces can hold either legacy opponent data or the patch pyramid, never both.
        opponent_valid = false;
        dispatch(patch_guide_shader.Get(), opponent);
        check_cancelled(cancel);
        dispatch(patch_match_shader.Get(), denoised, opponent.srv.Get());
        if (n.coarse > 0) {
            check_cancelled(cancel);
            params.noise[3] = 2;
            dispatch(patch_band_shader.Get(), opponent, denoised.srv.Get());
            check_cancelled(cancel);
            params.noise[3] = 4;
            dispatch(patch_band_shader.Get(), denoised, opponent.srv.Get());
        }
    }
    ID3D11ShaderResourceView *prepare_details(const Edits &edits, const CancelCheck &cancel) {
        const int w = int(params.source[0]), h = int(params.source[1]);
        const bool noise_on = edits.noise.active();
        const auto n = noise_on ? edits.noise : NoiseReduction{};
        params.source[3] = 0;
        if (!noise_key || *noise_key != n) {
            noise_key.reset(); // An interrupted pass may already have overwritten its output.
            if (noise_on) {
                opponent.ensure(device.Get(), w, h, false, false);
                denoised.ensure(device.Get(), w, h, false, false);
                if (n.method == NoiseMethod::Patch && (n.luminance > 0 || n.chroma > 0 || n.coarse > 0)) {
                    prepare_patch_noise(n,cancel);
                } else {
                    if (!opponent_shader)
                        opponent_shader = compile("opponent_main");
                    if (!noise_shader)
                        noise_shader = compile("noise_main");
                    if (!opponent_valid && (n.luminance > 0 || n.chroma > 0)) {
                        dispatch(opponent_shader.Get(), opponent);
                        opponent_valid = true;
                    }
                    check_cancelled(cancel);
                    const float sigma =
                        (.02f + .4f * std::max(n.luminance, n.chroma)) * std::exp2(3 * (.5f - n.detail));
                    params.noise[0] = n.luminance;
                    params.noise[1] = n.chroma;
                    params.noise[2] = float((n.method == NoiseMethod::Wavelet) ? 3 : n.radius);
                    params.detail_options[0] = (n.method == NoiseMethod::Wavelet) ? .10f * std::exp2(4.f*(.5f-n.detail)) : 0.f;
                    params.detail_options[1] = n.coarse;
                    params.detail_options[3] = .10f * std::exp2(4.f*(.5f-n.chroma_detail));
                    params.noise[3] = -.5f / (sigma * sigma);
                    dispatch(noise_shader.Get(), denoised, opponent.srv.Get());
                }
                if (n.blotches > 0) {
                    if (!blotch_shader)
                        blotch_shader = compile("blotch_main");
                    const float tolerance = .14f * std::exp2(3.f * (.5f - n.chroma_detail));
                    params.blotch[0] = n.blotches;
                    params.blotch[1] = 1.f / (tolerance * tolerance);
                    // Reuse the opponent texture for horizontal results. No extra full-frame surface.
                    opponent_valid = false;
                    for (int spacing : {1, 3, 7}) {
                        check_cancelled(cancel);
                        params.blotch[2] = float(spacing);
                        params.blotch[3] = 0;
                        dispatch(blotch_shader.Get(), opponent, denoised.srv.Get());
                        params.blotch[2] = 0;
                        params.blotch[3] = float(spacing);
                        dispatch(blotch_shader.Get(), denoised, opponent.srv.Get());
                    }
                }
                ++counters.noise_passes;
            }
            if (!noise_on) {
                opponent = {};
                denoised = {};
                opponent_valid = false;
            }
            noise_key = n;
            sharp_key.reset();
            fine_radius.reset();
            broad_valid = false;
            ++detail_revision;
        }
        auto *base = noise_on ? denoised.srv.Get() : nullptr;
        params.source[3] = base ? 1 : 0;
        const bool sharp_on =
            edits.sharpening.enabled && (edits.sharpening.amount != 0 || edits.sharpening.clarity != 0);
        const auto s = sharp_on ? edits.sharpening : Sharpening{};
        if (!sharp_key || *sharp_key != s) {
            if (sharp_on) {
                if (!blur_shader)
                    blur_shader = compile("detail_blur_main");
                if (!sharp_shader)
                    sharp_shader = compile("detail_combine_main");
                const auto blur = [&](Surface &target, float sigma) {
                    check_cancelled(cancel);
                    const auto weights = detail_gaussian_kernel(sigma);
                    for (std::size_t i = 0; i < weights.size(); ++i)
                        params.blur_weights[i][0] = weights[i];
                    params.blur[0] = unsigned(weights.size() / 2);
                    params.blur[1] = 0;
                    blur_scratch.ensure(device.Get(), w, h, false, false);
                    target.ensure(device.Get(), w, h, false, false);
                    dispatch(blur_shader.Get(), blur_scratch, base);
                    params.blur[1] = 1;
                    dispatch(blur_shader.Get(), target, blur_scratch.srv.Get());
                };
                if (s.amount != 0 && (!fine_radius || *fine_radius != s.radius)) {
                    blur(fine_blur, s.radius);
                    fine_radius = s.radius;
                }
                if (s.clarity != 0 && !broad_valid) {
                    blur(broad_blur, 16);
                    broad_valid = true;
                }
                check_cancelled(cancel);
                params.detail_options[2] = s.halo_limit;
                params.sharpening[0] = s.amount;
                params.sharpening[1] = s.radius;
                params.sharpening[2] = s.threshold;
                params.sharpening[3] = s.clarity;
                sharpened.ensure(device.Get(), w, h, false, false);
                dispatch(sharp_shader.Get(), sharpened, base, fine_blur.srv.Get(), broad_blur.srv.Get());
                ++counters.sharp_passes;
            }
            if (!sharp_on || s.amount == 0) {
                fine_blur = {};
                fine_radius.reset();
            }
            if (!sharp_on || s.clarity == 0) {
                broad_blur = {};
                broad_valid = false;
            }
            if (!sharp_on) {
                sharpened = {};
                blur_scratch = {};
            }
            sharp_key = s;
            ++detail_revision;
        }
        if (sharp_on)
            base = sharpened.srv.Get();
        params.source[3] = base ? 1 : 0;
        return base;
    }
    int tileHalo(const Edits &e, int probeGroup = 0) const {
        int radius = e.noise.enabled ? ((e.noise.method == NoiseMethod::Wavelet) ? 3 : e.noise.radius) : 0;
        if (e.noise.enabled && e.noise.method == NoiseMethod::Patch)
            radius = patch_search_halo + (e.noise.coarse > 0 ? patch_scale_halo : 0);
        if (e.noise.enabled && e.noise.blotches > 0)
            radius += 2 * (1+3+7);
        if (e.sharpening.enabled) {
            const auto sigma = e.sharpening.clarity != 0 ? 16.f : e.sharpening.radius;
            radius += int(detail_gaussian_kernel(sigma).size() / 2);
        }
        if (e.defringe.enabled)
            radius += e.defringe.radius;
        // A later defringe reads the preceding local result, so filter radii add.
        for (const auto &g : e.masks)
            if ((g.enabled || g.id == probeGroup) && g.defringe.enabled)
                radius += g.defringe.radius;
        return radius;
    }
    QRect paddedTile(int x, int y, int side, int halo) const {
        const int w = std::min(input->width, side + 2 * halo);
        const int h = std::min(input->height, side + 2 * halo);
        return {std::clamp(x - halo, 0, input->width - w), std::clamp(y - halo, 0, input->height - h), w, h};
    }
    void prepareTile(QRect area, const Edits &e, const RawFrame &frame, const CancelCheck &cancel) {
        const int w = area.width(), h = area.height();
        upload_pixels.resize(size_t(w) * h);
        for (int y = 0; y < h; ++y)
            std::copy_n(input->pixels.data() + size_t(area.y() + y) * input->width + area.x(), w,
                        upload_pixels.data() + size_t(y) * w);
        const auto count = unsigned(upload_pixels.size());
        if (upload_capacity != count) {
            input_view.Reset();
            input_buffer.Reset();
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = count * sizeof(Rgb);
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            desc.StructureByteStride = sizeof(Rgb);
            check(device->CreateBuffer(&desc, nullptr, &input_buffer), "Create tile upload buffer");
            check(device->CreateShaderResourceView(input_buffer.Get(), nullptr, &input_view),
                  "View tile input");
            upload_capacity = count;
        }
        context->UpdateSubresource(input_buffer.Get(), 0, nullptr, upload_pixels.data(), 0, 0);
        ++counters.uploads;
        params.source[0] = w;
        params.source[1] = h;
        params.source[2] = frame.metadata.value("orientation_libraw", 0);
        params.tile[0] = area.x();
        params.tile[1] = area.y();
        params.tile[2] = input->width;
        params.tile[3] = input->height;
        noise_key.reset();
        sharp_key.reset();
        opponent_valid = false;
        masks_key.reset();
        local_scope_mask.key.reset();
        for (auto &[id, cache] : mask_cache)
            cache.key.reset();
        color.ensure(device.Get(), w, h, false, false);
        auto *base = prepare_details(e, cancel);
        fill_color_parameters(params, e, frame);
        dispatch(color_shader.Get(), color, base);
        ++counters.color_passes;
        ++color_revision;
    }
    template <class Consumer>
    void readTile(Surface &surface, QRect core, ComPtr<ID3D11Texture2D> &staging, Consumer consume) {
        D3D11_TEXTURE2D_DESC desc{}, old{};
        surface.texture->GetDesc(&desc);
        if (staging)
            staging->GetDesc(&old);
        if (!staging || old.Width < UINT(core.width()) || old.Height < UINT(core.height())) {
            staging.Reset();
            desc.Width = core.width();
            desc.Height = core.height();
            desc.MipLevels = 1;
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = desc.MiscFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            check(device->CreateTexture2D(&desc, nullptr, &staging), "Create tile readback");
        }
        const D3D11_BOX box{UINT(core.x()),         UINT(core.y()),          0,
                            UINT(core.right() + 1), UINT(core.bottom() + 1), 1};
        context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, surface.texture.Get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Read developed tile");
        const auto unmap = qScopeGuard([&] { context->Unmap(staging.Get(), 0); });
        consume(mapped);
    }
    void developTiled(const Edits &e, const RawFrame &frame, int scopeId, const CancelCheck &cancel) {
        const auto cleanup = qScopeGuard([&] { releaseTileScratch(); });
        const int w = input->width, h = input->height;
        const int flip = frame.metadata.value("orientation_libraw", 0);
        MaskSpace space{e.lens, e.ca, {}, 0};
        space.sampling_scale = sampling_scale(frame);
        mask_geometry = std::make_unique<MaskGeometry>(frame, space);
        auto group =
            std::find_if(e.masks.begin(), e.masks.end(), [=](const auto &g) { return g.id == scopeId; });
        std::optional<MaskGroup> coverage;
        const int dx = (w + 511) / 512, dy = (h + 511) / 512, columns = (w + dx - 1) / dx;
        std::vector<unsigned char> sampled;
        if (group != e.masks.end()) {
            coverage = *group;
            coverage->enabled = true;
            coverage->opacity = 1;
            sampled.resize(size_t(columns) * ((h + dy - 1) / dy));
        }
        std::shared_ptr<const Image> developed = input;
        if (coverage || !grade_identity(e.grade) || e.white_balance != WhiteBalance{} || e.noise.enabled ||
            e.sharpening.enabled || e.vignette.enabled || e.defringe.enabled ||
            std::any_of(e.masks.begin(), e.masks.end(),
                        [](const auto &g) { return g.enabled && g.opacity > 0 && g.hasCoverage(); })) {
            auto image = std::make_shared<Image>(w, h);
            constexpr int side = 768;
            const int halo = tileHalo(e);
            for (int y = 0; y < h; y += side)
                for (int x = 0; x < w; x += side) {
                    check_cancelled(cancel);
                    const auto area = paddedTile(x, y, side, halo);
                    const QRect core(x - area.x(), y - area.y(), std::min(side, w - x),
                                     std::min(side, h - y));
                    prepareTile(area, e, frame, cancel);
                    auto *output = process_masks(e, frame, cancel);
                    readTile(*output, core, tile_readback, [&](const D3D11_MAPPED_SUBRESOURCE &m) {
                        for (int row = 0; row < core.height(); ++row) {
                            const auto *src = reinterpret_cast<const float *>(
                                static_cast<const char *>(m.pData) + size_t(row) * m.RowPitch);
                            auto *dest = image->pixels.data() + size_t(y + row) * w + x;
                            for (int col = 0; col < core.width(); ++col)
                                std::memcpy(dest[col].data(), src + col * 4, sizeof(Rgb));
                        }
                    });
                    if (coverage) {
                        mask_coverage(*coverage, local_scope_mask, cancel);
                        // Match the oriented sampling grid used by calculate_scopes, including mirrored axes.
                        const int ox = flip & 1 ? (w - 1) % dx : 0, oy = flip & 2 ? (h - 1) % dy : 0;
                        readTile(
                            local_scope_mask.surface, core, coverage_readback,
                            [&](const D3D11_MAPPED_SUBRESOURCE &m) {
                                for (int py = y + (oy - y % dy + dy) % dy; py < y + core.height(); py += dy) {
                                    const auto *row = reinterpret_cast<const float *>(
                                        static_cast<const char *>(m.pData) + size_t(py - y) * m.RowPitch);
                                    for (int px = x + (ox - x % dx + dx) % dx; px < x + core.width();
                                         px += dx)
                                        sampled[size_t(py / dy) * columns + px / dx] = row[px - x] > 0;
                                }
                            });
                    }
                }
            developed = std::move(image);
        }
        // Local scopes use the pre-geometry, pre-pixel-edit image. Keep its two sampled
        // scope variants so a shoulder toggle never needs another tile or full-size image.
        std::array<std::shared_ptr<const Scopes>, 2> local;
        if (coverage) {
            const auto include = [&](int x, int y) {
                return sampled[size_t(y / dy) * columns + x / dx] != 0;
            };
            for (bool rolloff : {false, true})
                local[rolloff] = calculate_scopes(*developed, flip, cancel, include, rolloff);
        }
        auto frameResult = std::make_shared<GpuFrame>();
        frameResult->orientation = flip;
        if (geometry_active(e.geometry)) {
            developed = std::make_shared<Image>(apply_geometry(*developed, e.geometry, flip, cancel));
            frameResult->orientation = 0;
            ++counters.geometry_passes;
        }
        developed = apply_pixel_edits(std::move(developed), e, frame, frameResult->orientation);
        auto global = calculate_scopes(*developed, frameResult->orientation, cancel, {}, e.output_rolloff);
        frameResult->buildLevels(std::move(developed), cancel);
        check_cancelled(cancel);
        tiled_key = e;
        tiled_scope_id = scopeId;
        tiled_frame = std::move(frameResult);
        tiled_local_scopes = std::move(local);
        tiled_scope_rolloff = e.output_rolloff;
        scopes = std::move(global);
    }
    QImage read(Surface &surface) {
        QImage result(surface.width, surface.height, QImage::Format_RGBA32FPx4);
        if (result.isNull())
            throw std::bad_alloc();
        context->CopyResource(surface.staging.Get(), surface.texture.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        check(context->Map(surface.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Read GPU preview");
        for (int y = 0; y < surface.height; ++y)
            std::memcpy(result.scanLine(y),
                        static_cast<const char *>(mapped.pData) + std::size_t(y) * mapped.RowPitch,
                        std::size_t(surface.width) * 16);
        context->Unmap(surface.staging.Get(), 0);
        result.setColorSpace(
            QColorSpace(QColorSpace::Primaries::Bt2020, QColorSpace::TransferFunction::Linear));
        return result;
    }
    std::shared_ptr<Scopes> read_scopes(ID3D11ShaderResourceView *image,
                                        ID3D11ShaderResourceView *coverage = nullptr) {
        constexpr unsigned plane_words = 263168, stats = plane_words * 2, words = stats + 4;
        if (!scope_buffer) {
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = words * sizeof(unsigned);
            desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
            desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            desc.StructureByteStride = sizeof(unsigned);
            check(device->CreateBuffer(&desc, nullptr, &scope_buffer), "Create GPU scope buffer");
            D3D11_UNORDERED_ACCESS_VIEW_DESC uav{};
            uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            uav.Buffer.NumElements = words;
            check(device->CreateUnorderedAccessView(scope_buffer.Get(), &uav, &scope_uav),
                  "Create GPU scope view");
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = 0;
            desc.MiscFlags = 0;
            desc.StructureByteStride = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            check(device->CreateBuffer(&desc, nullptr, &scope_readback), "Create scope readback");
        }
        const UINT zeros[4]{};
        context->ClearUnorderedAccessViewUint(scope_uav.Get(), zeros);
        context->UpdateSubresource(constants.Get(), 0, nullptr, &params, 0, 0);
        context->CSSetShader(scopes_shader.Get(), nullptr, 0);
        auto *constant = constants.Get();
        context->CSSetConstantBuffers(0, 1, &constant);
        ID3D11ShaderResourceView *views[]{image, coverage};
        context->CSSetShaderResources(1, 2, views);
        auto *uav = scope_uav.Get();
        context->CSSetUnorderedAccessViews(1, 1, &uav, nullptr);
        context->Dispatch((params.output_size[0] + 15) / 16, (params.output_size[1] + 15) / 16, 1);
        ID3D11UnorderedAccessView *empty = nullptr;
        context->CSSetUnorderedAccessViews(1, 1, &empty, nullptr);
        ID3D11ShaderResourceView *no_views[2]{};
        context->CSSetShaderResources(1, 2, no_views);
        context->CopyResource(scope_readback.Get(), scope_buffer.Get());
        auto result = std::make_shared<Scopes>();
        D3D11_MAPPED_SUBRESOURCE mapped{};
        check(context->Map(scope_readback.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Read GPU scopes");
        const auto *data = static_cast<const unsigned *>(mapped.pData);
        for (int domain = 0; domain < 2; ++domain) {
            auto &plane = domain ? result->hdr : result->sdr;
            std::memcpy(plane.histogram.data(), data + domain * plane_words, 1024 * sizeof(unsigned));
            for (int c = 0; c < 4; ++c)
                std::memcpy(plane.waveform[c].data(), data + domain * plane_words + 1024 + c * 65536,
                            65536 * sizeof(unsigned));
        }
        const auto decode = [](unsigned ordered) {
            return std::bit_cast<float>((ordered & 0x80000000u) ? ordered ^ 0x80000000u : ~ordered);
        };
        result->minimum = decode(~data[stats]);
        result->maximum = decode(data[stats + 1]);
        result->negative_samples = data[stats + 2];
        result->above_white_samples = data[stats + 3];
        for (auto count : result->hdr.histogram[0])
            result->samples += count;
        if (!result->samples)
            result->minimum = result->maximum = 0;
        context->Unmap(scope_readback.Get(), 0);
        return result;
    }
};
GpuProcessor::GpuProcessor() : impl_(std::make_unique<Impl>()) {
    auto &p = *impl_;
    auto preferred = hardware_adapter();
    const D3D_FEATURE_LEVEL levels[]{D3D_FEATURE_LEVEL_11_0};
    check(D3D11CreateDevice(preferred.Get(), D3D_DRIVER_TYPE_UNKNOWN,
                            nullptr, 0, levels, 1, D3D11_SDK_VERSION, &p.device, nullptr, &p.context),
          "Create GPU processing device");
    ComPtr<IDXGIDevice> dxgi;
    check(p.device.As(&dxgi), "Query processing adapter");
    ComPtr<IDXGIAdapter> adapter;
    check(dxgi->GetAdapter(&adapter), "Get processing adapter");
    DXGI_ADAPTER_DESC desc{};
    check(adapter->GetDesc(&desc), "Describe processing adapter");
    p.adapter = QString::fromWCharArray(desc.Description);
    UINT support{};
    check(p.device->CheckFormatSupport(DXGI_FORMAT_R32G32B32A32_FLOAT, &support),
          "Check FLOAT processing support");
    if (!(support & D3D11_FORMAT_SUPPORT_MIP_AUTOGEN))
        throw std::runtime_error("GPU lacks FLOAT mipmap support");
    p.color_shader = p.compile("color_main");
    p.geometry_shader = p.compile("geometry_main");
    p.preview_shader = p.compile("preview_main");
    p.scopes_shader = p.compile("scopes_main");
    D3D11_BUFFER_DESC buffer{};
    buffer.ByteWidth = sizeof(Parameters);
    buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    check(p.device->CreateBuffer(&buffer, nullptr, &p.constants), "Create GPU parameters");
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    check(p.device->CreateSamplerState(&sampler, &p.sampler), "Create processing sampler");
}
std::shared_ptr<const Image> GpuProcessor::correctOptics(std::shared_ptr<const Image> source,
                                                        const OpticalMap &map, const RawFrame &frame,
                                                        float strength, const CancelCheck &cancel) {
    if (!impl_->optics)
        impl_->optics = std::make_unique<GpuOptics>(impl_->device.Get());
    return impl_->optics->correct(impl_->device.Get(), impl_->context.Get(), std::move(source), map,
                                  frame, strength, cancel);
}
GpuProcessor::~GpuProcessor() = default;
QString GpuProcessor::adapter() const {
    return impl_->adapter;
}
Rgb GpuProcessor::sampleGlobal(const Edits &edits, const RawFrame &frame, int x, int y, const CancelCheck &cancel) {
    auto &p = *impl_;
    if (!p.input || x < 0 || y < 0 || x >= p.input->width || y >= p.input->height)
        throw std::invalid_argument("Pick a point inside the photograph");
    const auto cleanup = qScopeGuard([&] {
        if (p.tiled)
            p.releaseTileScratch();
    });
    if (p.tiled) {
        const auto area = p.paddedTile(x, y, 1, p.tileHalo(edits));
        p.prepareTile(area, edits, frame, cancel);
        x -= area.x();
        y -= area.y();
    }
    ComPtr<ID3D11Texture2D> staging;
    Rgb rgb{};
    p.readTile(p.color, {x, y, 1, 1}, staging, [&](const auto &mapped) {
        std::copy_n(static_cast<const float *>(mapped.pData), 3, rgb.begin());
    });
    return rgb;
}
float GpuProcessor::sampleCurve(const Edits &edits, const RawFrame &frame, int group, int channel, int x,
                                int y, const CancelCheck &cancel) {
    auto &p = *impl_;
    if (!p.input || x < 0 || y < 0 || x >= p.input->width || y >= p.input->height)
        throw std::invalid_argument("Pick a point inside the photograph");
    const auto cleanup = qScopeGuard([&] {
        if (p.tiled)
            p.releaseTileScratch();
    });
    if (p.tiled) {
        const auto area = p.paddedTile(x, y, 1, p.tileHalo(edits, group));
        p.prepareTile(area, edits, frame, cancel);
        x -= area.x();
        y -= area.y();
    }
    Edits local = edits;
    ID3D11ShaderResourceView *source = nullptr;
    if (group) {
        auto found = std::find_if(edits.masks.begin(), edits.masks.end(),
                                  [group](const auto &g) { return g.id == group; });
        if (found == edits.masks.end())
            throw std::runtime_error("The local adjustment set is no longer available");
        const auto *surface = p.process_masks(edits, frame, cancel, group);
        source = surface ? surface->srv.Get() : nullptr;
        local = {};
        local.grade = found->grade;
        local.white_balance = found->white_balance;
        local.defringe = found->defringe;
    } else
        source = p.prepare_details(edits, cancel);
    local.grade = grade_before_curve(local.grade, channel);
    fill_color_parameters(p.params, local, frame);
    p.params.source[3] = source ? 1 : 0;
    p.params.output_size[2] = x;
    p.params.output_size[3] = y;
    if (!p.curve_probe_shader)
        p.curve_probe_shader = p.compile("curve_probe_main");
    p.curve_probe.ensure(p.device.Get(), 1, 1, false, true);
    p.dispatch(p.curve_probe_shader.Get(), p.curve_probe, source);
    const auto image = p.read(p.curve_probe);
    const auto *rgb = reinterpret_cast<const float *>(image.constBits());
    check_cancelled(cancel);
    return curve_input_value({rgb[0], rgb[1], rgb[2]}, channel);
}
std::shared_ptr<CurvePreview> GpuProcessor::curvePreview(const Edits &edits, const RawFrame &raw,
                                                        const GpuPreview &output, int group, int channel,
                                                        const CancelCheck &cancel) {
    auto &gpu = *impl_;
    auto &finalGpu = output_in_other_ ? *other_->impl_ : gpu;
    const auto input = gpu.input;
    const auto storage = output.storage_size;
    if (!input || storage.width <= 0 || storage.height <= 0 ||
        (finalGpu.tiled ? !finalGpu.tiled_frame : !finalGpu.final_surface))
        throw GpuRequestError("Open a photograph for the curve preview");
    check_cancelled(cancel);
    Edits before;
    if (group) {
        const auto selected = std::find_if(edits.masks.begin(), edits.masks.end(),
                                           [group](const auto &mask) { return mask.id == group; });
        if (selected == edits.masks.end())
            throw GpuRequestError("The mask set is unavailable");
        before.grade = selected->grade;
        before.white_balance = selected->white_balance;
        before.defringe = selected->defringe;
    } else {
        before = edits;
    }
    before.grade = grade_before_curve(before.grade, channel);
    const auto size = oriented_size(storage.width, storage.height, output.orientation);
    const double scale = std::min(1., 1024. / std::max(size.width, size.height));
    const int width = std::max(1, qRound(size.width * scale));
    const int height = std::max(1, qRound(size.height * scale));
    auto result = std::make_shared<CurvePreview>();
    result->samples.resize(size_t(width) * height);
    Image photo(width, height);
    QImage thumbnail;
    if (!finalGpu.tiled) {
        if (!finalGpu.curve_photo_shader)
            finalGpu.curve_photo_shader = finalGpu.compile("curve_photo_main");
        Surface target;
        target.ensure(finalGpu.device.Get(), width, height, false, true);
        auto &params = finalGpu.params;
        params.output_size[0] = width;
        params.output_size[1] = height;
        params.sampling[0] = storage.width;
        params.sampling[1] = storage.height;
        params.sampling[2] = output.orientation;
        finalGpu.dispatch(finalGpu.curve_photo_shader.Get(), target, finalGpu.final_surface->srv.Get());
        thumbnail = finalGpu.read(target);
    }
    const int side = gpu.tiled ? 768 : std::max(input->width, input->height);
    const int columns = (input->width + side - 1) / side;
    const int rows = (input->height + side - 1) / side;
    struct Site { int col, row, index; };
    std::vector<std::vector<Site>> sites(size_t(columns) * rows);
    const MaskSpace plane{edits.lens, edits.ca, {}, 0, sampling_scale(raw)};
    MaskGeometry map(raw, {edits.lens, edits.ca, edits.geometry, raw.metadata.value("orientation_libraw", 0)});
    for (int row = 0; row < height; ++row) {
        check_cancelled(cancel);
        for (int col = 0; col < width; ++col) {
            const int index = row * width + col;
            const Point center{std::floor((col + .5) * size.width / width) + .5,
                               std::floor((row + .5) * size.height / height) + .5};
            if (finalGpu.tiled) {
                const auto pixel = display_to_sensor(center, storage.width, storage.height, output.orientation);
                photo.pixels[index] = finalGpu.tiled_frame->levels.at(0)->pixels.at(
                    size_t(pixel.y) * storage.width + int(pixel.x));
            } else {
                const auto *pixel = reinterpret_cast<const float *>(thumbnail.constScanLine(row)) + col * 4;
                std::copy_n(pixel, 3, photo.pixels[index].begin());
            }
            const auto point = map.into(plane, {center.x, center.y});
            if (point[0] >= 0 && point[1] >= 0 && point[0] < input->width && point[1] < input->height) {
                const int sx = int(point[0]), sy = int(point[1]);
                sites[(sy / side) * columns + sx / side].push_back({sx, sy, index});
            }
        }
    }
    result->photo = to_srgb(photo, nullptr, edits.output_rolloff);
    const auto cleanup = qScopeGuard([&] {
        if (gpu.tiled)
            gpu.releaseTileScratch();
        else
            gpu.trim_mask_cache();
    });
    if (!gpu.curve_samples_shader)
        gpu.curve_samples_shader = gpu.compile("curve_samples_main");
    const int halo = gpu.tileHalo(edits, group);
    const float range = std::log1p(before.grade.curves.range);
    Surface coordinates, samples;
    std::vector<std::array<float, 2>> offsets;
    for (int tile = 0; tile < columns * rows; ++tile) {
        check_cancelled(cancel);
        const auto &batch = sites[tile];
        if (batch.empty())
            continue;
        QRect area;
        if (gpu.tiled) {
            area = gpu.paddedTile(tile % columns * side, tile / columns * side, side, halo);
            gpu.prepareTile(area, edits, raw, cancel);
        }
        ID3D11ShaderResourceView *source = nullptr;
        ComPtr<ID3D11ShaderResourceView> field;
        if (group) {
            const auto *surface = gpu.process_masks(edits, raw, cancel, group, &field);
            if (!field)
                continue;
            source = surface ? surface->srv.Get() : nullptr;
        } else {
            source = gpu.prepare_details(edits, cancel);
        }
        const int stride = std::min(1024, int(batch.size()));
        const int lines = (int(batch.size()) + stride - 1) / stride;
        coordinates.ensure(gpu.device.Get(), stride, lines, false, false, DXGI_FORMAT_R32G32_FLOAT);
        samples.ensure(gpu.device.Get(), stride, lines, false, true);
        offsets.resize(size_t(stride) * lines);
        for (size_t index = 0; index < batch.size(); ++index)
            offsets[index] = {float(batch[index].col - area.x()), float(batch[index].row - area.y())};
        gpu.context->UpdateSubresource(coordinates.texture.Get(), 0, nullptr, offsets.data(),
                                       UINT(stride * sizeof(offsets[0])), 0);
        fill_color_parameters(gpu.params, before, raw);
        gpu.params.source[3] = source ? 1 : 0;
        gpu.params.output_size[0] = stride;
        gpu.params.output_size[1] = lines;
        gpu.params.output_size[2] = unsigned(batch.size());
        gpu.params.output_size[3] = group != 0;
        gpu.dispatch(gpu.curve_samples_shader.Get(), samples, source, coordinates.srv.Get(), field.Get());
        const auto values = gpu.read(samples);
        for (int line = 0; line < lines; ++line) {
            check_cancelled(cancel);
            const auto *pixel = reinterpret_cast<const float *>(values.constScanLine(line));
            for (int col = 0; col < stride && line * stride + col < int(batch.size()); ++col, pixel += 4) {
                const Rgb rgb{pixel[0], pixel[1], pixel[2]};
                float hueWeight = 1.f;
                auto value = curve_input_value(rgb, channel, &hueWeight);
                if (channel < 4 || channel == 4 + LumaSat)
                    value = std::log1p(std::max(0.f, value)) / range;
                if (!std::isfinite(value))
                    continue;
                auto &sample = result->samples[batch[line * stride + col].index];
                sample.input = std::clamp(value, 0.f, 1.f);
                sample.coverage = hueWeight * pixel[3];
                if (channel >= 1 && channel <= 3)
                    std::transform(rgb.begin(), rgb.end(), sample.rgb.begin(),
                                   [range](float component) { return std::log1p(std::max(0.f, component)) / range; });
            }
        }
    }
    return result;
}
GpuPreview GpuProcessor::processStage(std::shared_ptr<const Image> input, const Edits &edits,
                                 const RawFrame &frame, View view, bool fit, const CancelCheck &cancel,
                                 bool direct, bool full_resolution, int mask_scope_id, bool validated,
                                 bool accept_host_image) {
    check_cancelled(cancel);
    validate_edits(edits, input->width, input->height);
    if (!validated)
        MaskCoverageCache(frame, edits.lens, edits.ca).validate(edits.masks, cancel);
    const bool tiled = frame.metadata.contains("pixel_shift") || input->pixels.size() > 40'000'000 ||
                       std::max(input->width, input->height) > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    if (impl_->input && impl_->tiled != tiled) {
        GpuProcessor replacement;
        impl_.swap(replacement.impl_);
    }
    auto &p = *impl_;
    p.tiled = tiled;
    std::vector<StageTiming> timings;
    StageClock timing(timings);
    if (tiled) {
        if (input != p.input) {
            p.input = std::move(input);
            p.tiled_key.reset();
            p.tiled_frame.reset();
        }
        // These output-only fields do not participate in the linear tile/pyramid key.
        if (p.tiled_key) {
            p.tiled_key->output_rolloff = edits.output_rolloff;
            p.tiled_key->output_peak_nits = edits.output_peak_nits;
        }
        const bool cached = p.tiled_key && *p.tiled_key == edits &&
                            p.orientation == frame.metadata.value("orientation_libraw", 0) &&
                            (!mask_scope_id || mask_scope_id == p.tiled_scope_id);
        if (!cached) {
            p.developTiled(edits, frame, mask_scope_id, cancel);
            p.orientation = frame.metadata.value("orientation_libraw", 0);
        }
        if (cached && p.tiled_scope_rolloff != edits.output_rolloff) {
            auto updated = calculate_scopes(*p.tiled_frame->levels.front(), p.tiled_frame->orientation,
                                            cancel, {}, edits.output_rolloff);
            check_cancelled(cancel);
            p.scopes = std::move(updated);
            p.tiled_scope_rolloff = edits.output_rolloff;
        }
        timing.mark("Tiled development and preview pyramid (GPU / host)", cached);
        const auto &f = *p.tiled_frame;
        const auto size = oriented_size(f.width, f.height, f.orientation);
        if (full_resolution)
            view = {size.width, size.height, size.width * .5, size.height * .5, 1};
        else if (fit) {
            view.center_x = size.width * .5;
            view.center_y = size.height * .5;
            view.zoom =
                std::clamp(.95 * std::min(double(view.width) / size.width, double(view.height) / size.height),
                           .005, 16.);
        }
        GpuPreview result;
        result.view = view;
        result.storage_size = {f.width, f.height};
        result.orientation = f.orientation;
        result.scopes = p.scopes;
        result.local_scopes = mask_scope_id ? p.tiled_local_scopes[edits.output_rolloff] : nullptr;
        result.host_image = f.levels.front();
        if (direct && !full_resolution)
            result.frame = p.tiled_frame;
        else if (!full_resolution || !accept_host_image)
            result.linear = f.renderView(view, cancel);
        ++p.counters.previews;
        result.counters = p.counters;
        result.timings = std::move(timings);
        return result;
    }
    const auto previous = p.counters;
    auto &v = p.params;
    const bool new_input = p.input != input;
    if (new_input) {
        check_cancelled(cancel);
        p.color.ensure(p.device.Get(), input->width, input->height, true, false);
        D3D11_BUFFER_DESC desc{};
        const auto bytes = input->pixels.size() * sizeof(Rgb);
        if (bytes > UINT_MAX)
            throw GpuRequestError("Image exceeds GPU upload limit");
        desc.ByteWidth = UINT(bytes);
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        desc.StructureByteStride = sizeof(Rgb);
        D3D11_SUBRESOURCE_DATA data{};
        data.pSysMem = input->pixels.data();
        p.input_view.Reset();
        p.input_buffer.Reset();
        check(p.device->CreateBuffer(&desc, &data, &p.input_buffer), "Upload reconstructed image");
        D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        srv.Buffer.NumElements = UINT(input->pixels.size());
        check(p.device->CreateShaderResourceView(p.input_buffer.Get(), &srv, &p.input_view),
              "Create reconstructed image view");
        p.input = input;
        p.color_key.reset();
        p.noise_key.reset();
        p.sharp_key.reset();
        p.fine_radius.reset();
        p.opponent_valid = false;
        p.broad_valid = false;
        p.masks_key.reset();
        p.mask_cache.clear();
        p.mask_geometry = std::make_unique<MaskGeometry>(frame, MaskSpace{edits.lens, edits.ca, {}, 0});
        p.local_scope_mask = {};
        ++p.counters.uploads;
    }
    v.source[0] = input->width;
    v.source[1] = input->height;
    v.tile[2] = input->width;
    v.tile[3] = input->height;
    v.source[2] = frame.metadata.value("orientation_libraw", 0);
    if (p.orientation != int(v.source[2])) {
        p.orientation = int(v.source[2]);
        p.geometry_key.reset();
        ++p.revision;
    }
    const auto key = std::make_tuple(edits.grade, edits.white_balance, edits.vignette, edits.defringe);
    timing.mark("Upload", !new_input);
    auto *detail_input = p.prepare_details(edits, cancel);
    timing.mark("Detail filters", previous.noise_passes == p.counters.noise_passes &&
                                      previous.sharp_passes == p.counters.sharp_passes);
    const bool new_color =
        !p.color_key || *p.color_key != key || p.color_detail_revision != p.detail_revision;
    if (new_color) {
        fill_color_parameters(p.params, edits, frame);
        p.dispatch(p.color_shader.Get(), p.color, detail_input);
        p.context->GenerateMips(p.color.srv.Get());
        p.color_key = key;
        p.color_detail_revision = p.detail_revision;
        ++p.color_revision;
        ++p.revision;
        ++p.counters.color_passes;
    }
    check_cancelled(cancel);
    timing.mark("Global color", !new_color);
    MaskSpace maskSpace{edits.lens, edits.ca, {}, 0};
    maskSpace.sampling_scale = sampling_scale(frame);
    if (!p.mask_geometry || p.mask_geometry->space() != maskSpace) {
        p.mask_geometry = std::make_unique<MaskGeometry>(frame, maskSpace);
        p.mask_cache.clear();
        p.local_scope_mask = {};
        p.masks_key.reset();
    }
    Surface *developed = p.process_masks(edits, frame, cancel);
    timing.mark("Local masks", previous.local_passes == p.counters.local_passes);
    int orientation = int(v.source[2]);
    std::shared_ptr<const Scopes> local_scopes;
    for (const auto &group : edits.masks)
        if (group.id == mask_scope_id) {
            if (p.local_scope_revision != p.local_revision || p.local_scope_id != mask_scope_id || p.local_scope_rolloff != edits.output_rolloff) {
                auto coverage = group;
                coverage.enabled = true;
                coverage.opacity = 1;
                p.mask_coverage(coverage, p.local_scope_mask, cancel);
                const auto region_size = oriented_size(input->width, input->height, orientation);
                const int dx = (region_size.width + 511) / 512, dy = (region_size.height + 511) / 512;
                v.sampling[0] = input->width;
                v.sampling[1] = input->height;
                v.sampling[2] = orientation;
                v.sampling[3] = 2 | (edits.output_rolloff ? 4 : 0);
                v.output_size[0] = (region_size.width + dx - 1) / dx;
                v.output_size[1] = (region_size.height + dy - 1) / dy;
                v.output_size[2] = dx;
                v.output_size[3] = dy;
                p.local_scopes = p.read_scopes(developed->srv.Get(), p.local_scope_mask.surface.srv.Get());
                check_cancelled(cancel);
                p.local_scope_revision = p.local_revision;
                p.local_scope_rolloff = edits.output_rolloff;
                p.local_scope_id = mask_scope_id;
            }
            local_scopes = p.local_scopes;
            break;
        }
    timing.mark("Local scopes", !mask_scope_id);
    if (geometry_active(edits.geometry)) {
        const auto &g = edits.geometry;
        if (!p.geometry_key || *p.geometry_key != g || p.geometry_color_revision != p.local_revision) {
            const auto oriented = oriented_size(input->width, input->height, orientation);
            const int w = g.quarter_turns % 2 ? oriented.height : oriented.width;
            const int h = g.quarter_turns % 2 ? oriented.width : oriented.height;
            v.geometry[0] = w;
            v.geometry[1] = h;
            v.geometry[2] = g.quarter_turns;
            v.geometry[3] = unsigned(g.flip_horizontal) | (unsigned(g.flip_vertical) << 1);
            const int x0 = std::clamp(int(std::floor(g.left * w)), 0, w - 1),
                      y0 = std::clamp(int(std::floor(g.top * h)), 0, h - 1);
            const int x1 = std::clamp(int(std::ceil(g.right * w)), x0 + 1, w),
                      y1 = std::clamp(int(std::ceil(g.bottom * h)), y0 + 1, h);
            v.crop[0] = x0;
            v.crop[1] = y0;
            v.crop[2] = x1 - x0;
            v.crop[3] = y1 - y0;
            const double a = g.straighten * std::numbers::pi / 180;
            const double scale = g.fill
                                     ? std::max(std::abs(std::cos(a)) + double(h) / w * std::abs(std::sin(a)),
                                                std::abs(std::cos(a)) + double(w) / h * std::abs(std::sin(a)))
                                     : 1;
            v.rotation[0] = float(std::cos(a) / scale);
            v.rotation[1] = float(std::sin(a) / scale);
            v.rotation[2] = g.straighten != 0;
            v.rotation[3] = float((w - 1) * .5 - (std::cos(a) / scale) * (w - 1) * .5 +
                                  (std::sin(a) / scale) * (h - 1) * .5);
            v.misc[1] = float((h - 1) * .5 - (std::sin(a) / scale) * (w - 1) * .5 -
                              (std::cos(a) / scale) * (h - 1) * .5);
            p.geometry.ensure(p.device.Get(), x1 - x0, y1 - y0, true, false);
            p.dispatch(p.geometry_shader.Get(), p.geometry, developed->srv.Get());
            p.context->GenerateMips(p.geometry.srv.Get());
            p.geometry_key = g;
            p.geometry_color_revision = p.local_revision;
            ++p.revision;
            ++p.counters.geometry_passes;
        }
        developed = &p.geometry;
        orientation = 0;
    } else if (!p.geometry_key || *p.geometry_key != edits.geometry) {
        p.geometry = {};
        p.geometry_key = edits.geometry;
        ++p.revision;
    }
    check_cancelled(cancel);
    timing.mark("Output geometry", previous.geometry_passes == p.counters.geometry_passes);
    if (!edits.pixels.empty()) {
        const auto space = pixel_space(edits, frame);
        if (!p.pixel_output.texture || p.pixel_revision != p.revision || p.pixel_key != edits.pixels ||
            p.pixel_space_key != space) {
            p.pixel_output.ensure(p.device.Get(), developed->width, developed->height, true, false);
            p.context->CopySubresourceRegion(p.pixel_output.texture.Get(), 0, 0, 0, 0,
                                             developed->texture.Get(), 0, nullptr);
            for (const auto &site :
                 locate_pixels(edits, frame, {developed->width, developed->height}, orientation)) {
                const auto &rgb = edits.pixels[site.index].rgb;
                const float rgba[]{rgb[0], rgb[1], rgb[2], 1.f};
                const D3D11_BOX box{UINT(site.x), UINT(site.y), 0, UINT(site.x + 1), UINT(site.y + 1), 1};
                p.context->UpdateSubresource(p.pixel_output.texture.Get(), 0, &box, rgba, sizeof(rgba), 0);
            }
            p.context->GenerateMips(p.pixel_output.srv.Get());
            p.pixel_key = edits.pixels;
            p.pixel_space_key = space;
            p.pixel_revision = ++p.revision;
        }
        developed = &p.pixel_output;
    } else if (p.pixel_output.texture) {
        p.pixel_output = {};
        p.pixel_key.clear();
        ++p.revision;
    }
    const bool scopes_cached = p.scope_revision == p.revision && p.scope_rolloff == edits.output_rolloff;
    p.trim_mask_cache();
    if (!mask_scope_id)
        p.local_scope_mask = {};
    const auto size = oriented_size(developed->width, developed->height, orientation);
    v.sampling[0] = developed->width;
    v.sampling[1] = developed->height;
    v.sampling[2] = orientation;
    if (!scopes_cached) {
        const int dx = (size.width + 511) / 512, dy = (size.height + 511) / 512;
        const int w = (size.width + dx - 1) / dx, h = (size.height + dy - 1) / dy;
        v.sampling[3] = 1 | (edits.output_rolloff ? 4 : 0);
        v.output_size[0] = w;
        v.output_size[1] = h;
        v.output_size[2] = dx;
        v.output_size[3] = dy;
        p.scopes = p.read_scopes(developed->srv.Get());
        check_cancelled(cancel);
        p.scope_revision = p.revision;
        p.scope_rolloff = edits.output_rolloff;
    }
    timing.mark("Scopes / GPU synchronization", scopes_cached);
    if (full_resolution) {
        view = {size.width, size.height, size.width * .5, size.height * .5, 1};
    } else if (fit) {
        view.center_x = size.width * .5;
        view.center_y = size.height * .5;
        view.zoom = std::clamp(
            .95 * std::min(double(view.width) / size.width, double(view.height) / size.height), .005, 16.0);
    }
    p.final_surface = developed;
    if (full_resolution && accept_host_image) {
        auto host = std::make_shared<Image>(developed->width, developed->height);
        ComPtr<ID3D11Texture2D> staging;
        constexpr int stripHeight = 512;
        for (int top = 0; top < host->height; top += stripHeight) {
            check_cancelled(cancel);
            const int rows = std::min(stripHeight, host->height - top);
            p.readTile(*developed, {0, top, host->width, rows}, staging, [&](const auto &mapping) {
                for (int row = 0; row < rows; ++row) {
                    const auto *src = reinterpret_cast<const float *>(
                        static_cast<const char *>(mapping.pData) + size_t(row) * mapping.RowPitch);
                    auto *dst = host->pixels.data() + size_t(top + row) * host->width;
                    for (int col = 0; col < host->width; ++col)
                        std::memcpy(dst[col].data(), src + 4 * col, sizeof(Rgb));
                }
            });
        }
        timing.mark("Linear RGB readback");
        ++p.counters.previews;
        return {{}, p.scopes, view, {host->width, host->height}, orientation, p.counters, {},
                local_scopes, std::move(timings), std::move(host)};
    }
    if (direct) {
        auto shared = p.publish(*developed, orientation);
        ++p.counters.previews;
        timing.mark("Publish");
        return {{},
                p.scopes,
                view,
                {developed->width, developed->height},
                orientation,
                p.counters,
                shared,
                local_scopes,
                std::move(timings)};
    }
    p.preview.ensure(p.device.Get(), view.width, view.height, false, true);
    v.sampling[3] = 0;
    v.output_size[0] = view.width;
    v.output_size[1] = view.height;
    v.view[0] = float(view.center_x - view.width / (2 * view.zoom));
    v.view[1] = float(view.center_y - view.height / (2 * view.zoom));
    v.view[2] = float(1 / view.zoom);
    v.view[3] = float(std::max(0.0, std::log2(1 / view.zoom)));
    check_cancelled(cancel);
    p.dispatch(p.preview_shader.Get(), p.preview, developed->srv.Get());
    auto linear = p.read(p.preview);
    if (full_resolution)
        p.preview = {};
    check_cancelled(cancel);
    ++p.counters.previews;
    timing.mark("Preview / readback");
    return {linear,
            p.scopes,
            view,
            {developed->width, developed->height},
            orientation,
            p.counters,
            {},
            local_scopes,
            std::move(timings)};
}
}
#else
namespace rawdev::gui {
struct GpuProcessor::Impl {};
GpuProcessor::GpuProcessor() {
    throw std::runtime_error("D3D11 compute is available on Windows only");
}
GpuProcessor::~GpuProcessor() = default;
QString GpuProcessor::adapter() const {
    return {};
}
Rgb GpuProcessor::sampleGlobal(const Edits &, const RawFrame &, int, int, const CancelCheck &) {
    throw std::runtime_error("D3D11 compute is unavailable");
}
float GpuProcessor::sampleCurve(const Edits &, const RawFrame &, int, int, int, int, const CancelCheck &) {
    throw std::runtime_error("D3D11 compute is unavailable");
}
GpuPreview GpuProcessor::processStage(std::shared_ptr<const Image>, const Edits &, const RawFrame &, View, bool,
                                 const CancelCheck &, bool, bool, int, bool, bool) {
    throw std::runtime_error("D3D11 compute is unavailable");
}
}
#endif

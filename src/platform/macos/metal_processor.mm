// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "rawdev/patch_denoise.hpp"
#include "gpu_optics_parameters.hpp"
#include "backend.hpp"
#include "gpu_parameters.hpp"
#include "metal_common.hpp"
#include "rawdev_metal_shaders.hpp"
#include <QRect>
#include <cmath>
#include <deque>
#include <map>

namespace rawdev::gui {
namespace {
using Texture = id<MTLTexture>;
using Buffer = id<MTLBuffer>;
constexpr int tile_side = 768;
// Commit the tail of one tile while the CPU prepares the next. Drain on
// cancellation before abandoning the frame so repeated slider changes cannot
// build up an unbounded queue of stale GPU work.
class TileWindow {
    struct Pending {
        id<MTLCommandBuffer> cmd;
        std::function<void()> read;
    };
    std::deque<Pending> pending;
    void completeOldest() {
        auto &tile = pending.front();
        if (tile.cmd) {
            [tile.cmd waitUntilCompleted];
            metal_check(tile.cmd.status == MTLCommandBufferStatusCompleted, "Metal tile failed",
                        tile.cmd.error);
        }
        auto read = std::move(tile.read);
        pending.pop_front();
        if (read)
            read();
    }

  public:
    void submit(id<MTLCommandBuffer> cmd, std::function<void()> read = {}) {
        pending.push_back({cmd, std::move(read)});
        if (cmd)
            [cmd commit];
        if (pending.size() == 2)
            completeOldest();
    }
    void finish() {
        while (!pending.empty())
            completeOldest();
    }
    ~TileWindow() {
        for (auto &tile : pending)
            [tile.cmd waitUntilCompleted];
    }
};
struct MaskParameters {
    unsigned count[4]{};
    float group[4]{}, range[4]{}, extra[4]{};
    // Shape coverage has already been projected into this tile. The shader's
    // precomputed-coverage branch does not access its shape and point arrays.
    unsigned shapes[64][16]{};
    float points[2048][4]{};
};
int halo_for(const Edits &e) {
    int h = e.noise.enabled ? ((e.noise.method == NoiseMethod::Wavelet) ? 3 : e.noise.radius) : 0;
    if (e.noise.enabled && e.noise.method == NoiseMethod::Patch)
        h = patch_search_halo + (e.noise.coarse > 0 ? patch_scale_halo : 0);
    if (e.noise.enabled && e.noise.blotches > 0)
        h += 22;
    if (e.sharpening.enabled)
        h += int(detail_gaussian_kernel(e.sharpening.clarity != 0 ? 16.f : e.sharpening.radius).size() / 2);
    if (e.defringe.enabled)
        h += e.defringe.radius;
    for (const auto &g : e.masks)
        if (g.defringe.enabled)
            h += g.defringe.radius;
    return h;
}
bool has_detail_filters(const Edits &e) {
    return e.noise.active() ||
           (e.sharpening.enabled && (e.sharpening.amount != 0 || e.sharpening.clarity != 0));
}
}

struct GpuProcessor::Impl {
    id<MTLDevice> device = metal_device();
    id<MTLCommandQueue> queue = [device newCommandQueue];
    std::map<std::string, id<MTLComputePipelineState>> pipelines;
    Texture dummy = metal_texture(device, 1, 1, MTLPixelFormatRGBA32Float, MTLTextureUsageShaderRead);
    Texture dummyArray = metal_texture(device, 1, 1, MTLPixelFormatR32Float, MTLTextureUsageShaderRead, true);
    GpuCounters counters{};
    std::shared_ptr<const Image> input;
    std::weak_ptr<const Image> patchSource;
    Rgb patchSigma{};
    void preparePatchSigma(const std::shared_ptr<const Image> &source, const NoiseReduction &noise,
                           const CancelCheck &cancel) {
        if (noise.active() && noise.method == NoiseMethod::Patch && patchSource.lock() != source) {
            patchSigma = estimate_patch_noise(*source, cancel);
            patchSource = source;
        }
    }
    std::optional<Edits> key;
    std::shared_ptr<const Image> beforePixels, packedSource;
    Buffer packedInput;
    std::weak_ptr<const Image> tileSource;
    Buffer tileInput;
    void prepareTileInput(const std::shared_ptr<const Image> &image) {
        if (tileInput && tileSource.lock() == image)
            return;
        tileInput = nil;
        tileSource.reset();
        const auto bytes = image->pixels.size() * sizeof(Rgb);
        const auto budget = std::min<NSUInteger>(512ULL << 20, device.recommendedMaxWorkingSetSize / 8);
        if (bytes > std::min(budget, device.maxBufferLength)) return;
        tileInput = shared_image_buffer(device, image);
        if (!tileInput) {
            tileInput = [device newBufferWithBytes:image->pixels.data() length:bytes options:MTLResourceStorageModeShared];
            if (tileInput) ++counters.uploads;
        }
        if (tileInput) tileSource = image;
    }
    // Aliasing pointers to the surface are handed to CPU readers and the
    // presenter. The pool can write again only after every reader releases it.
    struct SharedLevel {
        Buffer buffer;
        std::pmr::monotonic_buffer_resource arena;
        Image image;
        SharedLevel(Buffer storage, int w, int h)
            : buffer(storage), arena(buffer.contents, buffer.length, std::pmr::null_memory_resource()),
              image(w, h, &arena) {}
    };
    struct Surface {
        SharedLevel base;
        NativeGpuImage native;
        std::vector<std::unique_ptr<SharedLevel>> mips;
        Surface(Buffer storage, int w, int h) : base(storage, w, h), native{storage, {}} {
            mips.reserve(16);
            native.mips.reserve(16);
        }
    };
    struct Slot {
        std::shared_ptr<Surface> storage;
        std::weak_ptr<Surface> published;
    };
    std::vector<Slot> surfaces;
    std::shared_ptr<Surface> surface(int w, int h) {
        std::erase_if(surfaces, [&](const Slot &s) {
            return s.storage->base.image.width != w || s.storage->base.image.height != h;
        });
        auto publish = [](Slot &slot) {
            // Each publication has its own control block so weak references to
            // an old photograph cannot reacquire a recycled allocation.
            auto owner = std::make_shared<std::shared_ptr<Surface>>(slot.storage);
            auto frame = std::shared_ptr<Surface>(owner, slot.storage.get());
            slot.published = frame;
            return frame;
        };
        for (auto &s : surfaces)
            if (s.published.expired())
                return publish(s);
        Buffer b = [device newBufferWithLength:size_t(w) * h * sizeof(Rgb)
                                       options:MTLResourceStorageModeShared];
        if (!b)
            return {};
        auto s = std::make_shared<Surface>(b, w, h);
        if (surfaces.size() >= 2)
            return s;
        surfaces.push_back({std::move(s), {}});
        return publish(surfaces.back());
    }
    bool densePixels = false;
    NoiseReduction packedNoise;
    Sharpening packedSharpening;
    std::shared_ptr<GpuFrame> frame;
    std::shared_ptr<const Scopes> scopes, localScopes;
    int scopeId = 0, orientation = -1;

    struct MaskCacheKey {
        int width{}, height{};
        MaskSpace space;
        Matrix3 camera;
        nlohmann::json metadata, embeddedLens;
        std::vector<MaskSpace> authoringSpaces;
        bool operator==(const MaskCacheKey &) const = default;
    };
    std::optional<MaskCacheKey> maskKey;
    std::unique_ptr<MaskCoverageCache> maskCache;
    MaskCoverageCache *maskCoverage(const RawFrame &raw, const Edits &edits) {
        if (edits.masks.empty()) {
            maskCache.reset();
            maskKey.reset();
            return nullptr;
        }
        MaskCacheKey next{raw.width, raw.height, {edits.lens, edits.ca, {}, 0, sampling_scale(raw)},
                          raw.camera_to_srgb, raw.metadata, raw.embedded_lens, {}};
        // Coordinate fields are retained by the cache. Drop fields from old
        // authoring spaces when their shapes disappear or are re-anchored.
        for (const auto &group : edits.masks)
            for (const auto &shape : group.shapes)
                if (shape.anchored && std::find(next.authoringSpaces.begin(), next.authoringSpaces.end(),
                                               shape.space) == next.authoringSpaces.end())
                    next.authoringSpaces.push_back(shape.space);
        if (maskKey != next) {
            const auto budget = std::min<NSUInteger>(256ULL << 20, device.recommendedMaxWorkingSetSize / 16);
            maskCache = std::make_unique<MaskCoverageCache>(raw, edits.lens, edits.ca, budget);
            maskKey = std::move(next);
        }
        maskCache->prune(edits.masks);
        return maskCache.get();
    }

    struct TiledDetail {
        std::weak_ptr<const Image> source;
        NoiseReduction noise;
        Sharpening sharpening;
        int orientation{}, halo{};
        std::vector<Texture> tiles;
    };
    std::optional<TiledDetail> tiledDetail;
    std::vector<Texture> *detailTiles(const std::shared_ptr<const Image> &image, const Edits &edits,
                                      int flip, int halo) {
        if (!has_detail_filters(edits)) {
            tiledDetail.reset();
            return nullptr;
        }
        const int columns = (image->width - 1) / tile_side + 1;
        const int rows = (image->height - 1) / tile_side + 1;
        // Retain the exact tile halos. Grading filters may sample these pixels
        // before the tile interior is published.
        const auto width = size_t(image->width) + 2 * size_t(halo) * (columns - 1);
        const auto height = size_t(image->height) + 2 * size_t(halo) * (rows - 1);
        const auto budget = std::min<NSUInteger>(1024ULL << 20, device.recommendedMaxWorkingSetSize / 48);
        if (width > budget / sizeof(MetalPixel) / height) {
            tiledDetail.reset();
            return nullptr;
        }
        if (!tiledDetail || tiledDetail->source.lock() != image || tiledDetail->noise != edits.noise ||
            tiledDetail->sharpening != edits.sharpening || tiledDetail->orientation != flip ||
            tiledDetail->halo != halo) {
            tiledDetail = TiledDetail{image, edits.noise, edits.sharpening, flip, halo,
                                      std::vector<Texture>(size_t(columns) * rows)};
        }
        return &tiledDetail->tiles;
    }

    Buffer buffer(NSUInteger bytes, const void *data = nullptr) {
        Buffer b = data ? [device newBufferWithBytes:data length:bytes options:MTLResourceStorageModeShared]
                        : [device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
        metal_check(b != nil, "Allocate Metal working buffer");
        return b;
    }
    id<MTLComputePipelineState> kernel(const std::string &name) {
        if (auto i = pipelines.find(name); i != pipelines.end())
            return i->second;
        for (const auto &s : metal_sources::kernels)
            if (name == s.name) {
                NSError *err = nil;
                auto opts = [MTLCompileOptions new];
                opts.fastMathEnabled = NO;
                auto library = [device newLibraryWithSource:[NSString stringWithUTF8String:s.code]
                                                    options:opts
                                                      error:&err];
                metal_check(library != nil, s.name, err);
                auto function = [library newFunctionWithName:[NSString stringWithUTF8String:s.name]];
                metal_check(function != nil, s.name);
                auto state = [device newComputePipelineStateWithFunction:function error:&err];
                metal_check(state != nil, s.name, err);
                pipelines.emplace(name, state);
                return state;
            }
        throw std::logic_error("Unknown Metal compute function: " + name);
    }

    bool fitsFrameBuffer(const Image &image) const {
        const auto bytes = image.pixels.size() * sizeof(Rgb);
        // The input and result are retained for consecutive slider updates.
        const auto budget = std::min<NSUInteger>(512ULL << 20, device.recommendedMaxWorkingSetSize / 8);
        return bytes <= budget && bytes <= device.maxBufferLength;
    }

    bool gradePacked(const std::shared_ptr<const Image> &image, const Edits &edits, const RawFrame &raw,
                     std::shared_ptr<Image> &output, std::shared_ptr<Surface> &owner,
                     const CancelCheck &cancel) {
        static_assert(sizeof(Rgb) == 3 * sizeof(float));
        const auto bytes = image->pixels.size() * sizeof(Rgb);
        if (packedSource != image || packedNoise != edits.noise || packedSharpening != edits.sharpening) {
            packedInput = nil;
            packedSource.reset();
            const bool needsDetail = has_detail_filters(edits);
            Buffer staged = needsDetail
                                ? [device newBufferWithLength:bytes options:MTLResourceStorageModeShared]
                                : [device newBufferWithBytes:image->pixels.data()
                                                      length:bytes
                                                     options:MTLResourceStorageModeShared];
            if (!staged)
                return false;
            if (needsDetail)
                preparePackedDetail(staged, *image, edits, raw, cancel);
            else
                ++counters.uploads;
            packedNoise = edits.noise;
            packedSharpening = edits.sharpening;
            packedSource = image;
            packedInput = staged;
        }
        auto target = surface(image->width, image->height);
        if (!target)
            return false;
        Buffer packedOutput = target->native.pixels;
        Parameters params{};
        params.tile[2] = params.source[0] = image->width;
        params.tile[3] = params.source[1] = image->height;
        params.source[2] = raw.metadata.value("orientation_libraw", 0);
        fill_color_parameters(params, edits, raw);
        @autoreleasepool {
            auto cmd = [queue commandBuffer];
            auto enc = [cmd computeCommandEncoder];
            metal_check(enc != nil, "Encode full-frame Metal grade");
            [enc setComputePipelineState:kernel("packed_color_main")];
            [enc setBuffer:packedInput offset:0 atIndex:10];
            [enc setBuffer:packedOutput offset:0 atIndex:7];
            [enc setBuffer:buffer(sizeof(params), &params) offset:0 atIndex:8];
            [enc dispatchThreadgroups:MTLSizeMake((image->width + 15) / 16, (image->height + 15) / 16, 1)
                threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
            [enc endEncoding];
            finish_metal(cmd);
        }
        check_cancelled(cancel);
        ++counters.color_passes;
        output = std::shared_ptr<Image>(target, &target->base.image);
        owner = std::move(target);
        return true;
    }

    // Keep reusable stages for images that fit a single working tile.
    // A multi-tile photo retains its final pyramid, with bounded transient GPU storage.
    struct Stages {
        std::shared_ptr<const Image> image;
        Buffer upload;
        Texture denoised, detailed, global;
        std::optional<Edits> edits;
        int orientation = -1;
        std::map<int, std::pair<MaskGroup, Texture>> coverage;
    } stages;

    struct Tile {
        Impl &gpu;
        QRect area;
        const RawFrame &raw;
        const CancelCheck &cancel;
        Parameters p{};
        Buffer input;
        Stages *stages;
        id<MTLCommandBuffer> batch = nil;
        unsigned passes = 0;
        id<MTLCommandBuffer> commands() {
            if (!batch)
                batch = [gpu.queue commandBuffer];
            metal_check(batch != nil, "Allocate tile command buffer");
            return batch;
        }
        id<MTLCommandBuffer> takeCommands() {
            auto cmd = batch;
            batch = nil;
            passes = 0;
            return cmd;
        }
        void finish() {
            if (batch)
                finish_metal(takeCommands());
        }
        Tile(Impl &g, const Image &src, QRect region, const RawFrame &f, const CancelCheck &stop,
             Stages *cache = nullptr)
            : gpu(g), area(region), raw(f), cancel(stop), stages(cache) {
            const bool fullSource = gpu.tileInput && gpu.tileSource.lock().get() == &src;
            p.sampling[0] = fullSource ? src.width : region.width();
            p.sampling[1] = fullSource ? region.y() * src.width + region.x() : 0;
            input = fullSource ? gpu.tileInput : (stages ? stages->upload : nil);
            if (!input) {
                input = g.buffer(size_t(region.width()) * region.height() * sizeof(Rgb));
                auto *dst = static_cast<Rgb *>(input.contents);
                for (int y = 0; y < area.height(); ++y)
                    std::memcpy(dst + size_t(y) * area.width(),
                                src.pixels.data() + size_t(area.y() + y) * src.width + area.x(),
                                size_t(area.width()) * sizeof(Rgb));
                ++gpu.counters.uploads;
                if (stages) stages->upload = input;
            }
            p.source[0] = area.width();
            p.source[1] = area.height();
            p.source[2] = f.metadata.value("orientation_libraw", 0);
            p.tile[0] = area.x();
            p.tile[1] = area.y();
            p.tile[2] = src.width;
            p.tile[3] = src.height;
        }
        Texture run(const char *name, Texture image = nil, Texture fine = nil, Texture broad = nil,
                    const MaskParameters *mask = nullptr, bool scalar = false) {
            check_cancelled(cancel);
            const bool one = std::strcmp(name, "curve_probe_main") == 0;
            const int w = one ? 1 : area.width(), h = one ? 1 : area.height();
            auto dest =
                metal_texture(gpu.device, w, h, (mask || scalar) ? MTLPixelFormatR32Float : MTLPixelFormatRGBA32Float,
                              MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
            auto cmd = commands();
            auto enc = [cmd computeCommandEncoder];
            metal_check(enc != nil, "Create Metal compute encoder");
            [enc setComputePipelineState:gpu.kernel(name)];
            [enc setBuffer:input offset:0 atIndex:0];
            [enc setBuffer:gpu.buffer(sizeof(p), &p) offset:0 atIndex:8];
            [enc setTexture:dest atIndex:(mask || scalar) ? 6 : 0];
            [enc setTexture:image ?: gpu.dummy atIndex:1];
            [enc setTexture:fine ?: gpu.dummy atIndex:2];
            [enc setTexture:broad ?: gpu.dummy atIndex:3];
            if (mask) {
                [enc setBuffer:gpu.buffer(sizeof(*mask), mask) offset:0 atIndex:9];
                [enc setTexture:gpu.dummyArray atIndex:4];
                [enc setTexture:gpu.dummyArray atIndex:5];
            }
            [enc dispatchThreadgroups:MTLSizeMake((w + 15) / 16, (h + 15) / 16, 1)
                threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
            [enc endEncoding];
            // Bound the intermediate textures retained by one submission.
            if (++passes >= 8)
                finish();
            return dest;
        }
        Texture color(const Edits &e, Texture base) {
            p.source[3] = (base != nil);
            fill_color_parameters(p, e, raw);
            return run("color_main", base);
        }
        Texture details(const Edits &e) {
            Texture base = nil;
            const auto &n = e.noise;
            const auto *last = stages && stages->edits ? &*stages->edits : nullptr;
            const bool sameNoise = last && last->noise == n;
            if (sameNoise)
                base = stages->denoised;
            else if (n.active()) {
                if (n.method == NoiseMethod::Patch && (n.luminance > 0 || n.chroma > 0 || n.coarse > 0)) {
                    const auto inv = patch_inverse_variances(gpu.patchSigma, n);
                    std::copy(inv.begin(), inv.end(), p.detail_options);
                    p.detail_options[3] = n.detail;
                    p.noise[0] = n.luminance;
                    p.noise[1] = n.chroma;
                    p.noise[2] = n.coarse;
                    base = run("patch_match_main", run("patch_guide_main"));
                    if (n.coarse > 0) {
                        for (float scale : {2.f, 4.f}) {
                            p.noise[3] = scale;
                            base = run("patch_band_main", base);
                        }
                    }
                } else {
                    auto opponent = run("opponent_main");
                    const float sigma =
                        (.02f + .4f * std::max(n.luminance, n.chroma)) * std::exp2(3 * (.5f - n.detail));
                    p.noise[0] = n.luminance;
                    p.noise[1] = n.chroma;
                    p.noise[2] = (n.method == NoiseMethod::Wavelet) ? 3 : n.radius;
                    p.noise[3] = -.5f / (sigma * sigma);
                    p.detail_options[0] = (n.method == NoiseMethod::Wavelet) ? .10f * std::exp2(4 * (.5f - n.detail)) : 0;
                    p.detail_options[1] = n.coarse;
                    p.detail_options[3] = .10f * std::exp2(4 * (.5f - n.chroma_detail));
                    base = run("noise_main", opponent);
                }
                if (n.blotches > 0) {
                    float tolerance = .14f * std::exp2(3 * (.5f - n.chroma_detail));
                    p.blotch[0] = n.blotches;
                    p.blotch[1] = 1 / (tolerance * tolerance);
                    for (int step : {1, 3, 7}) {
                        p.blotch[2] = step;
                        p.blotch[3] = 0;
                        auto a = run("blotch_main", base);
                        p.blotch[2] = 0;
                        p.blotch[3] = step;
                        base = run("blotch_main", a);
                    }
                }
                ++gpu.counters.noise_passes;
            }
            if (stages)
                stages->denoised = base;
            const auto &s = e.sharpening;
            if (sameNoise && last->sharpening == s)
                return stages->detailed;
            if (s.enabled && (s.amount != 0 || s.clarity != 0)) {
                auto blur = [&](float sigma) {
                    auto weights = detail_gaussian_kernel(sigma);
                    for (size_t i = 0; i < weights.size(); ++i)
                        p.blur_weights[i][0] = weights[i];
                    p.blur[0] = weights.size() / 2;
                    p.blur[1] = 0;
                    p.source[3] = base != nil;
                    auto horizontal = run("detail_blur_main", base);
                    p.blur[1] = 1;
                    return run("detail_blur_main", horizontal);
                };
                Texture fine = s.amount != 0 ? blur(s.radius) : nil;
                Texture broad = s.clarity != 0 ? blur(16) : nil;
                p.source[3] = base != nil;
                p.detail_options[2] = s.halo_limit;
                p.sharpening[0] = s.amount;
                p.sharpening[1] = s.radius;
                p.sharpening[2] = s.threshold;
                p.sharpening[3] = s.clarity;
                base = run("detail_combine_main", base, fine, broad);
                ++gpu.counters.sharp_passes;
            }
            if (stages)
                stages->detailed = base;
            return base;
        }
        Texture scene(const Edits &e, Texture __strong &filtered) {
            const auto *last = stages && stages->edits ? &*stages->edits : nullptr;
            if (last && last->grade == e.grade && last->vignette == e.vignette &&
                last->defringe == e.defringe && last->white_balance == e.white_balance &&
                last->noise == e.noise && last->sharpening == e.sharpening)
                return stages->global;
            if (!filtered)
                filtered = details(e);
            auto result = color(e, filtered);
            ++gpu.counters.color_passes;
            if (stages) {
                stages->global = result;
                stages->coverage.clear();
            }
            return result;
        }
        Texture coverage(const MaskGroup &group, MaskCoverageCache &cache, Texture global) {
            if (stages) {
                const auto found = stages->coverage.find(group.id);
                if (found != stages->coverage.end()) {
                    const auto &old = found->second.first;
                    if (old.whole_image == group.whole_image && old.shapes == group.shapes &&
                        old.range == group.range &&
                        old.opacity == group.opacity && old.invert == group.invert &&
                        old.ignore_global == group.ignore_global)
                        return found->second.second;
                }
            }
            const int w = area.width(), h = area.height();
            Texture geometric = nil;
            if (!group.whole_image) {
                const auto shape = cache.coverage(group, cancel,
                    std::array{area.x(), area.y(), area.x() + w, area.y() + h});
                auto [l, t, r, b] = shape->bounds;
                // A geometric mask outside this tile leaves the previous color intact.
                if (!group.invert && !group.range.luminance && !group.range.color &&
                    !area.intersects(QRect(l, t, r - l, b - t)))
                    return nil;
                std::vector<float> weights(size_t(w) * h, 0);
                const int a = std::max(l, area.x()), end = std::min(r, area.x() + w);
                if (a < end)
                    for (int y = std::max(t, area.y()); y < std::min(b, area.y() + h); ++y)
                        std::copy_n(shape->weights.data() + size_t(y - t) * (r - l) + a - l, end - a,
                                    weights.data() + size_t(y - area.y()) * w + a - area.x());
                geometric =
                    metal_texture(gpu.device, w, h, MTLPixelFormatR32Float, MTLTextureUsageShaderRead);
                [geometric replaceRegion:MTLRegionMake2D(0, 0, w, h)
                             mipmapLevel:0
                               withBytes:weights.data()
                             bytesPerRow:w * sizeof(float)];
            }
            MaskParameters m{};
            m.count[0] = !group.shapes.empty();
            m.count[2] = 1;
            m.count[3] = group.whole_image;
            m.group[0] = group.opacity;
            m.group[1] = group.invert;
            m.group[2] = group.range.luminance;
            m.group[3] = group.range.color;
            m.range[0] = group.range.low;
            m.range[1] = group.range.high;
            m.range[2] = group.range.softness;
            m.range[3] = group.range.hue;
            m.extra[0] = group.range.width;
            p.source[3] = !group.ignore_global;
            ++gpu.counters.mask_passes;
            auto result = run("mask_main", group.ignore_global ? nil : global, geometric, nil, &m);
            if (stages && (stages->coverage.contains(group.id) || stages->coverage.size() < 8))
                stages->coverage[group.id] = {group, result};
            return result;
        }
        Texture masks(const Edits &e, Texture global, MaskCoverageCache &cache, int stop = 0,
                      Texture __strong *stopCoverage = nullptr) {
            Texture current = global, clean = nil, protectedWeight = nil;
            const bool needsClean = std::any_of(e.masks.begin(), e.masks.end(), [&](auto &g) {
                return (g.enabled || g.id == stop) && g.ignore_global && !g.exclusive;
            });
            for (bool exclusive : {false, true})
                for (const auto &g : e.masks) {
                    if (g.exclusive != exclusive)
                        continue;
                    Texture source =
                        exclusive ? (g.ignore_global ? nil : global) : (g.ignore_global ? clean : current);
                    if (stop == g.id) {
                        if (stopCoverage && g.enabled && g.opacity > 0 && g.hasCoverage()) {
                            auto field = coverage(g, cache, global);
                            if (field && protectedWeight)
                                field = run("mask_exclude_main", nil, field, protectedWeight, nullptr, true);
                            *stopCoverage = field;
                        }
                        return source;
                    }
                    if (!g.enabled || g.opacity == 0 || !g.hasCoverage())
                        continue;
                    auto field = coverage(g, cache, global);
                    if (!field)
                        continue;
                    if (protectedWeight)
                        field = run("mask_exclude_main", nil, field, protectedWeight, nullptr, true);
                    if (g.protect)
                        protectedWeight = protectedWeight
                            ? run("mask_protect_main", nil, field, protectedWeight, nullptr, true)
                            : field;
                    Edits grade;
                    grade.grade = g.grade;
                    grade.white_balance = g.white_balance;
                    grade.defringe = g.defringe;
                    Texture cleanGrade = needsClean && !exclusive ? color(grade, clean) : nil;
                    Texture target = !exclusive && g.ignore_global ? cleanGrade : color(grade, source);
                    p.source[3] = 1;
                    current = run("mask_blend_main", current, target, field);
                    if (cleanGrade) {
                        p.source[3] = clean != nil;
                        clean = run("mask_blend_main", clean, cleanGrade, field);
                    }
                    ++gpu.counters.local_passes;
                }
            return current;
        }

        void packInterior(Texture image, Buffer destination, const QRect &core) {
            p.crop[0] = core.x() - area.x();
            p.crop[1] = core.y() - area.y();
            p.crop[2] = core.width();
            p.crop[3] = core.height();
            auto enc = [commands() computeCommandEncoder];
            metal_check(enc != nil, "Encode Metal tile into the shared frame");
            [enc setComputePipelineState:gpu.kernel("pack_detail_main")];
            [enc setTexture:image atIndex:1];
            [enc setBuffer:destination offset:0 atIndex:7];
            [enc setBuffer:gpu.buffer(sizeof(p), &p) offset:0 atIndex:8];
            [enc dispatchThreadgroups:MTLSizeMake((core.width() + 15) / 16, (core.height() + 15) / 16, 1)
                threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
            [enc endEncoding];
        }
    };
    // Store the halo-free interior of filtered tiles directly in the packed
    // grading buffer. An exposure change then needs just the global color pass.
    void preparePackedDetail(Buffer destination, const Image &image, const Edits &edits, const RawFrame &raw,
                             const CancelCheck &cancel) {
        const QRect bounds(0, 0, image.width, image.height);
        const int halo = halo_for(edits);
        TileWindow window;
        for (int y = 0; y < image.height; y += tile_side) {
            for (int x = 0; x < image.width; x += tile_side)
                @autoreleasepool {
                    check_cancelled(cancel);
                    const QRect core = QRect(x, y, tile_side, tile_side).intersected(bounds);
                    const auto area = core.adjusted(-halo, -halo, halo, halo).intersected(bounds);
                    Tile tile(*this, image, area, raw, cancel);
                    tile.packInterior(tile.details(edits), destination, core);
                    window.submit(tile.takeCommands());
                }
        }
        window.finish();
    }
    float pick(const Edits &e, const RawFrame &raw, int group, int channel, int x, int y,
               const CancelCheck &cancel, Rgb *rgb) {
        if (!input || x < 0 || y < 0 || x >= input->width || y >= input->height)
            throw std::invalid_argument("Pick a point inside the photograph");
        preparePatchSigma(input, e.noise, cancel);
        const int halo = halo_for(e);
        auto area = QRect(x - halo, y - halo, 2 * halo + 1, 2 * halo + 1)
                        .intersected(QRect(0, 0, input->width, input->height));
        Tile tile(*this, *input, area, raw, cancel);
        Texture details = tile.details(e), base = details;
        Edits grade = e;
        if (group) {
            auto i = std::find_if(e.masks.begin(), e.masks.end(), [&](auto &g) { return g.id == group; });
            if (i == e.masks.end())
                throw std::runtime_error("Selected mask is unavailable");
            MaskCoverageCache cache(raw, e.lens, e.ca);
            base = tile.masks(e, tile.color(e, details), cache, group);
            grade = {};
            grade.grade = i->grade;
            grade.white_balance = i->white_balance;
            grade.defringe = i->defringe;
        }
        if (!rgb)
            grade.grade = grade_before_curve(grade.grade, channel);
        fill_color_parameters(tile.p, grade, raw);
        tile.p.source[3] = base != nil;
        tile.p.output_size[2] = x - area.x();
        tile.p.output_size[3] = y - area.y();
        auto result = tile.run("curve_probe_main", base);
        tile.finish();
        MetalPixel v{};
        [result getBytes:&v bytesPerRow:sizeof(v) fromRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0];
        Rgb val{v.r, v.g, v.b};
        if (rgb)
            *rgb = val;
        return curve_input_value(val, channel);
    }
};

GpuProcessor::GpuProcessor() : impl_(std::make_unique<Impl>()) {
    metal_check(impl_->queue != nil, "Create Metal worker queue");
}
GpuProcessor::~GpuProcessor() = default;
QString GpuProcessor::adapter() const {
    return QStringLiteral("Metal · ") + QString::fromNSString(impl_->device.name);
}
Rgb GpuProcessor::sampleGlobal(const Edits &e, const RawFrame &f, int x, int y, const CancelCheck &c) {
    @autoreleasepool {
        Rgb v{};
        impl_->pick(e, f, 0, 0, x, y, c, &v);
        return v;
    }
}
float GpuProcessor::sampleCurve(const Edits &e, const RawFrame &f, int group, int ch, int x, int y,
                                const CancelCheck &c) {
    @autoreleasepool {
        return impl_->pick(e, f, group, ch, x, y, c, nullptr);
    }
}

// Sample the input of the selected curve, including earlier masks, at a
// bounded grid of output pixel centers. The full-resolution grade is untouched.
std::shared_ptr<CurvePreview> GpuProcessor::curvePreview(const Edits &e, const RawFrame &raw,
                                                          const GpuFrame &output, int group, int channel,
                                                          const CancelCheck &cancel) {
    auto &gpu = *impl_;
    const auto input = gpu.input;
    if (!input || output.levels.empty())
        throw GpuRequestError("Open a photograph for the curve preview");
    const auto size = oriented_size(output.width, output.height, output.orientation);
    const double scale = std::min(1., 1024. / std::max(size.width, size.height));
    const int w = std::max(1, qRound(size.width * scale)), h = std::max(1, qRound(size.height * scale));
    const auto result = std::make_shared<CurvePreview>();
    result->samples.resize(size_t(w) * h);
    Image photo(w, h);
    const int columns = (input->width + tile_side - 1) / tile_side;
    const int rows = (input->height + tile_side - 1) / tile_side;
    struct SampleSite { int x, y, index; };
    std::vector<std::vector<SampleSite>> sites(size_t(columns) * rows);
    const int orientation = raw.metadata.value("orientation_libraw", 0);
    const MaskSpace plane{e.lens, e.ca, {}, 0, sampling_scale(raw)};
    MaskGeometry map(raw, {e.lens, e.ca, e.geometry, orientation, sampling_scale(raw)});
    for (int y = 0; y < h; ++y) {
        check_cancelled(cancel);
        for (int x = 0; x < w; ++x) {
            const int i = y * w + x;
            const Point center{std::floor((x + .5) * size.width / w) + .5,
                               std::floor((y + .5) * size.height / h) + .5};
            const auto p = display_to_sensor(center, output.width, output.height, output.orientation);
            photo.pixels[i] = output.sample(0, size_t(p.y) * output.width + int(p.x));
            const auto q = map.into(plane, {center.x, center.y});
            if (q[0] >= 0 && q[1] >= 0 && q[0] < input->width && q[1] < input->height) {
                const int sx = int(q[0]), sy = int(q[1]);
                sites[(sy / tile_side) * columns + sx / tile_side].push_back({sx, sy, i});
            }
        }
    }
    result->photo = to_srgb(photo, nullptr, e.output_rolloff);
    Edits before;
    if (group) {
        const auto it = std::find_if(e.masks.begin(), e.masks.end(), [group](const auto &m) { return m.id == group; });
        if (it == e.masks.end())
            throw GpuRequestError("The mask set is unavailable");
        before.grade = it->grade;
        before.white_balance = it->white_balance;
        before.defringe = it->defringe;
    } else {
        before = e;
    }
    before.grade = grade_before_curve(before.grade, channel);
    auto *masks = group ? gpu.maskCoverage(raw, e) : nullptr;
    const int halo = halo_for(e);
    const QRect bounds(0, 0, input->width, input->height);
    std::vector<MetalPixel> values;
    std::vector<float> weights;
    for (int i = 0; i < columns * rows; ++i) {
        @autoreleasepool {
            check_cancelled(cancel);
            if (sites[i].empty())
                continue;
            const QRect core = QRect(i % columns * tile_side, i / columns * tile_side, tile_side, tile_side)
                                   .intersected(bounds);
            const QRect area = core.adjusted(-halo, -halo, halo, halo).intersected(bounds);
            Impl::Tile tile(gpu, *input, area, raw, cancel);
            Texture source = nil, field = nil;
            if (gpu.tiledDetail && gpu.tiledDetail->source.lock() == input && gpu.tiledDetail->halo == halo &&
                gpu.tiledDetail->noise == e.noise && gpu.tiledDetail->sharpening == e.sharpening)
                source = gpu.tiledDetail->tiles.at(i);
            if (!source)
                source = tile.details(e);
            if (masks)
                source = tile.masks(e, tile.color(e, source), *masks, group, &field);
            if (group && !field)
                continue;
            const auto color = tile.color(before, source);
            tile.finish();
            const auto region = MTLRegionMake2D(core.x() - area.x(), core.y() - area.y(), core.width(), core.height());
            values.resize(size_t(core.width()) * core.height());
            [color getBytes:values.data() bytesPerRow:sizeof(MetalPixel)*core.width() fromRegion:region mipmapLevel:0];
            if (field) {
                weights.resize(values.size());
                [field getBytes:weights.data() bytesPerRow:sizeof(float)*core.width() fromRegion:region mipmapLevel:0];
            }
            for (const auto &site : sites[i]) {
                const int j = (site.y - core.y()) * core.width() + site.x - core.x();
                const auto &rgb = values[j];
                float hueWeight = 1;
                float v = curve_input_value({rgb.r, rgb.g, rgb.b}, channel, &hueWeight);
                if (channel < 4 || channel == 4 + LumaSat)
                    v = std::log1p(std::max(0.f, v)) / std::log1p(before.grade.curves.range);
                auto &sample = result->samples[site.index];
                if (!std::isfinite(v))
                    continue;
                sample.input = std::clamp(v, 0.f, 1.f);
                sample.coverage = hueWeight * (field ? weights[j] : 1.f);
                if (channel >= 1 && channel <= 3) {
                    sample.rgb = {rgb.r, rgb.g, rgb.b};
                    for (auto &component : sample.rgb)
                        component = std::log1p(std::max(0.f, component)) / std::log1p(before.grade.curves.range);
                }
            }
        }
    }
    return result;
}

GpuPreview GpuProcessor::processStage(std::shared_ptr<const Image> input, const Edits &e, const RawFrame &raw,
                                 View view, bool fit, const CancelCheck &cancel, bool direct, bool full,
                                 int scopeId, bool validated, bool acceptHost) {
    auto &g = *impl_;
    check_cancelled(cancel);
    if (!input)
        throw std::invalid_argument("Missing Metal source image");
    if (!full && (view.width < 1 || view.height < 1))
        throw GpuRequestError("Invalid preview dimensions");
    if (!validated)
        validate_edits(e, input->width, input->height);
    const int flip = raw.metadata.value("orientation_libraw", 0), w = input->width, h = input->height;
    const bool sameSource = g.input == input && g.key && g.orientation == flip && g.scopeId == scopeId;
    const bool cached = sameSource && *g.key == e;
    const bool pixelOnly = !cached && sameSource && g.beforePixels && [&] {
        auto previous = *g.key;
        previous.pixels = e.pixels;
        return previous == e;
    }();
    GpuPreview result;
    StageClock clock(result.timings);
    if (!cached) {
        auto base = g.beforePixels;
        auto local = g.localScopes;
        int orientation = pixelOnly ? g.frame->orientation : flip;
        Impl::Stages pending;
        auto frame = std::make_shared<GpuFrame>();
        std::shared_ptr<Impl::Surface> surface;
        if (!pixelOnly) {
            g.preparePatchSigma(input, e.noise, cancel);
            auto *masks = g.maskCoverage(raw, e);
            if (masks && !validated)
                masks->validate(e.masks, cancel);
            auto selected =
                std::find_if(e.masks.begin(), e.masks.end(), [&](auto &m) { return m.id == scopeId; });
            const int dx = (w + 511) / 512, dy = (h + 511) / 512, columns = (w + dx - 1) / dx;
            std::vector<unsigned char> included;
            if (selected != e.masks.end())
                included.resize(size_t(columns) * ((h + dy - 1) / dy));
            std::shared_ptr<Image> developed;
            const int halo = halo_for(e);
            const bool resident = w <= tile_side && h <= tile_side;
            if (resident) {
                if (g.stages.image == input)
                    pending = g.stages;
                pending.image = input;
                if (pending.orientation != flip) {
                    pending.edits.reset();
                    pending.coverage.clear();
                }
                if (pending.edits && (pending.edits->lens != e.lens || pending.edits->ca != e.ca))
                    pending.coverage.clear();
                pending.orientation = flip;
            }
            std::vector<MetalPixel> pixels;
            const bool fitsBuffer = g.fitsFrameBuffer(*input);
            const bool packed = !resident && !scopeId && e.masks.empty() && fitsBuffer &&
                                g.gradePacked(input, e, raw, developed, surface, cancel);
            if (packed) {
                g.tileSource.reset();
                g.tileInput = nil;
                g.tiledDetail.reset();
            }
            if (!packed) {
                if (direct && !full && !resident && fitsBuffer && !geometry_active(e.geometry) &&
                    e.pixels.size() <= 2048)
                    surface = g.surface(w, h);
                if (surface) {
                    developed = std::shared_ptr<Image>(surface, &surface->base.image);
                } else {
                    g.surfaces.clear();
                    developed = make_frame_image(w, h);
                }
                g.packedSource.reset();
                g.packedInput = nil;
                if (!resident) g.prepareTileInput(input);
                else {
                    g.tileSource.reset();
                    g.tileInput = nil;
                    g.tiledDetail.reset();
                }
                auto *details = resident ? nullptr : g.detailTiles(input, e, flip, halo);
                TileWindow window;
                size_t tileIndex = 0;
                for (int y = 0; y < h; y += tile_side)
                    for (int x = 0; x < w; x += tile_side, ++tileIndex)
                        @autoreleasepool {
                            check_cancelled(cancel);
                            const QRect core(x, y, std::min(tile_side, w - x), std::min(tile_side, h - y));
                            const auto area =
                                core.adjusted(-halo, -halo, halo, halo).intersected(QRect(0, 0, w, h));
                            Impl::Tile tile(g, *input, area, raw, cancel, resident ? &pending : nullptr);
                            Texture filtered = details ? (*details)[tileIndex] : nil;
                            auto global = tile.scene(e, filtered);
                            auto output = masks ? tile.masks(e, global, *masks) : global;
                            Texture cov = nil;
                            if (selected != e.masks.end()) {
                                auto sel = *selected;
                                sel.enabled = true;
                                sel.opacity = 1;
                                cov = tile.coverage(sel, *masks, global);
                            }
                            if (surface)
                                tile.packInterior(output, surface->native.pixels, core);
                            window.submit(tile.takeCommands(), [&, x, y, core, area, output, cov, filtered, tileIndex] {
                                check_cancelled(cancel);
                                if (details)
                                    (*details)[tileIndex] = filtered;
                                const auto region =
                                    MTLRegionMake2D(x - area.x(), y - area.y(), core.width(), core.height());
                                const auto count = size_t(core.width()) * core.height();
                                if (!surface) {
                                    pixels.resize(count);
                                    [output getBytes:pixels.data()
                                         bytesPerRow:sizeof(MetalPixel) * core.width()
                                          fromRegion:region
                                         mipmapLevel:0];
                                    for (int iy = 0; iy < core.height(); ++iy)
                                        for (int ix = 0; ix < core.width(); ++ix) {
                                            auto &v = pixels[size_t(iy) * core.width() + ix];
                                            developed->pixels[size_t(y + iy) * w + x + ix] = {v.r, v.g, v.b};
                                        }
                                }
                                if (cov) {
                                    std::vector<float> values(count);
                                    [cov getBytes:values.data()
                                        bytesPerRow:sizeof(float) * core.width()
                                         fromRegion:region
                                        mipmapLevel:0];
                                    const int ox = flip & 1 ? (w - 1) % dx : 0,
                                              oy = flip & 2 ? (h - 1) % dy : 0;
                                    for (int py = y + (oy - y % dy + dy) % dy; py < y + core.height();
                                         py += dy)
                                        for (int px = x + (ox - x % dx + dx) % dx; px < x + core.width();
                                             px += dx)
                                            included[size_t(py / dy) * columns + px / dx] =
                                                values[size_t(py - y) * core.width() + px - x] > 0;
                                }
                            });
                        }
                window.finish();
            }
            if (surface)
                frame->native = std::shared_ptr<const NativeGpuImage>(surface, &surface->native);
            clock.mark(packed ? "Metal full-frame grade" : "Metal tiled development");
            local = included.empty()
                        ? nullptr
                        : calculate_scopes(
                              *developed, flip, cancel,
                              [&](int x, int y) { return included[size_t(y / dy) * columns + x / dx] != 0; },
                              e.output_rolloff);
            base = developed;
            if (geometry_active(e.geometry)) {
                frame->native.reset();
                surface.reset();
                base = std::make_shared<Image>(apply_geometry(*developed, e.geometry, flip, cancel));
                orientation = 0;
                ++g.counters.geometry_passes;
            }
            if (resident)
                pending.edits = e;
        } else {
            clock.mark("Development before pixel edits", true);
        }
        const bool densePixels = e.pixels.size() > 2048;
        std::vector<uint32_t> changedPixels;
        frame->orientation = orientation;
        if (densePixels) {
            // Keep dense projects bounded instead of building a large sparse table.
            frame->native.reset();
            frame->buildLevels(apply_pixel_edits(base, e, raw, orientation), cancel);
        } else {
            if (pixelOnly && !g.densePixels) {
                frame->width = base->width;
                frame->height = base->height;
                frame->levels = g.frame->levels;
                frame->native = g.frame->native;
            } else {
                GpuFrame::LevelAllocator allocate;
                if (surface) {
                    allocate = [&](size_t level, int width, int height) {
                        if (level > surface->mips.size()) {
                            if (level != surface->mips.size() + 1)
                                return make_frame_image(width, height);
                            Buffer buf = [g.device newBufferWithLength:size_t(width) * height * sizeof(Rgb)
                                                               options:MTLResourceStorageModeShared];
                            if (!buf)
                                return make_frame_image(width, height);
                            // If an earlier allocation fell back, use host levels for
                            // the remaining smaller sizes in this frame as well.
                            auto mip = std::make_unique<Impl::SharedLevel>(buf, width, height);
                            surface->mips.push_back(std::move(mip));
                            surface->native.mips.push_back(buf);
                        }
                        return std::shared_ptr<Image>(surface, &surface->mips[level - 1]->image);
                    };
                }
                frame->buildLevels(base, cancel, allocate);
            }
            std::vector<GpuFrame::Patch> changes;
            for (const auto &site : locate_pixels(e, raw, {base->width, base->height}, orientation))
                changes.push_back({uint32_t(site.y * base->width + site.x), e.pixels[site.index].rgb});
            changedPixels = frame->setPatches(std::move(changes), cancel,
                                              pixelOnly && !g.densePixels ? g.frame.get() : nullptr);
        }
        const auto &output = frame->levels.front();
        // The scope grid samples at most 512 positions per axis. A replacement
        // outside that grid has no contribution, including when undone or moved.
        auto scopes = g.scopes;
        auto touchesScopes = [&] {
            const auto size = oriented_size(output->width, output->height, orientation);
            const int dx = (size.width + 511) / 512, dy = (size.height + 511) / 512;
            for (auto index : changedPixels) {
                const auto p = sensor_to_display({index % output->width + .5, index / output->width + .5},
                                                 output->width, output->height, orientation);
                if (int(p.x) % dx == 0 && int(p.y) % dy == 0)
                    return true;
            }
            return false;
        };
        if (!pixelOnly || densePixels || g.densePixels || touchesScopes()) {
            std::function<Rgb(size_t)> sample;
            if (!frame->patches.empty())
                sample = [&](size_t i) { return frame->sample(0, i); };
            scopes = calculate_scopes(*output, orientation, cancel, {}, e.output_rolloff, sample);
        }
        check_cancelled(cancel);
        if (!pixelOnly)
            g.stages = std::move(pending);
        // A sparse edit on a 2x pixel-shift reconstruction must not pin an
        // additional multi-gigabyte image between requests.
        g.densePixels = densePixels;
        g.beforePixels =
            !densePixels || base->pixels.size() * sizeof(Rgb) <= (512ULL << 20) ? std::move(base) : nullptr;
        g.input = input;
        g.key = e;
        g.orientation = flip;
        g.scopeId = scopeId;
        g.frame = std::move(frame);
        g.scopes = std::move(scopes);
        g.localScopes = std::move(local);
    }
    const auto &f = *g.frame;
    auto size = oriented_size(f.width, f.height, f.orientation);
    if (full)
        view = {size.width, size.height, size.width * .5, size.height * .5, 1};
    else if (fit) {
        view.center_x = size.width * .5;
        view.center_y = size.height * .5;
        view.zoom = std::clamp(
            .95 * std::min(double(view.width) / size.width, double(view.height) / size.height), .005, 16.);
    }
    result.storage_size = {f.width, f.height};
    result.orientation = f.orientation;
    result.view = view;
    result.scopes = g.scopes;
    result.local_scopes = g.localScopes;
    // The native preview, picker and SAM consume the immutable patched frame
    // directly. Materialize only for callers that need a contiguous final image.
    if (f.patches.empty() || full || !direct || !acceptHost)
        result.host_image = f.materialize(0);
    if (direct && !full)
        result.frame = g.frame;
    else if (!full || !acceptHost)
        result.linear = f.renderView(view, cancel);
    ++g.counters.previews;
    result.counters = g.counters;
    clock.mark("Metal frame and scopes", cached);
    return result;
}

std::shared_ptr<const Image> GpuProcessor::correctOptics(std::shared_ptr<const Image> src,
                                                         const OpticalMap &map, const RawFrame &frame,
                                                         float strength, const CancelCheck &cancel) {
    @autoreleasepool {
        check_cancelled(cancel);
        if (!src || !std::isfinite(strength) || strength < 0 || strength > 1 || src->width != frame.width ||
            src->height != frame.height)
            throw std::invalid_argument("Invalid full-resolution optical input");
        auto &g = *impl_;
        auto cal = map.sampling_calibration(frame);
        // On enlarged sensor grids a float error in an embedded radial map can
        // cross OpenCV's 1/32-pixel phase boundary. Generate these coordinates
        // with the shared calibration code, then perform the resampling in Metal.
        if (cal.warp && cal.sampling > 1)
            cal.profile_map = true;
        const bool shading = strength > 0 && (!cal.transmission.x.empty() || cal.profile_gain);
        if (!shading && !cal.warp)
            return src;
        const int w = src->width, h = src->height;
        const int srcRows = std::clamp(int((24u << 20) / (sizeof(MetalPixel) * w)), 1, h);
        const int dstRows = std::clamp(int((8u << 20) / (sizeof(MetalPixel) * w)), 1, std::min(h, 256));
        auto input = g.buffer(size_t(srcRows) * w * sizeof(MetalPixel));
        auto prepared = g.buffer(input.length);
        auto result = g.buffer(size_t(dstRows) * w * sizeof(MetalPixel));
        auto gains = g.buffer(cal.profile_gain && shading ? input.length : sizeof(MetalPixel));
        auto coords = g.buffer(cal.profile_map ? size_t(dstRows) * w * 6 * sizeof(float) : 6 * sizeof(float));
        OpticsParameters p{};
        std::vector<std::array<float, 2>> points;
        fill_optics_parameters(p, points, cal, w, h, shading, strength);
        auto curves = g.buffer(points.size() * sizeof(points[0]), points.data());
        auto output = std::make_shared<Image>(w, h);
        std::vector<float> xy;
        std::vector<Rgb> gainRow(w);
        for (int y = 0; y < h; y += dstRows) {
            const int rows = std::min(dstRows, h - y);
            p.image[2] = y;
            p.image[3] = rows;
            if (cal.profile_map) {
                xy.resize(size_t(w) * rows * 6);
                map.coordinate_rows(y, rows, xy);
                std::memcpy(coords.contents, xy.data(), xy.size() * sizeof(float));
            }
            auto [first, end] = source_rows(cal, y, rows, h, xy);
            for (int sy = first; sy < end; sy += srcRows)
                @autoreleasepool {
                    check_cancelled(cancel);
                    const int n = std::min(srcRows, end - sy);
                    p.slab[0] = sy;
                    p.slab[1] = n;
                    p.slab[2] = sy == first;
                    p.slab[3] = sy + n == end;
                    pack_rgb(static_cast<MetalPixel *>(input.contents), src->pixels.data() + size_t(w) * sy,
                             size_t(n) * w);
                    if (cal.profile_gain && shading)
                        for (int row = 0; row < n; ++row) {
                            map.profile_gain_row(sy + row, gainRow);
                            pack_rgb(static_cast<MetalPixel *>(gains.contents) + size_t(row) * w,
                                     gainRow.data(), w);
                        }
                    auto cmd = [g.queue commandBuffer];
                    for (bool warp : {false, true}) {
                        auto enc = [cmd computeCommandEncoder];
                        metal_check(enc != nil, "Encode optical correction");
                        [enc setComputePipelineState:g.kernel(warp ? "warp" : "prepare")];
                        [enc setBuffer:input offset:0 atIndex:0];
                        [enc setBuffer:curves offset:0 atIndex:1];
                        [enc setBuffer:gains offset:0 atIndex:2];
                        [enc setBuffer:coords offset:0 atIndex:3];
                        if (warp)
                            [enc setBuffer:prepared offset:0 atIndex:4];
                        [enc setBuffer:(warp ? result : prepared) offset:0 atIndex:7];
                        [enc setBytes:&p length:sizeof(p) atIndex:8];
                        [enc dispatchThreadgroups:MTLSizeMake((w + 15) / 16, ((warp ? rows : n) + 7) / 8, 1)
                            threadsPerThreadgroup:MTLSizeMake(16, 8, 1)];
                        [enc endEncoding];
                    }
                    finish_metal(cmd);
                }
            auto *v = static_cast<const MetalPixel *>(result.contents);
            for (size_t i = 0; i < size_t(rows) * w; ++i)
                output->pixels[size_t(y) * w + i] = {v[i].r, v[i].g, v[i].b};
        }
        check_cancelled(cancel);
        validate_finite(*output);
        return output;
    }
}
}

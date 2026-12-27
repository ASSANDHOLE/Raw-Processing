// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "hdr_renderer.hpp"
#include "metal_common.hpp"
#import <AppKit/AppKit.h>
#include <QGuiApplication>
#include <QProcess>
#include <QWidget>
#include <QtCore/qfloat16.h>
#import <QuartzCore/CAMetalLayer.h>
#include <algorithm>
#include <cmath>
#include "reference_presets.hpp"

@interface RawdevMetalView : NSView
@end
@implementation RawdevMetalView
- (NSView *)hitTest:(NSPoint)point {
    return nil;
} // Qt owns all editor input.
- (BOOL)acceptsFirstResponder {
    return NO;
}
@end

namespace rawdev::gui {
namespace {
constexpr char shader[] = R"msl(
#include <metal_stdlib>
using namespace metal;
struct Display { float4 rect, crop, dimensions, background, levels; uint4 flags, patchInfo; int4 overlayOrigin; };
vertex float4 triangle(uint i [[vertex_id]]) {
    const float2 p[]={float2(-1,-1),float2(3,-1),float2(-1,3)};
    return float4(p[i],0,1);
}
float3 linear_srgb(float3 x) { return select(pow((x+.055f)/1.055f,float3(2.4f)), x/12.92f, x<=.04045f); }
float3 shoulder(float3 rgb,float peak,bool hdr) {
    if(peak<=0) return rgb;
    float knee=hdr && peak>1 ? max(1.f,.8f*peak) : .8f*peak;
    float m=max(max(rgb.r,rgb.g),rgb.b);
    if(m<=knee) return rgb;
    float span=peak-knee,excess=m-knee;
    return rgb*((knee+span*(excess/(span+excess)))/m);
}
struct Patch { uint index; packed_float3 rgb; };
float4 readPhoto(uint2 xy, constant Display &d, texture2d<float> photo,
                 device const packed_float3 *base, device const Patch *patches) {
    uint2 full=xy+uint2(d.crop.xy);
    uint index=full.y*uint(d.dimensions.x)+full.x;
    if (d.patchInfo.x && index>=d.patchInfo.y && index<=d.patchInfo.z) {
        uint lo=0, hi=d.patchInfo.x;
        while(lo<hi) {
            uint mid=(lo+hi)/2;
            if(patches[mid].index<index) lo=mid+1; else hi=mid;
        }
        if(lo<d.patchInfo.x && patches[lo].index==index) return float4(float3(patches[lo].rgb),1);
    }
    if(d.flags.z==2) return float4(float3(base[index]),1);
    return photo.read(xy);
}
fragment float4 show(float4 pos [[position]],constant Display& d [[buffer(0)]],
                     texture2d<float> photo [[texture(0)]], texture2d<float> overlay [[texture(1)]],
                     device const packed_float3 *base [[buffer(1)]], device const Patch *patches [[buffer(2)]]) {
    float3 rgb=linear_srgb(d.background.xyz)*d.levels.z;
    float2 uv=(pos.xy-d.rect.xy)/max(d.rect.zw,float2(.0001f));
    if(d.flags.z && all(uv>=0.f) && all(uv<1.f)) {
        if(d.flags.x&4) uv=uv.yx;
        if(d.flags.x&1) uv.x=1-uv.x;
        if(d.flags.x&2) uv.y=1-uv.y;
        float2 q=uv*d.dimensions.xy-d.crop.xy;
        float4 p;
        if(d.flags.y) {
            float2 xy=clamp(q-.5f,float2(0),d.crop.zw-1.f);
            uint2 lo=uint2(floor(xy)),hi=min(lo+1,uint2(d.crop.zw)-1);
            float2 f=fract(xy);
            p=mix(mix(readPhoto(lo,d,photo,base,patches),readPhoto(uint2(hi.x,lo.y),d,photo,base,patches),f.x),
                  mix(readPhoto(uint2(lo.x,hi.y),d,photo,base,patches),readPhoto(hi,d,photo,base,patches),f.x),f.y);
        } else p=readPhoto(uint2(clamp(floor(q),float2(0),d.crop.zw-1.f)),d,photo,base,patches);
        p.rgb *= d.background.w;
        bool hdr=d.levels.w>.5f;
        if(hdr) p.rgb=shoulder(p.rgb,d.levels.y,true);
        float3 v=float3(dot(p.rgb,float3(1.660491,-.587641,-.072850)),dot(p.rgb,float3(-.124550,1.132900,-.008349)),
                        dot(p.rgb,float3(-.018151,-.100579,1.118730)));
        if(!hdr) v=clamp(shoulder(v,d.levels.y,false),0.f,1.f);
        rgb=mix(rgb,v*d.levels.x,p.a);
    }
    if(d.flags.w) {
        float4 ui=overlay.read(uint2(int2(pos.xy) + d.overlayOrigin.xy));
        rgb=mix(rgb,linear_srgb(ui.rgb),ui.a);
    }
    return float4(clamp(rgb,-65504.f,65504.f),1);
}
)msl";
struct Params {
    float rect[4]{}, crop[4]{}, dims[4]{}, bg[4]{}, levels[4]{};
    unsigned flags[4]{}, patchInfo[4]{};
    int overlayOrigin[4]{};
};
}

bool native_presentation_available() {
    return QGuiApplication::platformName() == "cocoa";
}
void configure_presenter_widget(QWidget &w, bool native) {
    if (native_presentation_available()) {
        w.setAttribute(Qt::WA_DontCreateNativeAncestors);
        w.setAttribute(Qt::WA_NativeWindow);
    }
    // Cocoa schedules QWidget repaints through its backing store. The embedded
    // Metal subview presents independently above it.
    w.setAttribute(Qt::WA_PaintOnScreen, false);
    w.setAttribute(Qt::WA_NoSystemBackground, native);
}

// This snapshot is taken on the GUI thread, while the Qt native handle is valid.
DisplayInfo query_display(std::uintptr_t handle) {
    DisplayInfo info;
    auto *view = (__bridge NSView *)reinterpret_cast<void *>(handle);
    NSScreen *screen = view.window.screen;
    if (!screen)
        return info;
    const auto ident = [screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue];
    info.display_id = ident;
    info.name = QString::fromNSString(screen.localizedName);
    info.adapter = QString::fromNSString(MTLCreateSystemDefaultDevice().name);
    info.current_headroom = screen.maximumExtendedDynamicRangeColorComponentValue;
    info.reference_headroom = screen.maximumReferenceExtendedDynamicRangeColorComponentValue;
    info.available_headroom =
        std::max(1.f, float(screen.maximumPotentialExtendedDynamicRangeColorComponentValue));
    info.hdr = info.available_headroom > 1;
    info.preset_help =
        info.reference_headroom > 0 || info.name.contains("XDR", Qt::CaseInsensitive) ||
        (CGDisplayIsBuiltin(ident) && screen.maximumPotentialExtendedDynamicRangeColorComponentValue > 2);
    info.white_nits = 0;
    info.display_uuid = mac_display_uuid(ident);
    return info;
}
// The public NSScreen headroom ratio alone cannot determine absolute SDR white.
// CoreBrightness supplies an estimate on supported systems. A missing estimate
// leaves this display in explicitly relative EDR mode.
DisplayInfo mac_display_luminance(DisplayInfo info) {
    @autoreleasepool {
        read_reference_presets(info);
        if (info.display_uuid.isEmpty() || !info.hdr)
            return info;
        QProcess diag;
        diag.start("/usr/libexec/corebrightnessdiag", {"status-info"});
        if (!diag.waitForFinished(850)) {
            diag.kill();
            diag.waitForFinished(250);
            return info;
        }
        const QByteArray bytes = diag.readAllStandardOutput();
        const auto a = bytes.indexOf("<?xml"), b = bytes.indexOf("</plist>", a);
        if (a < 0 || b < a)
            return info;
        NSData *data = [NSData dataWithBytes:bytes.constData() + a length:b + 8 - a];
        NSDictionary *root = [NSPropertyListSerialization propertyListWithData:data
                                                                       options:NSPropertyListImmutable
                                                                        format:nullptr
                                                                         error:nullptr];
        if (![root isKindOfClass:NSDictionary.class])
            return info;
        NSDictionary *screen = root[@"CBDisplays"][info.display_uuid.toNSString()];
        NSDictionary *edr = screen[@"Display"][@"EDRState"];
        const float white = [edr[@"SDR"] floatValue], maxNits = [edr[@"HDRMax"] floatValue];
        const float available = [edr[@"AvailableHeadroom"] floatValue];
        if (std::isfinite(available) && available >= 1)
            info.available_headroom = std::min(info.available_headroom, available);
        if (std::isfinite(white) && white > 0 && white < 20000) {
            info.white_known = true;
            info.white_nits = white;
            const float ratio = info.current_headroom;
            info.peak_nits = white * std::max(1.f, ratio);
            info.available_peak_nits = white * std::max(info.current_headroom, info.available_headroom);
            if (maxNits > 0 && std::isfinite(maxNits)) {
                info.peak_nits = std::min(info.peak_nits, maxNits);
                info.available_peak_nits = std::min(info.available_peak_nits, maxNits);
            }
        }
        return info;
    }
}

struct HdrRenderer::Impl {
    id<MTLDevice> device = metal_device();
    id<MTLCommandQueue> queue = [device newCommandQueue];
    id<MTLRenderPipelineState> pipeline;
    RawdevMetalView *child;
    CAMetalLayer *layer;
    id<MTLTexture> target, photo, ui, dummy;
    id<MTLBuffer> packedBase, patchBuffer, dummyBuffer;
    std::shared_ptr<const Image> boundLevel;
    int patchLevel = -1;
    id<MTLCommandBuffer> last;
    std::shared_ptr<const GpuFrame> frame;
    qint64 imageKey = 0, overlayKey = 0;
    float exposureGain = 1;
    int level = -1;
    QRect crop;
    uint64_t frames = 0;
    void wait() {
        if (!last)
            return;
        [last waitUntilCompleted];
        metal_check(last.status == MTLCommandBufferStatusCompleted, "Present Metal frame", last.error);
        last = nil;
    }
    ~Impl() {
        [child removeFromSuperview];
    }
    void upload(const QImage &im, id<MTLTexture> __strong &texture, MTLPixelFormat format) {
        texture = metal_texture(device, im.width(), im.height(), format, MTLTextureUsageShaderRead);
        [texture replaceRegion:MTLRegionMake2D(0, 0, im.width(), im.height())
                   mipmapLevel:0
                     withBytes:im.constBits()
                   bytesPerRow:im.bytesPerLine()];
    }
    void visible(const QRectF &rect, QSize screen, float lod, Params &d) {
        if (!frame || frame->levels.empty() || rect.isEmpty())
            return;
        const int l = std::clamp(int(std::lround(lod)), 0, int(frame->levels.size()) - 1);
        const auto &im = *frame->levels[l];
        const int flip = frame->orientation;
        if (boundLevel != frame->levels[l]) {
            boundLevel = frame->levels[l];
            if (frame->native && l == 0)
                packedBase = frame->native->pixels;
            else if (frame->native && size_t(l) <= frame->native->mips.size())
                packedBase = frame->native->mips[l - 1];
            else
                packedBase = shared_image_buffer(device, boundLevel);
            photo = nil;
            level = -1;
        }
        if (patchLevel != l) {
            patchBuffer = nil;
            if (!frame->patches.empty() && !frame->patches[l].empty()) {
                static_assert(sizeof(GpuFrame::Patch) == 16 && offsetof(GpuFrame::Patch, rgb) == 4);
                const auto &changes = frame->patches[l];
                patchBuffer = [device newBufferWithBytes:changes.data()
                                                  length:changes.size() * sizeof(changes[0])
                                                 options:MTLResourceStorageModeShared];
                metal_check(patchBuffer != nil, "Allocate pixel replacements");
            }
            patchLevel = l;
        }
        if (patchBuffer) {
            const auto &changes = frame->patches[l];
            d.patchInfo[0] = unsigned(changes.size());
            d.patchInfo[1] = changes.front().index;
            d.patchInfo[2] = changes.back().index;
        }
        d.flags[0] = flip;
        d.dims[0] = im.width;
        d.dims[1] = im.height;
        if (packedBase) {
            d.flags[2] = 2;
            d.crop[2] = im.width;
            d.crop[3] = im.height;
            return;
        }
        auto area = rect.intersected(QRectF(QPointF(0, 0), QSizeF(screen)));
        if (area.isEmpty())
            return;
        auto coord = [&](QPointF p) {
            double x = (p.x() - rect.x()) / rect.width(), y = (p.y() - rect.y()) / rect.height();
            if (flip & 4)
                std::swap(x, y);
            return QPointF((flip & 1 ? 1 - x : x) * im.width, (flip & 2 ? 1 - y : y) * im.height);
        };
        auto needed = QRectF(coord(area.topLeft()), coord(area.bottomRight()))
                          .normalized()
                          .toAlignedRect()
                          .adjusted(-1, -1, 1, 1)
                          .intersected(QRect(0, 0, im.width, im.height));
        if (needed.isEmpty())
            return;
        if (l != level || !crop.contains(needed) || !photo) {
            // A small guard band amortizes drag updates without uploading a full 2x mosaic.
            crop = needed.adjusted(-64, -64, 64, 64).intersected(QRect(0, 0, im.width, im.height));
            photo = metal_texture(device, crop.width(), crop.height(), MTLPixelFormatRGBA32Float,
                                  MTLTextureUsageShaderRead);
            std::vector<MetalPixel> band(size_t(crop.width()) * std::min(128, crop.height()));
            for (int y = 0; y < crop.height(); y += 128) {
                int n = std::min(128, crop.height() - y);
                for (int j = 0; j < n; ++j)
                    pack_rgb(band.data() + size_t(j) * crop.width(),
                             im.pixels.data() + size_t(crop.y() + y + j) * im.width + crop.x(), crop.width());
                [photo replaceRegion:MTLRegionMake2D(0, y, crop.width(), n)
                         mipmapLevel:0
                           withBytes:band.data()
                         bytesPerRow:crop.width() * sizeof(MetalPixel)];
            }
            level = l;
        }
        d.flags[0] = flip;
        d.flags[2] = 1;
        d.dims[0] = im.width;
        d.dims[1] = im.height;
        d.crop[0] = crop.x();
        d.crop[1] = crop.y();
        d.crop[2] = crop.width();
        d.crop[3] = crop.height();
    }
};

HdrRenderer::HdrRenderer(std::uintptr_t handle) : impl_(std::make_unique<Impl>()) {
    auto &p = *impl_;
    auto *host = (__bridge NSView *)reinterpret_cast<void *>(handle);
    if (!host || !p.queue)
        throw std::runtime_error("Metal view unavailable");
    NSError *err = nil;
    auto lib = [p.device newLibraryWithSource:[NSString stringWithUTF8String:shader] options:nil error:&err];
    metal_check(lib != nil, "Compile Metal presenter", err);
    auto pd = [MTLRenderPipelineDescriptor new];
    pd.vertexFunction = [lib newFunctionWithName:@"triangle"];
    pd.fragmentFunction = [lib newFunctionWithName:@"show"];
    pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
    p.pipeline = [p.device newRenderPipelineStateWithDescriptor:pd error:&err];
    metal_check(p.pipeline != nil, "Create Metal presenter", err);
    p.child = [[RawdevMetalView alloc] initWithFrame:host.bounds];
    p.child.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    p.layer = [CAMetalLayer layer];
    p.layer.device = p.device;
    p.layer.pixelFormat = MTLPixelFormatRGBA16Float;
    p.layer.framebufferOnly = NO;
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearSRGB);
    p.layer.colorspace = cs;
    CGColorSpaceRelease(cs);
    if (@available(macOS 26.0, *))
        p.layer.toneMapMode = CAToneMapModeNever;
    p.child.layer = p.layer;
    p.child.wantsLayer = YES;
    [host addSubview:p.child];
    p.dummyBuffer = [p.device newBufferWithLength:16 options:MTLResourceStorageModeShared];
    metal_check(p.dummyBuffer != nil, "Allocate default display buffer");
    p.dummy = metal_texture(p.device, 1, 1, MTLPixelFormatRGBA32Float, MTLTextureUsageShaderRead);
}
HdrRenderer::~HdrRenderer() = default;
bool HdrRenderer::setExposureGain(float gain) {
    if (impl_->exposureGain == gain)
        return false;
    impl_->exposureGain = gain;
    return true;
}
bool HdrRenderer::setGpuFrame(std::shared_ptr<const GpuFrame> frame, unsigned) {
    auto &p = *impl_;
    if (frame != p.frame) {
        p.frame = std::move(frame);
        p.patchLevel = -1;
        p.patchBuffer = nil;
        if (!p.frame) {
            p.photo = nil;
            p.boundLevel.reset();
            p.packedBase = nil;
            p.level = -1;
        }
        p.imageKey = 0;
    }
    return true;
}
std::optional<std::array<float, 3>> HdrRenderer::trySamplePixel(const GpuFrame &f, int x, int y) {
    if (f.levels.empty() || x < 0 || y < 0 || x >= f.width || y >= f.height)
        return {};
    auto value = f.sample(0, uint32_t(y) * f.width + x);
    for (float &channel : value)
        channel *= impl_->exposureGain;
    return value;
}
bool HdrRenderer::render(const QImage &im, const QImage &overlay, const QRectF &rect, float white,
                         bool smooth, bool hdr, float uiWhite, float lod, bool present, QSize size,
                         QColor canvas, bool nonblocking, float peak, QPoint overlayOffset, PanReuse /*pan*/) {
    // The Metal fragment stage samples the resident photo directly at each new viewport origin.
    @autoreleasepool {
        auto &p = *impl_;
        if (size.isEmpty())
            size = overlay.size();
        if (size.isEmpty())
            return false;
        if (p.last && nonblocking && p.last.status < MTLCommandBufferStatusCompleted)
            return false;
        p.wait();
        if (present)
            p.layer.wantsExtendedDynamicRangeContent = hdr;
        Params d{};
        d.rect[0] = rect.x();
        d.rect[1] = rect.y();
        d.rect[2] = rect.width();
        d.rect[3] = rect.height();
        d.bg[0] = canvas.redF();
        d.bg[1] = canvas.greenF();
        d.bg[2] = canvas.blueF();
        d.bg[3] = p.exposureGain;
        d.flags[1] = smooth;
        d.levels[0] = hdr && uiWhite > 0 ? white / uiWhite : 1;
        d.levels[1] = peak;
        d.levels[2] = hdr && uiWhite > 0 ? 203.f / uiWhite : 1;
        d.levels[3] = hdr;
        if (p.frame)
            p.visible(rect, size, lod, d);
        else if (!im.isNull()) {
            if (p.imageKey != im.cacheKey() || !p.photo) {
                p.upload(im, p.photo, MTLPixelFormatRGBA32Float);
                p.imageKey = im.cacheKey();
            }
            d.flags[2] = 1;
            d.dims[0] = d.crop[2] = im.width();
            d.dims[1] = d.crop[3] = im.height();
        }
        if (!overlay.isNull()) {
            d.overlayOrigin[0] = overlayOffset.x();
            d.overlayOrigin[1] = overlayOffset.y();
            if (overlay.cacheKey() != p.overlayKey || !p.ui) {
                p.upload(overlay, p.ui, MTLPixelFormatRGBA8Unorm);
                p.overlayKey = overlay.cacheKey();
            }
            d.flags[3] = 1;
        }
        if (!p.target || p.target.width != NSUInteger(size.width()) ||
            p.target.height != NSUInteger(size.height()))
            p.target = metal_texture(p.device, size.width(), size.height(), MTLPixelFormatRGBA16Float,
                                     MTLTextureUsageRenderTarget);
        auto cmd = [p.queue commandBuffer];
        auto pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = p.target;
        pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        auto enc = [cmd renderCommandEncoderWithDescriptor:pass];
        metal_check(enc != nil, "Encode photo presentation");
        [enc setRenderPipelineState:p.pipeline];
        [enc setFragmentBytes:&d length:sizeof(d) atIndex:0];
        [enc setFragmentBuffer:p.packedBase ?: p.dummyBuffer offset:0 atIndex:1];
        [enc setFragmentBuffer:p.patchBuffer ?: p.dummyBuffer offset:0 atIndex:2];
        [enc setFragmentTexture:p.photo ?: p.dummy atIndex:0];
        [enc setFragmentTexture:p.ui ?: p.dummy atIndex:1];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
        // AppKit can report a newly ordered window as occluded until its first
        // surface is presented. Submit that frame even when another window overlaps it.
        if (present && p.child.window.isVisible && !p.child.window.isMiniaturized) {
            p.layer.drawableSize = CGSizeMake(size.width(), size.height());
            auto drawable = [p.layer nextDrawable];
            if (drawable && drawable.texture.width == p.target.width &&
                drawable.texture.height == p.target.height) {
                auto blit = [cmd blitCommandEncoder];
                [blit copyFromTexture:p.target toTexture:drawable.texture];
                [blit endEncoding];
                [cmd presentDrawable:drawable];
                ++p.frames;
            } else if (nonblocking)
                return false;
        }
        if (p.frame && p.frame->native) {
            // A replaced window frame may still be in flight on the display queue.
            auto displayed = p.frame;
            [cmd addCompletedHandler:^(id<MTLCommandBuffer>) {
              (void)displayed.get();
            }];
        }
        [cmd commit];
        p.last = cmd;
        if (!nonblocking)
            p.wait();
        return true;
    }
}
QImage HdrRenderer::readback() const {
    auto &p = *impl_;
    p.wait();
    if (!p.target)
        return {};
    QImage image(int(p.target.width), int(p.target.height), QImage::Format_RGBA16FPx4);
    [p.target getBytes:image.bits()
           bytesPerRow:image.bytesPerLine()
            fromRegion:MTLRegionMake2D(0, 0, p.target.width, p.target.height)
           mipmapLevel:0];
    return image.convertToFormat(QImage::Format_RGBA32FPx4);
}
std::optional<std::uint32_t> HdrRenderer::displayedRefresh() const {
    // CAMetalDrawable supplies presentation times, not a display refresh sequence number.
    return std::nullopt;
}
std::uint64_t HdrRenderer::frames() const {
    return impl_->frames;
}
}

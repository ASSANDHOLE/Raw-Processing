// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "frame_storage.hpp"
#include "gpu_processor.hpp"
#import <Metal/Metal.h>
#include <algorithm>
#include <cstring>

namespace rawdev::gui {
struct NativeGpuImage {
    id<MTLBuffer> pixels;
    std::vector<id<MTLBuffer>> mips;
};
inline id<MTLBuffer> shared_image_buffer(id<MTLDevice> device, std::shared_ptr<const Image> image) {
    if (image->pixels.get_allocator().resource() != &FramePages::instance())
        return nil;
    const auto bytes = FramePages::instance().extent(image->pixels.capacity() * sizeof(Rgb));
    if (bytes > device.maxBufferLength)
        return nil;
    // The command buffer can outlive the worker, presenter or published frame.
    return [device newBufferWithBytesNoCopy:const_cast<Rgb *>(image->pixels.data())
                                     length:bytes
                                    options:MTLResourceStorageModeShared
                                deallocator:^(void *, NSUInteger) {
                                  (void)image.get();
                                }];
}
inline void metal_check(bool ok, const char *stage, NSError *error = nil) {
    if (!ok)
        throw GpuRequestError(std::string(stage) +
                              (error ? ": " + std::string(error.localizedDescription.UTF8String) : ""));
}
inline id<MTLDevice> metal_device() {
    static id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    metal_check(device != nil, "A Metal device is required for photo development");
    return device;
}
inline void finish_metal(id<MTLCommandBuffer> cmd) {
    metal_check(cmd != nil, "Create Metal command buffer");
    [cmd commit];
    [cmd waitUntilCompleted];
    metal_check(cmd.status == MTLCommandBufferStatusCompleted, "Metal command failed", cmd.error);
}
inline id<MTLTexture> metal_texture(id<MTLDevice> device, int w, int h, MTLPixelFormat format,
                                    MTLTextureUsage usage, bool array = false) {
    auto d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:w height:h mipmapped:NO];
    d.storageMode = MTLStorageModeShared;
    d.usage = usage;
    if (array)
        d.textureType = MTLTextureType2DArray;
    auto t = [device newTextureWithDescriptor:d];
    metal_check(t != nil, "Allocate Metal texture");
    return t;
}
struct alignas(16) MetalPixel {
    float r, g, b, a;
};
inline void pack_rgb(MetalPixel *out, const Rgb *in, size_t n) {
    for (size_t i = 0; i < n; ++i)
        out[i] = {in[i][0], in[i][1], in[i][2], 1};
}
}

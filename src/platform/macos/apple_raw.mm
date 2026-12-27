// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "apple_raw.hpp"
#import <CoreImage/CoreImage.h>
#import <Foundation/Foundation.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace rawdev {
void decode_apple_raw(const std::filesystem::path &path, RawFrame &frame, const char *kind) {
    @autoreleasepool {
        NSURL *url = [NSURL fileURLWithFileSystemRepresentation:path.c_str() isDirectory:NO relativeToURL:nil];
        // CIRAWFilter explicitly requests RAW decoding. ImageIO and CIImage(url:)
        // can silently return a lower-resolution, tone-mapped JPEG.
        CIRAWFilter *raw = [CIRAWFilter filterWithImageURL:url];
        if (!raw)
            throw std::runtime_error(std::string(kind) + " is not supported by this version of macOS.");
        const CGSize size = raw.nativeSize;
        if (!(size.width >= 64 && size.width <= 30000 && size.height >= 64 && size.height <= 30000))
            throw std::runtime_error("Invalid native RAW dimensions");
        const int w = int(size.width), h = int(size.height);
        const auto count = pixel_count(w, h);
        // Preserve sensor coordinates. Session applies the LibRaw flip only at presentation/export.
        raw.orientation = kCGImagePropertyOrientationUp;
        raw.scaleFactor = 1;
        raw.draftModeEnabled = NO;
        raw.boostAmount = 0;
        raw.boostShadowAmount = 0;
        raw.gamutMappingEnabled = NO;
        if (raw.isLocalToneMapSupported) raw.localToneMapAmount = 0;
        if (raw.isLensCorrectionSupported) raw.lensCorrectionEnabled = NO;
        if (raw.isSharpnessSupported) raw.sharpnessAmount = 0;
        if (raw.isContrastSupported) raw.contrastAmount = 0;
        if (raw.isLuminanceNoiseReductionSupported) raw.luminanceNoiseReductionAmount = 0;
        if (raw.isColorNoiseReductionSupported) raw.colorNoiseReductionAmount = 0;
        CIImage *output = raw.outputImage;
        if (!output || !CGSizeEqualToSize(output.extent.size, size))
            throw std::runtime_error("Apple RAW did not provide the full-resolution image.");
        // Keep scene values outside [0,1]. Use a linear sRGB basis for the editor's
        // relative white-balance and optical transforms, with pixels in linear BT.2020.
        CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearITUR_2020);
        if (!space)
            throw std::runtime_error("Linear BT.2020 color space unavailable");
        CIContext *context = [CIContext contextWithOptions:@{
            kCIContextWorkingColorSpace:(__bridge id)space, kCIContextWorkingFormat:@(kCIFormatRGBAf),
            kCIContextCacheIntermediates:@NO
        }];
        CGColorSpaceRelease(space);
        if (!context)
            throw std::runtime_error("Unable to create the Apple RAW processing context");
        std::vector<float> rgba(count * 4, std::numeric_limits<float>::quiet_NaN());
        [context render:output toBitmap:rgba.data() rowBytes:size_t(w)*16 bounds:output.extent
                 format:kCIFormatRGBAf colorSpace:context.workingColorSpace];
        auto image = std::make_shared<Image>(w, h);
        for (size_t i = 0; i < count; ++i) {
            const float *p = rgba.data() + 4*i;
            if (!std::isfinite(p[3]) || p[3] < 0.99f)
                throw std::runtime_error("Apple RAW could not render the complete image.");
            image->pixels[i] = {p[0], p[1], p[2]};
        }
        validate_finite(*image);
        frame.width = w;
        frame.height = h;
        frame.layout = RawLayout::Linear;
        frame.linear = std::move(image);
        frame.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        auto &m = frame.metadata;
        m["width"] = w;
        m["height"] = h;
        m["raw_layout"] = "linear";
        m["raw_source_type"] = kind;
        m["decoder"] = "Apple Core Image RAW";
        m["apple_raw_decoder"] = raw.decoderVersion ? raw.decoderVersion.UTF8String : "";
        m["baseline_exposure_ev"] = raw.baselineExposure;
        m["white_balance_source"] = "Apple RAW as-shot, relative adjustment in linear sRGB";
        m["camera_to_linear_srgb"] = frame.camera_to_srgb;
        m["camera_profile"] = "Apple RAW to extended linear BT.2020";
        m["reference_white"] = "Apple RAW baseline exposure without boost or local tone mapping";
        m["sensor_clipping"] = "Full-color input, no sensor clipping mask";
        m["black_handling"] = "Apple RAW decoder";
    }
}
}

// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "../../rawnind.hpp"
#import <MetalPerformanceShadersGraph/MetalPerformanceShadersGraph.h>
#import <CommonCrypto/CommonDigest.h>
#include <mutex>

namespace rawdev {
namespace {
NSString *modelPath() {
    NSBundle *bundle = NSBundle.mainBundle;
    NSString *relative = @"models/rawnind-bayer-v1/model_bayer.onnx";
    for (NSURL *base in @[bundle.resourceURL, bundle.executableURL.URLByDeletingLastPathComponent]) {
        NSString *file = [base URLByAppendingPathComponent:relative].path;
        if ([NSFileManager.defaultManager fileExistsAtPath:file])
            return file;
    }
    throw std::runtime_error("Bundled RawNIND Bayer model is missing");
}

struct BayerGraph {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    id<MTLCommandQueue> queue = [device newCommandQueue];
    MPSGraph *graph = [MPSGraph new];
    MPSGraphTensor *input, *output;
    MPSGraphExecutable *executable;
    BayerGraph() {
        if (!queue) throw std::runtime_error("RawNIND requires a Metal GPU");
        NSError *error = nil;
        NSData *model = [NSData dataWithContentsOfFile:modelPath() options:NSDataReadingMappedIfSafe error:&error];
        if (!model) throw std::runtime_error(error.localizedDescription.UTF8String);
        unsigned char hash[CC_SHA256_DIGEST_LENGTH];
        CC_SHA256(model.bytes, (CC_LONG)model.length, hash);
        NSMutableString *digest = [NSMutableString string];
        for (auto v : hash) [digest appendFormat:@"%02x", static_cast<unsigned>(v)];
        if (![digest isEqualToString:@"5111f19a66a9377002e2ff4ca87de8e3303085b33e6dc11746e42ce811bf6cc1"])
            throw std::runtime_error("Bundled RawNIND Bayer weights failed verification");
        auto weight = [&](NSUInteger offset, NSUInteger length, MPSShape *shape) {
            return [graph constantWithData:[model subdataWithRange:NSMakeRange(offset, length)]
                                     shape:shape dataType:MPSDataTypeFloat32];
        };
        input = [graph placeholderWithShape:@[@1,@4,@512,@512] dataType:MPSDataTypeFloat32 name:@"RGGB"];
        auto *pool = [MPSGraphPooling2DOpDescriptor descriptorWithKernelWidth:2 kernelHeight:2
                strideInX:2 strideInY:2 paddingStyle:MPSGraphPaddingStyleTF_VALID dataLayout:MPSGraphTensorNamedDataLayoutNCHW];
        auto convolve = [&](MPSGraphTensor *src, MPSGraphTensor *w, MPSGraphTensor *b,
                            NSUInteger stride, NSUInteger pad, MPSShape *upsampledShape) {
            auto *desc = [MPSGraphConvolution2DOpDescriptor descriptorWithStrideInX:stride strideInY:stride
                dilationRateInX:1 dilationRateInY:1 groups:1 paddingLeft:pad paddingRight:pad paddingTop:pad
                paddingBottom:pad paddingStyle:MPSGraphPaddingStyleExplicit dataLayout:MPSGraphTensorNamedDataLayoutNCHW
                weightsLayout:MPSGraphTensorNamedDataLayoutOIHW];
            auto *v = upsampledShape
                ? [graph convolutionTranspose2DWithSourceTensor:src weightsTensor:w outputShape:upsampledShape descriptor:desc name:nil]
                : [graph convolution2DWithSourceTensor:src weightsTensor:w descriptor:desc name:nil];
            return [graph additionWithPrimaryTensor:v secondaryTensor:b name:nil];
        };
#include "rawnind_graph.inc"
        auto *config = [MPSGraphCompilationDescriptor new];
        config.optimizationLevel = MPSGraphOptimizationLevel0; // Keep placement on the selected GPU.
        if (@available(macOS 26.0, *))
            config.reducedPrecisionFastMath = MPSGraphReducedPrecisionFastMathNone;
        auto *type = [[MPSGraphShapedType alloc] initWithShape:input.shape dataType:MPSDataTypeFloat32];
        executable = [graph compileWithDevice:[MPSGraphDevice deviceWithMTLDevice:device]
                                        feeds:@{input:type} targetTensors:@[output] targetOperations:nil
                        compilationDescriptor:config];
        if (!executable) throw std::runtime_error("Could not compile the FP32 RawNIND graph on Metal");
    }
    void predict(std::span<float> packed, std::span<float> camera) {
        auto in = [device newBufferWithBytes:packed.data() length:packed.size_bytes() options:MTLResourceStorageModeShared];
        auto out = [device newBufferWithLength:camera.size_bytes() options:MTLResourceStorageModeShared];
        if (!in || !out) throw std::runtime_error("Cannot allocate RawNIND tile buffers");
        auto *src = [[MPSGraphTensorData alloc] initWithMTLBuffer:in shape:input.shape dataType:MPSDataTypeFloat32];
        auto *dst = [[MPSGraphTensorData alloc] initWithMTLBuffer:out shape:output.shape dataType:MPSDataTypeFloat32];
        if (![executable runWithMTLCommandQueue:queue inputsArray:@[src] resultsArray:@[dst] executionDescriptor:nil])
            throw std::runtime_error("RawNIND Metal execution failed");
        std::memcpy(camera.data(), out.contents, camera.size_bytes());
    }
};
}

void run_rawnind_tile(std::span<float> packed, std::span<float> camera) {
    if (packed.size() != 4*512*512 || camera.size() != 3*1024*1024)
        throw std::invalid_argument("Unexpected RawNIND tile shape");
    static std::mutex lock;
    std::lock_guard guard(lock);
    @autoreleasepool {
        @try {
            static BayerGraph model;
            model.predict(packed, camera);
        } @catch(NSException *failure) {
            throw std::runtime_error(std::string("RawNIND Metal inference: ") + failure.reason.UTF8String);
        }
    }
}
}

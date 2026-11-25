// pmload: MetalFX spatial scaler wrapper (see runtime/metalfx_upscale.h).
// Compiled as Objective-C++ on Apple (CMake adds -x objective-c++ -fobjc-arc).
#include "runtime/metalfx_upscale.h"

#if defined(__APPLE__) && defined(__OBJC__)
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>

#include <cstdio>
#include <cstring>

namespace nwii::runtime::metalfx {

struct Spatial::Impl {
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    id<MTLFXSpatialScaler> scaler = nil;
    id<MTLTexture> in_tex = nil;
    id<MTLTexture> out_tex = nil;
    uint32_t in_w = 0, in_h = 0, out_w = 0, out_h = 0;
};

bool available() {
    @autoreleasepool {
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        if (device == nil) {
            return false;
        }
        if (@available(macOS 13.0, *)) {
            return [MTLFXSpatialScalerDescriptor supportsDevice:device];
        }
        return false;
    }
}

Spatial::Spatial() : impl_(std::make_unique<Impl>()) {}
Spatial::~Spatial() = default;

bool Spatial::ready() const { return impl_ && impl_->scaler != nil; }

bool Spatial::configure(uint32_t in_w, uint32_t in_h, uint32_t out_w, uint32_t out_h) {
    @autoreleasepool {
        auto& m = *impl_;
        m.scaler = nil;
        m.in_tex = nil;
        m.out_tex = nil;
        if (in_w == 0 || in_h == 0 || out_w < in_w || out_h < in_h) {
            return false;
        }
        if (@available(macOS 13.0, *)) {
            if (m.device == nil) {
                m.device = MTLCreateSystemDefaultDevice();
                if (m.device == nil || ![MTLFXSpatialScalerDescriptor supportsDevice:m.device]) {
                    m.device = nil;
                    return false;
                }
                m.queue = [m.device newCommandQueue];
            }
            MTLFXSpatialScalerDescriptor* d = [MTLFXSpatialScalerDescriptor new];
            d.inputWidth = in_w;
            d.inputHeight = in_h;
            d.outputWidth = out_w;
            d.outputHeight = out_h;
            d.colorTextureFormat = MTLPixelFormatRGBA8Unorm;
            d.outputTextureFormat = MTLPixelFormatRGBA8Unorm;
            d.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual;
            m.scaler = [d newSpatialScalerWithDevice:m.device];
            if (m.scaler == nil) {
                return false;
            }
            MTLTextureDescriptor* ti = [MTLTextureDescriptor
                texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                             width:in_w height:in_h mipmapped:NO];
            ti.storageMode = MTLStorageModeShared;
            ti.usage = m.scaler.colorTextureUsage | MTLTextureUsageShaderRead;
            MTLTextureDescriptor* to = [MTLTextureDescriptor
                texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                             width:out_w height:out_h mipmapped:NO];
            to.storageMode = MTLStorageModeShared;
            to.usage = m.scaler.outputTextureUsage | MTLTextureUsageShaderRead;
            m.in_tex = [m.device newTextureWithDescriptor:ti];
            m.out_tex = [m.device newTextureWithDescriptor:to];
            if (m.in_tex == nil || m.out_tex == nil) {
                m.scaler = nil;
                return false;
            }
            m.scaler.colorTexture = m.in_tex;
            m.scaler.outputTexture = m.out_tex;
            m.in_w = in_w;
            m.in_h = in_h;
            m.out_w = out_w;
            m.out_h = out_h;
            return true;
        }
        return false;
    }
}

bool Spatial::upscale(const uint8_t* rgba_in, std::vector<uint8_t>& rgba_out) {
    @autoreleasepool {
        auto& m = *impl_;
        if (m.scaler == nil || rgba_in == nullptr) {
            return false;
        }
        [m.in_tex replaceRegion:MTLRegionMake2D(0, 0, m.in_w, m.in_h)
                    mipmapLevel:0
                      withBytes:rgba_in
                    bytesPerRow:static_cast<NSUInteger>(m.in_w) * 4];
        id<MTLCommandBuffer> cb = [m.queue commandBuffer];
        m.scaler.inputContentWidth = m.in_w;
        m.scaler.inputContentHeight = m.in_h;
        [m.scaler encodeToCommandBuffer:cb];
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.status != MTLCommandBufferStatusCompleted) {
            return false;
        }
        rgba_out.resize(static_cast<size_t>(m.out_w) * m.out_h * 4);
        [m.out_tex getBytes:rgba_out.data()
                bytesPerRow:static_cast<NSUInteger>(m.out_w) * 4
                 fromRegion:MTLRegionMake2D(0, 0, m.out_w, m.out_h)
                mipmapLevel:0];
        return true;
    }
}

}  // namespace nwii::runtime::metalfx

#else  // not Apple / not Objective-C++: the scaler is never available

namespace nwii::runtime::metalfx {
struct Spatial::Impl {};
bool available() { return false; }
Spatial::Spatial() : impl_(std::make_unique<Impl>()) {}
Spatial::~Spatial() = default;
bool Spatial::ready() const { return false; }
bool Spatial::configure(uint32_t, uint32_t, uint32_t, uint32_t) { return false; }
bool Spatial::upscale(const uint8_t*, std::vector<uint8_t>&) { return false; }
}  // namespace nwii::runtime::metalfx

#endif

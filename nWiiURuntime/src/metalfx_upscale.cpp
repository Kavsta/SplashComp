// pmload: MetalFX spatial scaler wrapper (see runtime/metalfx_upscale.h).
// Compiled as Objective-C++ on Apple (CMake adds -x objective-c++ -fobjc-arc).
#include "runtime/metalfx_upscale.h"
#include "runtime/gpu_enc.h"

#if defined(__APPLE__) && defined(__OBJC__)
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#import <CoreVideo/CoreVideo.h>

#include <chrono>
#include <cstdio>
#include <cstring>

namespace nwii::runtime::metalfx {

namespace {
// pm-mfx sharpen kernel: the formula of sharpen_channel() (metalfx_upscale.h).
// Reads the encoded values through a UNORM view, so it matches the CPU
// reference in both colour modes.
const char* const kSharpenMsl = R"MSL(
#include <metal_stdlib>
using namespace metal;
kernel void pm_sharpen(texture2d<float, access::read> src [[texture(0)]],
                       texture2d<float, access::write> dst [[texture(1)]],
                       constant float& strength [[buffer(0)]],
                       uint2 gid [[thread_position_in_grid]]) {
    const uint w = src.get_width(), h = src.get_height();
    if (gid.x >= w || gid.y >= h) return;
    const uint xl = gid.x > 0 ? gid.x - 1 : 0, xr = min(gid.x + 1, w - 1);
    const uint yu = gid.y > 0 ? gid.y - 1 : 0, yd = min(gid.y + 1, h - 1);
    const float4 c = src.read(gid);
    const float3 n = src.read(uint2(gid.x, yu)).rgb, s = src.read(uint2(gid.x, yd)).rgb;
    const float3 e = src.read(uint2(xr, gid.y)).rgb, ww = src.read(uint2(xl, gid.y)).rgb;
    const float3 mn = min(c.rgb, min(min(n, s), min(e, ww)));
    const float3 mx = max(c.rgb, max(max(n, s), max(e, ww)));
    const float3 mean = (n + s + e + ww) * 0.25f;
    const float3 gain = strength * 2.0f * (1.0f - (mx - mn));
    const float3 v = clamp(c.rgb + gain * (c.rgb - mean), mn, mx);
    dst.write(float4(v, c.a), gid);
}
)MSL";

// pm-mfx step 3 input pass: SDL_GPU colour target -> scaler input (RGBA8
// UNORM view). encode != 0: linear -> sRGB (the linear_to_srgb8 rule of
// gx2_scan_convert.h: NaN/<=0 -> 0, >=1 -> 1), alpha 1; else a plain copy.
const char* const kInputMsl = R"MSL(
#include <metal_stdlib>
using namespace metal;
kernel void pm_input(texture2d<float, access::read> src [[texture(0)]],
                     texture2d<float, access::write> dst [[texture(1)]],
                     constant uint& encode [[buffer(0)]],
                     uint2 gid [[thread_position_in_grid]]) {
    if (gid.x >= dst.get_width() || gid.y >= dst.get_height()) return;
    float4 c = src.read(gid);
    if (encode != 0) {
        float3 v = select(c.rgb, float3(0.0f), isnan(c.rgb));
        v = clamp(v, 0.0f, 1.0f);
        const float3 lo = 12.92f * v;
        const float3 hi = 1.055f * powr(max(v, 1e-30f), 1.0f / 2.4f) - 0.055f;
        v = select(hi, lo, v <= 0.0031308f);
        c = float4(v, 1.0f);
    }
    dst.write(c, gid);
}
)MSL";

double ms_since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
        .count();
}
}  // namespace

struct Spatial::Impl {
    ~Impl() {
        drain();
        release_ring();
    }
    // csperf NWIIU_UPSCALE_DEFER: the in-flight upscale (its ring slot is shown
    // next call). Anything that reuses in_tex/out_tex/the ring waits first.
    id<MTLCommandBuffer> pending = nil;
    int pending_slot = -1;
    int shown_slot = -1;
    // Returns the pending slot when it completed, else -1; clears it.
    int drain() {
        int done = -1;
        if (pending != nil) {
            [pending waitUntilCompleted];
            done = pending.status == MTLCommandBufferStatusCompleted ? pending_slot : -1;
            pending = nil;
            pending_slot = -1;
        }
        return done;
    }
    void release_ring() {
        for (uint32_t i = 0; i < kSurfaceRing; ++i) {
            ring_tex[i] = nil;
            if (ring_pb[i] != nullptr) {
                CVPixelBufferRelease(ring_pb[i]);
                ring_pb[i] = nullptr;
            }
        }
        ring_ok = false;
    }
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    id<MTLFXSpatialScaler> scaler = nil;
    id<MTLTexture> in_tex = nil;
    id<MTLTexture> out_tex = nil;
    id<MTLTexture> out_view = nil;   // UNORM view of out_tex (sharpen input)
    id<MTLTexture> sharp_tex = nil;  // sharpen output (read back instead of out_tex)
    id<MTLComputePipelineState> sharpen = nil;
    // step 3: borrowed SDL_GPU device/queue + input pass
    bool external = false;
    id<MTLTexture> in_view = nil;  // UNORM view of in_tex (input pass target)
    id<MTLComputePipelineState> input_pass = nil;
    // zero-copy ring (BGRA8 IOSurfaces wrapped by SDL renderer textures)
    CVPixelBufferRef ring_pb[kSurfaceRing] = {};
    id<MTLTexture> ring_tex[kSurfaceRing] = {};
    bool ring_ok = false;
    uint32_t ring_slot = kSurfaceRing - 1;
    Options options{};
    Timing timing{};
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

void Spatial::reset() { impl_ = std::make_unique<Impl>(); }

bool Spatial::ready() const { return impl_ && impl_->scaler != nil; }
const Timing& Spatial::last_timing() const { return impl_->timing; }

bool Spatial::configure(uint32_t in_w, uint32_t in_h, uint32_t out_w, uint32_t out_h,
                        const Options& options) {
    @autoreleasepool {
        auto& m = *impl_;
        m.drain();
        m.shown_slot = -1;
        m.scaler = nil;
        m.in_tex = nil;
        m.out_tex = nil;
        m.out_view = nil;
        m.sharp_tex = nil;
        m.in_view = nil;
        m.release_ring();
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
            const bool srgb = options.color == ColorMode::srgb;
            const MTLPixelFormat fmt = srgb ? MTLPixelFormatRGBA8Unorm_sRGB : MTLPixelFormatRGBA8Unorm;
            MTLFXSpatialScalerDescriptor* d = [MTLFXSpatialScalerDescriptor new];
            d.inputWidth = in_w;
            d.inputHeight = in_h;
            d.outputWidth = out_w;
            d.outputHeight = out_h;
            d.colorTextureFormat = fmt;
            d.outputTextureFormat = fmt;
            // The presented frame is sRGB-encoded, so perceptual is the right
            // mode. MetalFX (macOS 27, b2 probe) accepts _sRGB textures only as
            // in+out pair and only with Perceptual (Linear/HDR + sRGB = nil
            // scaler, mixed sRGB/UNORM = nil). srgb = that pairing.
            d.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual;
            m.scaler = [d newSpatialScalerWithDevice:m.device];
            if (m.scaler == nil) {
                return false;
            }
            MTLTextureDescriptor* ti = [MTLTextureDescriptor
                texture2DDescriptorWithPixelFormat:fmt width:in_w height:in_h mipmapped:NO];
            ti.storageMode = MTLStorageModeShared;
            ti.usage = m.scaler.colorTextureUsage | MTLTextureUsageShaderRead;
            if (m.external) {  // step 3 input pass writes it through a UNORM view
                ti.usage |= MTLTextureUsageShaderWrite | MTLTextureUsagePixelFormatView;
            }
            MTLTextureDescriptor* to = [MTLTextureDescriptor
                texture2DDescriptorWithPixelFormat:fmt width:out_w height:out_h mipmapped:NO];
            to.storageMode = MTLStorageModeShared;
            to.usage = m.scaler.outputTextureUsage | MTLTextureUsageShaderRead |
                       MTLTextureUsagePixelFormatView;
            m.in_tex = [m.device newTextureWithDescriptor:ti];
            m.out_tex = [m.device newTextureWithDescriptor:to];
            if (m.in_tex == nil || m.out_tex == nil) {
                m.scaler = nil;
                return false;
            }
            if (m.external) {
                m.in_view = srgb ? [m.in_tex newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Unorm]
                                 : m.in_tex;
            }
            if (options.sharpen > 0.0f) {
                if (m.sharpen == nil) {
                    NSError* err = nil;
                    id<MTLLibrary> lib =
                        [m.device newLibraryWithSource:[NSString stringWithUTF8String:kSharpenMsl]
                                               options:nil
                                                 error:&err];
                    id<MTLFunction> fn = [lib newFunctionWithName:@"pm_sharpen"];
                    m.sharpen = fn != nil ? [m.device newComputePipelineStateWithFunction:fn
                                                                                    error:&err]
                                          : nil;
                    if (m.sharpen == nil) {
                        std::fprintf(stderr, "METALFX sharpen kernel failed: %s\n",
                                     err != nil ? err.localizedDescription.UTF8String : "?");
                    }
                }
                if (m.sharpen != nil) {
                    m.out_view = srgb ? [m.out_tex newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Unorm]
                                      : m.out_tex;
                    MTLTextureDescriptor* ts = [MTLTextureDescriptor
                        texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                     width:out_w height:out_h mipmapped:NO];
                    ts.storageMode = MTLStorageModeShared;
                    ts.usage = MTLTextureUsageShaderWrite | MTLTextureUsageShaderRead;
                    m.sharp_tex = [m.device newTextureWithDescriptor:ts];
                }
            }
            if (options.surface_out) {
                // MetalFX accepts RGBA8 in -> BGRA8 out; CoreVideo has no
                // IOSurface-backed 32RGBA, so the ring is 32BGRA.
                MTLFXSpatialScalerDescriptor* db = [MTLFXSpatialScalerDescriptor new];
                db.inputWidth = in_w;
                db.inputHeight = in_h;
                db.outputWidth = out_w;
                db.outputHeight = out_h;
                db.colorTextureFormat = fmt;
                db.outputTextureFormat = srgb ? MTLPixelFormatBGRA8Unorm_sRGB : MTLPixelFormatBGRA8Unorm;
                db.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual;
                const bool sharpen_pass = m.sharp_tex != nil;
                id<MTLFXSpatialScaler> ring_scaler =
                    sharpen_pass ? m.scaler : [db newSpatialScalerWithDevice:m.device];
                NSDictionary* attrs = @{
                    (id)kCVPixelBufferIOSurfacePropertiesKey : @{},
                    (id)kCVPixelBufferMetalCompatibilityKey : @YES,
                };
                bool ok = ring_scaler != nil;
                for (uint32_t i = 0; ok && i < kSurfaceRing; ++i) {
                    ok = CVPixelBufferCreate(nullptr, out_w, out_h, kCVPixelFormatType_32BGRA,
                                             (__bridge CFDictionaryRef)attrs,
                                             &m.ring_pb[i]) == kCVReturnSuccess;
                    IOSurfaceRef surf = ok ? CVPixelBufferGetIOSurface(m.ring_pb[i]) : nullptr;
                    // the sharpen kernel writes raw encoded values: plain UNORM view
                    MTLTextureDescriptor* tr = [MTLTextureDescriptor
                        texture2DDescriptorWithPixelFormat:(sharpen_pass || !srgb)
                                                               ? MTLPixelFormatBGRA8Unorm
                                                               : MTLPixelFormatBGRA8Unorm_sRGB
                                                     width:out_w height:out_h mipmapped:NO];
                    tr.storageMode = MTLStorageModeShared;
                    tr.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite |
                               MTLTextureUsageRenderTarget;
                    m.ring_tex[i] = surf != nullptr
                                        ? [m.device newTextureWithDescriptor:tr iosurface:surf plane:0]
                                        : nil;
                    ok = m.ring_tex[i] != nil;
                }
                if (ok) {
                    if (!sharpen_pass) {
                        m.scaler = ring_scaler;  // writes the ring directly
                    }
                    m.ring_ok = true;
                } else {
                    m.release_ring();
                    std::fprintf(stderr, "METALFX zero-copy ring unavailable: copy path\n");
                }
            }
            m.scaler.colorTexture = m.in_tex;
            // ring without sharpen: the BGRA scaler gets its slot per frame
            m.scaler.outputTexture = m.ring_ok && m.sharp_tex == nil ? m.ring_tex[0] : m.out_tex;
            m.options = options;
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
        m.drain();
        if (m.scaler == nil || rgba_in == nullptr) {
            return false;
        }
        if (m.ring_ok) {  // zero-copy configured: same result via the ring
            const int slot = upscale_to_surface(rgba_in);
            return slot >= 0 && read_surface(static_cast<uint32_t>(slot), rgba_out);
        }
        auto t0 = std::chrono::steady_clock::now();
        [m.in_tex replaceRegion:MTLRegionMake2D(0, 0, m.in_w, m.in_h)
                    mipmapLevel:0
                      withBytes:rgba_in
                    bytesPerRow:static_cast<NSUInteger>(m.in_w) * 4];
        m.timing.upload_ms = ms_since(t0);
        t0 = std::chrono::steady_clock::now();
        id<MTLCommandBuffer> cb = [m.queue commandBuffer];
        // The whole input texture is content (fixed resolution, no dynamic
        // resolution): content size = texture size, content scale range 1.
        m.scaler.inputContentWidth = m.in_w;
        m.scaler.inputContentHeight = m.in_h;
        {
            nwii::runtime::gpuenc::TagScope enc_tag("mfx");  // csgpu diag tag
            [m.scaler encodeToCommandBuffer:cb];
        }
        id<MTLTexture> result = m.out_tex;
        if (m.sharp_tex != nil && m.sharpen != nil) {
            nwii::runtime::gpuenc::TagScope enc_tag("mfx-k");  // csgpu diag tag
            id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
            [ce setComputePipelineState:m.sharpen];
            [ce setTexture:m.out_view atIndex:0];
            [ce setTexture:m.sharp_tex atIndex:1];
            const float strength = m.options.sharpen;
            [ce setBytes:&strength length:sizeof(strength) atIndex:0];
            const MTLSize group = MTLSizeMake(16, 16, 1);
            const MTLSize grid = MTLSizeMake((m.out_w + 15) / 16, (m.out_h + 15) / 16, 1);
            [ce dispatchThreadgroups:grid threadsPerThreadgroup:group];
            [ce endEncoding];
            result = m.sharp_tex;
        }
        [cb commit];
        [cb waitUntilCompleted];
        m.timing.gpu_ms = ms_since(t0);
        if (cb.status != MTLCommandBufferStatusCompleted) {
            return false;
        }
        t0 = std::chrono::steady_clock::now();
        rgba_out.resize(static_cast<size_t>(m.out_w) * m.out_h * 4);
        [result getBytes:rgba_out.data()
             bytesPerRow:static_cast<NSUInteger>(m.out_w) * 4
              fromRegion:MTLRegionMake2D(0, 0, m.out_w, m.out_h)
             mipmapLevel:0];
        m.timing.readback_ms = ms_since(t0);
        return true;
    }
}

bool Spatial::surface_mode() const { return impl_ && impl_->ring_ok; }

void* Spatial::surface(uint32_t i) const {
    return impl_ && impl_->ring_ok && i < kSurfaceRing ? impl_->ring_pb[i] : nullptr;
}

int Spatial::upscale_to_surface(const uint8_t* rgba_in) {
    @autoreleasepool {
        auto& m = *impl_;
        if (m.scaler == nil || !m.ring_ok || rgba_in == nullptr) {
            return -1;
        }
        // defer: the previous upscale must be done before in_tex/out_tex are reused
        const auto tw = std::chrono::steady_clock::now();
        int shown = m.drain();
        const double wait_ms = ms_since(tw);
        const uint32_t slot = next_surface(m.ring_slot);
        auto t0 = std::chrono::steady_clock::now();
        [m.in_tex replaceRegion:MTLRegionMake2D(0, 0, m.in_w, m.in_h)
                    mipmapLevel:0
                      withBytes:rgba_in
                    bytesPerRow:static_cast<NSUInteger>(m.in_w) * 4];
        m.timing.upload_ms = ms_since(t0);
        t0 = std::chrono::steady_clock::now();
        id<MTLCommandBuffer> cb = [m.queue commandBuffer];
        m.scaler.inputContentWidth = m.in_w;
        m.scaler.inputContentHeight = m.in_h;
        const bool sharpen_pass = m.sharp_tex != nil && m.sharpen != nil;
        if (!sharpen_pass) {
            m.scaler.outputTexture = m.ring_tex[slot];
        }
        {
            nwii::runtime::gpuenc::TagScope enc_tag("mfx");  // csgpu diag tag
            [m.scaler encodeToCommandBuffer:cb];
        }
        if (sharpen_pass) {
            nwii::runtime::gpuenc::TagScope enc_tag("mfx-k");  // csgpu diag tag
            id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
            [ce setComputePipelineState:m.sharpen];
            [ce setTexture:m.out_view atIndex:0];
            [ce setTexture:m.ring_tex[slot] atIndex:1];
            const float strength = m.options.sharpen;
            [ce setBytes:&strength length:sizeof(strength) atIndex:0];
            [ce dispatchThreadgroups:MTLSizeMake((m.out_w + 15) / 16, (m.out_h + 15) / 16, 1)
               threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
            [ce endEncoding];
        }
        [cb commit];
        if (m.options.defer) {
            if (shown < 0) shown = m.shown_slot;  // first deferred frame: repeat once
            if (shown >= 0) {
                m.pending = cb;
                m.pending_slot = static_cast<int>(slot);
                m.timing.gpu_ms = wait_ms + ms_since(t0);  // encode/commit + last frame's wait
                m.timing.readback_ms = 0.0;
                m.ring_slot = slot;
                m.shown_slot = shown;
                return shown;
            }
        }
        // The SDL renderer samples the IOSurface on its own queue next: the
        // write must be complete (same wait as the copy path, minus readback).
        [cb waitUntilCompleted];
        m.timing.gpu_ms = ms_since(t0);
        m.timing.readback_ms = 0.0;
        if (cb.status != MTLCommandBufferStatusCompleted) {
            return -1;
        }
        m.ring_slot = slot;
        m.shown_slot = static_cast<int>(slot);
        return static_cast<int>(slot);
    }
}

bool Spatial::read_surface(uint32_t i, std::vector<uint8_t>& rgba_out) const {
    const auto& m = *impl_;
    if (!m.ring_ok || i >= kSurfaceRing || m.ring_pb[i] == nullptr) {
        return false;
    }
    CVPixelBufferRef pb = m.ring_pb[i];
    if (CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) {
        return false;
    }
    const auto* base = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddress(pb));
    const size_t bpr = CVPixelBufferGetBytesPerRow(pb);
    rgba_out.resize(static_cast<size_t>(m.out_w) * m.out_h * 4);
    for (uint32_t y = 0; y < m.out_h; ++y) {
        const uint8_t* src = base + y * bpr;
        uint8_t* dst = &rgba_out[static_cast<size_t>(y) * m.out_w * 4];
        for (uint32_t x = 0; x < m.out_w; ++x) {  // BGRA -> RGBA
            dst[x * 4 + 0] = src[x * 4 + 2];
            dst[x * 4 + 1] = src[x * 4 + 1];
            dst[x * 4 + 2] = src[x * 4 + 0];
            dst[x * 4 + 3] = src[x * 4 + 3];
        }
    }
    CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
    return true;
}

bool Spatial::use_device(void* mtl_device, void* mtl_queue) {
    auto& m = *impl_;
    if (mtl_device == nullptr || mtl_queue == nullptr) {
        return false;
    }
    id<MTLDevice> dev = (__bridge id<MTLDevice>)mtl_device;
    if (m.device != nil && m.device != dev) {
        return false;  // textures of another device already exist
    }
    if (@available(macOS 13.0, *)) {
        if (![MTLFXSpatialScalerDescriptor supportsDevice:dev]) {
            return false;
        }
    } else {
        return false;
    }
    m.device = dev;
    m.queue = (__bridge id<MTLCommandQueue>)mtl_queue;
    m.external = true;
    return true;
}

bool Spatial::shared_device() const { return impl_ && impl_->external; }

bool Spatial::use_default_device_for_test() {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> q = dev != nil ? [dev newCommandQueue] : nil;
        // the Impl keeps strong references after use_device()
        return q != nil && use_device((__bridge void*)dev, (__bridge void*)q);
    }
}

int Spatial::upscale_texture_to_surface(void* mtl_src_texture, bool srgb_encode) {
    @autoreleasepool {
        auto& m = *impl_;
        // cspresent: with Options::defer the previous frame's command buffer
        // has had a whole frame to finish (normally done: no real wait); its
        // slot is what this call presents.
        const auto tw = std::chrono::steady_clock::now();
        int shown = m.drain();
        const double wait_ms = ms_since(tw);
        if (m.scaler == nil || !m.ring_ok || !m.external || m.in_view == nil ||
            mtl_src_texture == nullptr) {
            return -1;
        }
        id<MTLTexture> src = (__bridge id<MTLTexture>)mtl_src_texture;
        if (src.device != m.device || src.width < m.in_w || src.height < m.in_h ||
            (src.usage & MTLTextureUsageShaderRead) == 0) {
            return -1;
        }
        if (m.input_pass == nil) {
            NSError* err = nil;
            id<MTLLibrary> lib =
                [m.device newLibraryWithSource:[NSString stringWithUTF8String:kInputMsl]
                                       options:nil
                                         error:&err];
            id<MTLFunction> fn = [lib newFunctionWithName:@"pm_input"];
            m.input_pass =
                fn != nil ? [m.device newComputePipelineStateWithFunction:fn error:&err] : nil;
            if (m.input_pass == nil) {
                std::fprintf(stderr, "METALFX input pass kernel failed: %s\n",
                             err != nil ? err.localizedDescription.UTF8String : "?");
                return -1;
            }
        }
        const uint32_t slot = next_surface(m.ring_slot);
        const auto t0 = std::chrono::steady_clock::now();
        id<MTLCommandBuffer> cb = [m.queue commandBuffer];
        {
            nwii::runtime::gpuenc::TagScope enc_tag("mfx-k");  // csgpu diag tag
            id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
            [ce setComputePipelineState:m.input_pass];
            [ce setTexture:src atIndex:0];
            [ce setTexture:m.in_view atIndex:1];
            const uint32_t encode = srgb_encode ? 1u : 0u;
            [ce setBytes:&encode length:sizeof(encode) atIndex:0];
            [ce dispatchThreadgroups:MTLSizeMake((m.in_w + 15) / 16, (m.in_h + 15) / 16, 1)
               threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
            [ce endEncoding];
        }
        m.scaler.inputContentWidth = m.in_w;
        m.scaler.inputContentHeight = m.in_h;
        const bool sharpen_pass = m.sharp_tex != nil && m.sharpen != nil;
        if (!sharpen_pass) {
            m.scaler.outputTexture = m.ring_tex[slot];
        }
        {
            nwii::runtime::gpuenc::TagScope enc_tag("mfx");  // csgpu diag tag
            [m.scaler encodeToCommandBuffer:cb];
        }
        if (sharpen_pass) {
            nwii::runtime::gpuenc::TagScope enc_tag("mfx-k");  // csgpu diag tag
            id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
            [ce setComputePipelineState:m.sharpen];
            [ce setTexture:m.out_view atIndex:0];
            [ce setTexture:m.ring_tex[slot] atIndex:1];
            const float strength = m.options.sharpen;
            [ce setBytes:&strength length:sizeof(strength) atIndex:0];
            [ce dispatchThreadgroups:MTLSizeMake((m.out_w + 15) / 16, (m.out_h + 15) / 16, 1)
               threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
            [ce endEncoding];
        }
        [cb commit];
        m.timing.upload_ms = 0.0;
        m.timing.readback_ms = 0.0;
        // cspresent NWIIU_UPSCALE_DEFER with GPU input: nothing waits here.
        // The command buffer sits on SDL_GPU's queue behind the frame's draws
        // (Metal orders it after them and tracks the hazards on src/in_tex),
        // so the main thread never waits for the frame's GPU work. The slot
        // written now is shown by the next call; the ring (3) keeps it apart
        // from the slot the SDL renderer samples meanwhile.
        if (m.options.defer) {
            if (shown < 0) shown = m.shown_slot;  // first deferred frame: repeat once
            if (shown >= 0) {
                m.pending = cb;
                m.pending_slot = static_cast<int>(slot);
                m.timing.gpu_ms = wait_ms + ms_since(t0);
                m.ring_slot = slot;
                m.shown_slot = shown;
                return shown;
            }
        }
        // Same queue as SDL_GPU: runs after the submitted frame; the SDL
        // renderer samples the IOSurface next, so wait for completion (this
        // waits for the whole frame's GPU work, not only the scaler).
        [cb waitUntilCompleted];
        m.timing.gpu_ms = ms_since(t0);
        if (cb.status != MTLCommandBufferStatusCompleted) {
            return -1;
        }
        m.ring_slot = slot;
        m.shown_slot = static_cast<int>(slot);
        return static_cast<int>(slot);
    }
}

void* Spatial::make_test_texture(uint32_t w, uint32_t h, int format, const uint8_t* raw) const {
    const auto& m = *impl_;
    if (m.device == nil || raw == nullptr) {
        return nullptr;
    }
    MTLTextureDescriptor* d = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:format == 1 ? MTLPixelFormatRG11B10Float
                                                       : MTLPixelFormatRGBA8Unorm
                                     width:w height:h mipmapped:NO];
    d.storageMode = MTLStorageModeShared;
    d.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
    id<MTLTexture> t = [m.device newTextureWithDescriptor:d];
    if (t == nil) {
        return nullptr;
    }
    [t replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:raw
         bytesPerRow:static_cast<NSUInteger>(w) * 4];
    return (__bridge_retained void*)t;
}

void Spatial::release_test_texture(void* texture) {
    if (texture != nullptr) {
        id<MTLTexture> t = (__bridge_transfer id<MTLTexture>)texture;
        t = nil;
    }
}

}  // namespace nwii::runtime::metalfx

#else  // not Apple / not Objective-C++: the scaler is never available

namespace nwii::runtime::metalfx {
struct Spatial::Impl {};
bool available() { return false; }
Spatial::Spatial() : impl_(std::make_unique<Impl>()) {}
Spatial::~Spatial() = default;

void Spatial::reset() { impl_ = std::make_unique<Impl>(); }
bool Spatial::ready() const { return false; }
bool Spatial::configure(uint32_t, uint32_t, uint32_t, uint32_t, const Options&) { return false; }
const Timing& Spatial::last_timing() const {
    static const Timing none{};
    return none;
}
bool Spatial::surface_mode() const { return false; }
int Spatial::upscale_to_surface(const uint8_t*) { return -1; }
void* Spatial::surface(uint32_t) const { return nullptr; }
bool Spatial::read_surface(uint32_t, std::vector<uint8_t>&) const { return false; }
bool Spatial::use_device(void*, void*) { return false; }
bool Spatial::shared_device() const { return false; }
bool Spatial::use_default_device_for_test() { return false; }
int Spatial::upscale_texture_to_surface(void*, bool) { return -1; }
void* Spatial::make_test_texture(uint32_t, uint32_t, int, const uint8_t*) const { return nullptr; }
void Spatial::release_test_texture(void*) {}
bool Spatial::upscale(const uint8_t*, std::vector<uint8_t>&) { return false; }
}  // namespace nwii::runtime::metalfx

#endif

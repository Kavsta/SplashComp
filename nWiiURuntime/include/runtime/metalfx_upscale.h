#pragma once

// pmload NWIIU_UPSCALE=metalfx: MetalFX spatial upscale of the presented TV
// frame (RGBA8, sRGB-encoded) from the guest size to N x, as the alternative
// to rendering the scene at N x (NWIIU_RES_SCALE). Self-contained: the scaler
// runs on its own Metal device with shared textures (CPU rgba in, CPU rgba
// out), so it needs no access to SDL_GPU's native handles. The renderer already
// reads the TV frame back to the CPU every swap, so the extra cost is one
// upload + the scaler + one readback of the N x frame.
//
//   NWIIU_UPSCALE=metalfx            on (default off; anything else = off)
//   NWIIU_UPSCALE_SCALE=2            output = scale x input (2..4, default 2)
//   NWIIU_UPSCALE_LOD_BIAS=auto|1|<f> pm-mfx: extra sampler LOD bias while the
//                                    MetalFX present is on; auto/1 = log2(render/
//                                    output) = -1 at 2x, <f> = that value (-4..4),
//                                    unset/0 = none. Mipmapped samplers only.
//   NWIIU_UPSCALE_COLOR=perceptual   pm-mfx: scaler colour mode for the sRGB-encoded
//                                    frame. perceptual (default) = UNORM textures,
//                                    MTLFXSpatialScalerColorProcessingModePerceptual;
//                                    srgb = _sRGB in+out textures (hardware decode),
//                                    still Perceptual: MetalFX rejects Linear/HDR with
//                                    _sRGB formats and mixed sRGB/UNORM pairs.
//   NWIIU_UPSCALE_SHARPEN=0..1       pm-mfx: our contrast-adaptive sharpen after the
//                                    scaler (same command buffer); 0/unset = off.
//   NWIIU_UPSCALE_STATS=1            pm-mfx: METALFX-STATS line every 300 frames
//                                    (upload / GPU / readback ms averages).
//   NWIIU_UPSCALE_ZEROCOPY=1         pm-mfx: the scaler writes straight into a ring of
//                                    IOSurface-backed CVPixelBuffers (BGRA8) that the
//                                    SDL Metal renderer textures wrap
//                                    (SDL_PROP_TEXTURE_CREATE_METAL_PIXELBUFFER_POINTER):
//                                    no N x readback and no N x SDL_UpdateTexture.
//                                    Failure at configure = today's copy path.
//   NWIIU_UPSCALE_DEFER=1            csperf (with ZEROCOPY=1): do not wait for the scaler
//                                    on the main thread. Each frame commits its upscale
//                                    and presents the PREVIOUS ring slot, whose command
//                                    buffer has had a whole frame to finish (waited on,
//                                    normally already complete). Costs one frame of
//                                    present latency; the first frame repeats once.
//   NWIIU_UPSCALE_GPU_INPUT=1        pm-mfx step 3 (with ZEROCOPY=1, Metal backend and
//                                    the vendored tools/sdl-patched SDL): the scaler
//                                    shares SDL_GPU's MTLDevice/queue and reads the
//                                    TV colour target itself, so the 1x GPU->CPU
//                                    readback, CPU sRGB encode and upload go away.
//                                    Stock SDL / Vulkan / unsupported scan transfer =
//                                    the ZEROCOPY path above.
//                                    cspresent: with DEFER=1 the GPU-input upscale is
//                                    committed behind the frame's draws on the shared
//                                    queue and the previous slot is presented, so the
//                                    main thread never waits for the frame's GPU work
//                                    (one frame of present latency, one fewer than the
//                                    SCAN_ASYNC readback + DEFER path). Without DEFER
//                                    it waits for the whole frame's GPU work each swap.
//
// Implementation: src/metalfx_upscale.cpp (Objective-C++ on Apple, a stub that
// reports unavailable elsewhere). Pure parse helpers below are unit tested.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <vector>

namespace nwii::runtime::metalfx {

inline bool parse_enabled(const char* text) {
    return text != nullptr && std::string_view(text) == "metalfx";
}

inline uint32_t parse_scale(const char* text) {
    if (text == nullptr || text[0] < '2' || text[0] > '4' || text[1] != '\0') {
        return 2;
    }
    return static_cast<uint32_t>(text[0] - '0');
}

// NWIIU_UPSCALE_LOD_BIAS for an upscale factor `scale` (see above).
inline float parse_lod_bias(const char* text, uint32_t scale) {
    if (text == nullptr || text[0] == '\0') {
        return 0.0f;
    }
    const std::string_view t(text);
    if (t == "auto" || t == "1") {
        return scale > 1 ? -std::log2(static_cast<float>(scale)) : 0.0f;
    }
    char* end = nullptr;
    const float v = std::strtof(text, &end);
    if (end == text || *end != '\0' || !std::isfinite(v)) {
        return 0.0f;
    }
    return std::clamp(v, -4.0f, 4.0f);
}

// Adds the upscale bias to a sampler's LOD bias; samplers without a mip chain
// (mip_filter 0) are left alone, the total stays in the GX2 range.
inline float biased_lod(float lod_bias, float extra, uint8_t mip_filter) {
    if (mip_filter == 0 || extra == 0.0f) {
        return lod_bias;
    }
    return std::clamp(lod_bias + extra, -32.0f, 31.98f);
}

enum class ColorMode : uint8_t { perceptual, srgb };
inline ColorMode parse_color_mode(const char* text) {
    return text != nullptr && std::string_view(text) == "srgb" ? ColorMode::srgb
                                                               : ColorMode::perceptual;
}

// NWIIU_UPSCALE_SHARPEN: 0..1, anything unparsable / unset = 0 (off).
inline float parse_sharpen(const char* text) {
    if (text == nullptr || text[0] == '\0') {
        return 0.0f;
    }
    char* end = nullptr;
    const float v = std::strtof(text, &end);
    if (end == text || *end != '\0' || !std::isfinite(v)) {
        return 0.0f;
    }
    return std::clamp(v, 0.0f, 1.0f);
}

// pm-mfx contrast-adaptive sharpen, one channel (values 0..1). Own design:
// unsharp mask against the 4-neighbour mean, gain falling off with the local
// range (hard edges are already crisp after the scaler, flat/soft detail gets
// the most), result clamped to the neighbourhood min/max so it cannot ring
// or halo. The Metal kernel in metalfx_upscale.cpp computes the same formula.
inline float sharpen_channel(float c, float n, float s, float e, float w,
                             float strength) {
    const float mn = std::min({c, n, s, e, w});
    const float mx = std::max({c, n, s, e, w});
    const float mean = (n + s + e + w) * 0.25f;
    const float gain = strength * 2.0f * (1.0f - (mx - mn));
    return std::clamp(c + gain * (c - mean), mn, mx);
}

// CPU reference of the sharpen pass over an RGBA8 image (alpha copied, edge
// texels clamp to the border). Used by the unit test against the GPU kernel.
inline std::vector<uint8_t> sharpen_rgba8_reference(const uint8_t* rgba, uint32_t w,
                                                    uint32_t h, float strength) {
    std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4);
    auto at = [&](int x, int y, int ch) {
        x = std::clamp(x, 0, static_cast<int>(w) - 1);
        y = std::clamp(y, 0, static_cast<int>(h) - 1);
        return rgba[(static_cast<size_t>(y) * w + x) * 4 + ch] / 255.0f;
    };
    for (int y = 0; y < static_cast<int>(h); ++y) {
        for (int x = 0; x < static_cast<int>(w); ++x) {
            uint8_t* o = &out[(static_cast<size_t>(y) * w + x) * 4];
            for (int ch = 0; ch < 3; ++ch) {
                const float v = sharpen_channel(at(x, y, ch), at(x, y - 1, ch),
                                                at(x, y + 1, ch), at(x + 1, y, ch),
                                                at(x - 1, y, ch), strength);
                o[ch] = static_cast<uint8_t>(std::lround(v * 255.0f));
            }
            o[3] = rgba[(static_cast<size_t>(y) * w + x) * 4 + 3];
        }
    }
    return out;
}

struct Options {
    ColorMode color{ColorMode::perceptual};
    float sharpen{};       // 0 = no sharpen pass
    bool surface_out{};    // zero-copy: output into the IOSurface ring
    bool defer{};          // ring only: present the previous slot, no same-frame wait
};

inline bool parse_zerocopy(const char* text) {
    return text != nullptr && text[0] == '1' && text[1] == '\0';
}
inline bool parse_defer(const char* text) { return parse_zerocopy(text); }

// pm-mfx step 3: the GPU-input path runs only when every precondition holds
// (gate on, zero-copy ring live, scaler on the SDL_GPU device, a real upscale,
// and a scan transfer the input pass implements: none or linear->sRGB encode).
// Anything else keeps the readback paths.
inline bool gpu_input_eligible(bool gate, bool zero_copy_on, bool shared_device, uint32_t up,
                               bool transfer_supported) {
    return gate && zero_copy_on && shared_device && up > 1 && transfer_supported;
}

// Zero-copy ring size: the slot written this frame is never one the renderer
// may still sample (it presented the previous slot).
constexpr uint32_t kSurfaceRing = 3;
inline uint32_t next_surface(uint32_t current) { return (current + 1) % kSurfaceRing; }

// Per-call timings of the last upscale() (milliseconds).
struct Timing {
    double upload_ms{}, gpu_ms{}, readback_ms{};
};

// True when the MetalFX framework and a device that supports the spatial
// scaler are present.
bool available();

class Spatial {
public:
    Spatial();
    ~Spatial();
    Spatial(const Spatial&) = delete;
    Spatial& operator=(const Spatial&) = delete;

    // (Re)creates the scaler for in_w x in_h -> out_w x out_h; false when
    // unavailable or the descriptor is rejected (then upscale() is a no-op).
    bool configure(uint32_t in_w, uint32_t in_h, uint32_t out_w, uint32_t out_h,
                   const Options& options = {});
    bool ready() const;
    void reset();
    // rgba_in: in_w*in_h*4 bytes; fills rgba_out (out_w*out_h*4). False on
    // any failure (caller falls back to presenting the unscaled frame).
    bool upscale(const uint8_t* rgba_in, std::vector<uint8_t>& rgba_out);
    const Timing& last_timing() const;

    // Zero-copy (Options::surface_out): true when configure() built the ring.
    bool surface_mode() const;
    // Uploads rgba_in, scales into the next ring slot and waits for the GPU;
    // returns that slot (0..kSurfaceRing-1) or -1 on failure. With
    // Options::defer: commits without waiting and returns the slot of the
    // previous call (completed; the very first call waits and returns its own).
    int upscale_to_surface(const uint8_t* rgba_in);
    // CVPixelBufferRef of ring slot i (owned by this object; nullptr if none).
    void* surface(uint32_t i) const;
    // CPU copy (RGBA8, out_w*out_h*4) of ring slot i, for frame dumps.
    bool read_surface(uint32_t i, std::vector<uint8_t>& rgba_out) const;

    // pm-mfx step 3, NWIIU_UPSCALE_GPU_INPUT=1 (needs tools/sdl-patched):
    // borrow the SDL_GPU MTLDevice + MTLCommandQueue (call before configure();
    // false on nil or when another device is already in use). The scaler then
    // reads the SDL_GPU texture directly: no 1x readback, no CPU encode, no upload.
    bool use_device(void* mtl_device, void* mtl_queue);
    bool shared_device() const;
    // src: id<MTLTexture> of the shared device, at least in_w x in_h, any
    // float-readable colour format. A compute pass copies it into the scaler
    // input (srgb_encode: linear -> sRGB with alpha 1, the CPU
    // encode_raw_to_srgb_rgba8 rule; else values and alpha as they are). The
    // command buffer goes on the shared queue after the SDL_GPU work that
    // rendered src, so no extra sync; waits for completion like
    // upscale_to_surface() (with Options::defer: no wait, returns the previous
    // call's slot, the first call waits and returns its own). Returns the ring
    // slot or -1.
    int upscale_texture_to_surface(void* mtl_src_texture, bool srgb_encode);
    // Test helper (synthetic data): a shared-storage texture on the scaler's
    // device; format 0 = RGBA8Unorm, 1 = RG11B10Float. Raw 4-byte texels.
    // Returns a retained id<MTLTexture> (release with release_test_texture).
    void* make_test_texture(uint32_t w, uint32_t h, int format, const uint8_t* raw) const;
    static void release_test_texture(void* texture);
    // Test helper: the system default device + a new queue as the "shared"
    // device (what use_device() gets from the patched SDL at runtime).
    bool use_default_device_for_test();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace nwii::runtime::metalfx

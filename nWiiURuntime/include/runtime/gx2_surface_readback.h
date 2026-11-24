#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>
#include <vector>

#include "runtime/gx2_surface_cache.h"

namespace nwii::runtime {

// ---- step 3: lazy readback -------------------------------------------------

enum class ReadbackPolicy : uint8_t {
    never,       // default (Cemu): RAM is never written back by the renderer
    invalidate,  // CPU-read invalidates over a gpu_valid surface
    always,      // every CPU/GPU invalidate over a gpu_valid surface
};

// NWIIU_RT_READBACK: unset / "never" / "0" -> never.
constexpr ReadbackPolicy parse_readback_policy(const char* value) {
    if (value == nullptr) {
        return ReadbackPolicy::never;
    }
    const std::string_view text(value);
    if (text == "invalidate") {
        return ReadbackPolicy::invalidate;
    }
    if (text == "always") {
        return ReadbackPolicy::always;
    }
    return ReadbackPolicy::never;
}

// GX2InvalidateMode bits (WUT gx2/enum.h).
constexpr uint32_t kInvalidateTexture = 0x02;
constexpr uint32_t kInvalidateColorBuffer = 0x10;
constexpr uint32_t kInvalidateDepthBuffer = 0x20;
constexpr uint32_t kInvalidateCpu = 0x40;

constexpr bool invalidate_signals_readback(ReadbackPolicy policy,
                                           uint32_t mode) {
    switch (policy) {
    case ReadbackPolicy::never: return false;
    case ReadbackPolicy::always:
        return (mode & (kInvalidateColorBuffer | kInvalidateDepthBuffer |
                        kInvalidateTexture)) != 0;
    case ReadbackPolicy::invalidate:
        return (mode & kInvalidateCpu) != 0 &&
               (mode & (kInvalidateColorBuffer | kInvalidateDepthBuffer |
                        kInvalidateTexture)) != 0;
    }
    return false;
}

// Keys to download for one GX2Invalidate(mode, buffer, size). size 0xFFFFFFFF
// is the full-range sentinel; size 0 carries no usable range. Only gpu_valid
// surfaces whose guest RAM is stale (!guest_valid) qualify, so a surface is
// read back once per rendering, not once per invalidate.
inline std::vector<Gx2RtKey> readback_set(const SurfaceCache& cache,
                                          ReadbackPolicy policy,
                                          uint32_t mode, uint32_t buffer,
                                          uint32_t size) {
    std::vector<Gx2RtKey> out;
    if (!invalidate_signals_readback(policy, mode) || size == 0) {
        return out;
    }
    for (const auto& [key, state] : cache.entries()) {
        if (!state.gpu_valid || state.guest_valid) {
            continue;
        }
        const uint64_t image = std::get<0>(key);
        const uint64_t bytes = std::get<4>(key) != 0 ? std::get<4>(key) : 1;
        if (size == 0xFFFFFFFFu ||
            (image < uint64_t{buffer} + size && uint64_t{buffer} < image + bytes)) {
            out.push_back(key);
        }
    }
    return out;
}


// Bytes per element of the guest formats the readback can encode from an
// RGBA8 GPU target; 0 = not supported (HDR/float/sRGB targets would need the
// real-format targets of plan step 7).
constexpr uint32_t readback_bytes_per_element(uint32_t format) {
    switch (format & 0x3Fu) {
    case 0x01: return 1;  // R8
    case 0x07: return 2;  // RG8
    case 0x19:
    case 0x1A: return 4;  // RGBA8 (0x19 is stored B,G,R,A like the clear path)
    default: return 0;
    }
}

// Encodes `rgba` (width*height*4, row-major) into the guest surface layout.
// `offset(x, y, bytes_per_element)` returns the byte offset of a pixel in the
// guest image (linear or tiled; the renderer passes its tiled_offset).
// `out` is the guest image (image_size bytes) and is updated in place.
// Returns false when the format is unsupported or a pixel falls outside it.
template <typename OffsetFn>
bool encode_surface_pixels(const uint8_t* rgba, uint32_t width,
                           uint32_t height, uint32_t format,
                           std::vector<uint8_t>& out, OffsetFn offset) {
    const uint32_t bpe = readback_bytes_per_element(format);
    if (bpe == 0) {
        return false;
    }
    const bool swap_rb = (format & 0x3Fu) == 0x19;
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const size_t at = (size_t{y} * width + x) * 4;
            const size_t dst = offset(x, y, bpe);
            if (dst + bpe > out.size()) {
                return false;
            }
            const uint8_t r = rgba[at], g = rgba[at + 1], b = rgba[at + 2],
                          a = rgba[at + 3];
            switch (bpe) {
            case 1: out[dst] = r; break;
            case 2: out[dst] = r; out[dst + 1] = g; break;
            default:
                out[dst] = swap_rb ? b : r;
                out[dst + 1] = g;
                out[dst + 2] = swap_rb ? r : b;
                out[dst + 3] = a;
            }
        }
    }
    return true;
}

}  // namespace nwii::runtime

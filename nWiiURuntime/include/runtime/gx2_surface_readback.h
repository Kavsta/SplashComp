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

}  // namespace nwii::runtime

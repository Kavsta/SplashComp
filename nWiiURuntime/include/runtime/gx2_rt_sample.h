#pragma once

#include <cstdint>
#include <span>
#include <tuple>

namespace nwii::runtime {

// A draw that samples an image which is currently a live GPU render target.
//
// The old path downloaded the target to the CPU (device-wide wait for idle)
// and re-uploaded it into a snapshot texture for every sampler of every
// draw: ~1.1 ms per sampled target, which is the whole frame once a scene
// has post-processing or shadow lookups (Color Splash after the intro movie).
// Cemu keeps one host texture per guest surface and binds the same texture
// as colour attachment and as sampler source; nothing leaves the GPU unless
// the guest CPU reads the memory. This header holds the decision so it can
// be unit tested without a GPU device.

// image, width, height, format, image_size, tile mode, swizzle, pitch
using Gx2RtKey = std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
                            uint32_t, uint32_t, uint32_t>;

enum class RtSamplePath : uint8_t {
    // legacy: CPU download + upload into the per-key snapshot texture
    cpu_snapshot,
    // bind the render target texture itself (no copy at all)
    bind_target,
    // the sampled target is also this draw's colour output: sampling and
    // rendering one texture in the same pass is undefined on the host, so
    // take a GPU-to-GPU copy into the snapshot texture (no CPU round trip)
    gpu_snapshot,
};

// True when `view` describes the same backing image as the render target
// `target` with other logical dimensions (a GX2 texture view keeps the full
// pitch and allocation size of the surface it aliases).
constexpr bool rt_same_backing(const Gx2RtKey& target, const Gx2RtKey& view) {
    return std::get<0>(target) == std::get<0>(view) &&
           std::get<3>(target) == std::get<3>(view) &&
           std::get<4>(target) == std::get<4>(view) &&
           std::get<5>(target) == std::get<5>(view) &&
           std::get<6>(target) == std::get<6>(view) &&
           std::get<7>(target) == std::get<7>(view);
}

// Visit, in key order, the entries of a map keyed by Gx2RtKey that share the
// backing image of `view` (rt_same_backing), stopping when `visit` returns
// true. Keys sort by image address first and rt_same_backing requires an equal
// image, so only that sub-range can match. Same entries and order as walking
// the whole map; the full walk cost ~23 % of the main thread in a scene with
// many render targets (Color Splash fountain plaza).
template <typename Map, typename Visit>
bool for_each_same_backing(Map& targets, const Gx2RtKey& view, Visit&& visit) {
    const uint32_t image = std::get<0>(view);
    for (auto it = targets.lower_bound(Gx2RtKey{image, 0, 0, 0, 0, 0, 0, 0});
         it != targets.end() && std::get<0>(it->first) == image; ++it) {
        if (rt_same_backing(it->first, view) && visit(it->first, it->second))
            return true;
    }
    return false;
}

// `sampled_target` is the key of the live GPU target that backs the sampled
// image; `output` is the key of the draw's colour buffer 0, when it has one.
constexpr RtSamplePath rt_sample_path(bool direct_enabled,
                                      const Gx2RtKey& sampled_target,
                                      const Gx2RtKey* output) {
    if (!direct_enabled) {
        return RtSamplePath::cpu_snapshot;
    }
    if (output != nullptr && *output == sampled_target) {
        return RtSamplePath::gpu_snapshot;
    }
    return RtSamplePath::bind_target;
}

// pmfix F1: the draw may write several colour buffers (MRT). Sampling any of
// the ACTIVE ones in the same pass is a feedback loop, not just colour 0.
constexpr RtSamplePath rt_sample_path(bool direct_enabled,
                                      const Gx2RtKey& sampled_target,
                                      std::span<const Gx2RtKey> active_outputs) {
    if (!direct_enabled) {
        return RtSamplePath::cpu_snapshot;
    }
    for (const auto& output : active_outputs) {
        if (output == sampled_target) {
            return RtSamplePath::gpu_snapshot;
        }
    }
    return RtSamplePath::bind_target;
}

// Parses NWIIU_RT_DIRECT_SAMPLE: unset, empty or "0" keeps the legacy path.
constexpr bool rt_direct_sample_enabled(const char* value) {
    return value != nullptr && value[0] != '\0' && value[0] != '0';
}

}  // namespace nwii::runtime

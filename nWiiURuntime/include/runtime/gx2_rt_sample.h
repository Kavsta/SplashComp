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

// tphd-perf NWIIU_RT_SNAPSHOT_GPU=1: the legacy cpu_snapshot (RT_DIRECT_SAMPLE
// off) downloads the target as RGBA8 bytes (device-wide wait for idle) and
// uploads them into an RGBA8, one-level, scale-1 snapshot texture of the
// target's size. When the target itself is plain RGBA8 at scale 1 (every
// target without NWIIU_RT_FORMATS / RES_SCALE) that round trip is a byte copy,
// so a GPU-to-GPU copy into the same snapshot texture, recorded at the same
// point of the command stream, gives identical texels without the CPU wait
// (Twilight Princess HD: download + upload were ~18 % of the render thread).
// Anything else (sRGB / float / scaled target, a snapshot of another shape)
// keeps the CPU path: there the download converts or box-filters.
struct RtSnapshotShape {
    bool rgba8{};  // HostFormat::rgba8 exactly (not the sRGB / SNORM members)
    uint32_t width{}, height{}, scale{}, levels{};
};
constexpr bool rt_snapshot_gpu_exact(bool enabled, const RtSnapshotShape& target,
                                     const RtSnapshotShape* snapshot) {
    if (!enabled || !target.rgba8 || target.scale != 1 || target.width == 0 ||
        target.height == 0) {
        return false;
    }
    if (snapshot == nullptr) {
        return true;  // created like the CPU path: RGBA8, 1 level, target size
    }
    return snapshot->rgba8 && snapshot->scale == 1 && snapshot->levels == 1 &&
           snapshot->width == target.width && snapshot->height == target.height;
}
// Parses NWIIU_RT_SNAPSHOT_GPU: exactly "1" enables it.
constexpr bool rt_snapshot_gpu_enabled(const char* value) {
    return value != nullptr && value[0] == '1' && value[1] == '\0';
}

}  // namespace nwii::runtime

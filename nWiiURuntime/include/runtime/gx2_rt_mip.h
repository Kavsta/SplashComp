#pragma once

// wwhd6 NWIIU_RT_MIP (gate default off): render targets that are one mip level
// of a GX2 surface.
//
// GX2 renders into mip level N of a colour buffer by setting viewMip = N on
// the GX2ColorBuffer (the viewport is then the level's size), and samples it
// back as a texture whose sampler clamps LOD to N (MIN_LOD == MAX_LOD) or
// whose view starts at mip N. Wind Waker HD's bloom chain downsamples a
// 480x270 target into its levels 1..3 this way. The host keeps one texture per
// (image, size) key, so without this the level-N draws land in the top-left
// N-th-scaled sub-rectangle of the level-0 texture and the final composite
// (LOD clamped to N, UV 0..1) shows that whole base texture instead.
//
// Pure helpers (no GPU, no guest memory) so they can be unit tested.

#include "runtime/gx2_rt_sample.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>

namespace nwii::runtime {

inline bool rt_mip_enabled(const char* text) {
    return text != nullptr && text[0] != '\0' && text[0] != '0';
}

constexpr uint32_t rt_mip_dim(uint32_t base, uint32_t level) {
    return std::max<uint32_t>(1u, base >> std::min<uint32_t>(level, 31u));
}

// Mip level a sampler + texture view selects when it pins one level.
// min_lod/max_lod are the decoded sampler clamps (1.0 = level 1). Returns the
// absolute level (view_first_mip + n), or `view_first_mip` when the sampler
// spans several levels (trilinear blends are not representable with one
// single-level target and keep the previous behaviour).
inline uint32_t rt_mip_sample_level(uint32_t view_first_mip, uint32_t view_num_mips,
                                    float min_lod, float max_lod) {
    const uint32_t levels = std::max<uint32_t>(view_num_mips, 1u);
    if (!(max_lod - min_lod < 1.0f / 128.0f)) {
        return view_first_mip;
    }
    const float lod = std::max(0.0f, min_lod);
    const uint32_t n = std::min<uint32_t>(static_cast<uint32_t>(lod + 0.5f), levels - 1u);
    return view_first_mip + n;
}

// Guest address of mip level `level` (>= 1) of a surface: GX2 stores level 1 at
// image + mipLevelOffset[0] and the deeper levels at mipPtr + mipLevelOffset[n-1]
// (mipPtr = image + mipLevelOffset[0] for the contiguous layout the runtime
// produces). Falls back to the end of the base image when no offset is set.
// Only used to key the host target, never to read memory for the level.
constexpr uint32_t rt_mip_image(uint32_t image, uint32_t image_size, uint32_t mip_ptr,
                                uint32_t level, uint32_t offset0, uint32_t offset_n) {
    if (level == 0) {
        return image;
    }
    if (level == 1) {
        return image + (offset0 != 0 ? offset0 : image_size);
    }
    const uint32_t base = mip_ptr != 0 ? mip_ptr : image + (offset0 != 0 ? offset0 : image_size);
    return base + offset_n;
}

// Key of level `level` of the target `base`: smaller dimensions and the
// level's own address, every other field unchanged.
constexpr Gx2RtKey rt_mip_key(const Gx2RtKey& base, uint32_t level, uint32_t level_image) {
    if (level == 0) {
        return base;
    }
    return {level_image,
            rt_mip_dim(std::get<1>(base), level),
            rt_mip_dim(std::get<2>(base), level),
            std::get<3>(base),
            std::get<4>(base),
            std::get<5>(base),
            std::get<6>(base),
            std::get<7>(base)};
}

}  // namespace nwii::runtime

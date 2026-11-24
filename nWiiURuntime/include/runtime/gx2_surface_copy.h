#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>
#include <vector>

#include "runtime/gx2_surface_cache.h"

namespace nwii::runtime {

// ---- step 4: GX2CopySurface / clears on the GPU ----------------------------

enum class CopyRoute : uint8_t {
    cpu,       // current guest-memory copy
    gpu_copy,  // GPU texture copy into the destination entry
};

struct CopyRequest {
    bool enabled{};
    bool source_gpu_valid{};
    uint32_t source_format{};
    uint32_t destination_format{};
    uint32_t source_width{};
    uint32_t source_height{};
    uint32_t destination_width{};
    uint32_t destination_height{};
    uint32_t source_aa{};
    uint32_t destination_aa{};
    // GX2CopySurface mip/slice arguments (r4, r5, r7, r8)
    uint32_t sub_resource_args{};
};

// The GPU copy moves the common top-left region 1:1, so it is only exact for
// same-format, same-size, non-AA, level-0 copies of a GPU-resident source;
// everything else keeps the CPU path (scaling, mips, slices, AA).
constexpr CopyRoute route_copy(const CopyRequest& request) {
    if (!request.enabled || !request.source_gpu_valid ||
        request.sub_resource_args != 0 || request.source_aa != 0 ||
        request.destination_aa != 0 ||
        request.source_format != request.destination_format ||
        request.source_width != request.destination_width ||
        request.source_height != request.destination_height ||
        request.source_width == 0 || request.source_height == 0) {
        return CopyRoute::cpu;
    }
    return CopyRoute::gpu_copy;
}

// Region a GPU copy moves between two textures of possibly different size.
struct CopyRegion {
    uint32_t width{};
    uint32_t height{};
};
constexpr CopyRegion clamp_copy_region(uint32_t source_width,
                                       uint32_t source_height,
                                       uint32_t destination_width,
                                       uint32_t destination_height) {
    return {std::min(source_width, destination_width),
            std::min(source_height, destination_height)};
}

// A clear of a gpu_valid surface is a GPU clear (deferred, already the case);
// the guest RAM fill is skipped only then. A surface the GPU never touched
// keeps the RAM fill so the first GPU seed reads the cleared bytes.
constexpr bool clear_skips_ram_fill(bool enabled, bool gpu_valid) {
    return enabled && gpu_valid;
}

constexpr bool gpu_copy_enabled(const char* value) {
    return value != nullptr && value[0] != '\0' && value[0] != '0';
}

}  // namespace nwii::runtime

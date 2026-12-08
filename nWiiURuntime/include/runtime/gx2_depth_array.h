#pragma once

// wwhd4 NWIIU_DEPTH_ARRAY=1 (default off; on in the wwhd profiles): GPU-rendered
// depth arrays. Wind Waker HD keeps its cascaded shadow map in one 3-slice
// 1024x1024 D16 2D array surface: every cascade is rendered through a
// GX2DepthBuffer whose viewFirstSlice selects the slice, and the screen-space
// shadow pass samples the array with SAMPLE_C at (s, t, cascade). Cemu renders
// each view slice into its own layer and samples the array texture
// (LatteMRT depth view slice, texture views over all layers).
//
// Without the gate every depth target is keyed by the surface only (all
// cascades share one target, clears of one cascade wipe the others) and the
// array is sampled as a flat 2D texture (slice 0, the cascade coordinate is
// dropped). With it:
//   - a depth buffer view of a 2D array surface renders into / clears the
//     slice's own GPU depth target, keyed by the slice's memory
//     (gx2_array_slices: image + slice * sliceSize, per-slice swizzle);
//   - a 2D array texture whose slices have GPU depth targets is bound as one
//     depth 2D array texture assembled from them (GPU copies into its layers,
//     redone only for layers whose source was written since), and its pixel
//     slot is a sampler2DArray in the translation (the layer mask word that is
//     already part of every shader key with NWIIU_TEX_ARRAY; no other key
//     changes, so caches built with the gate off stay valid).
// Needs NWIIU_TEX_ARRAY (the array slot) and NWIIU_RASTER_STATE (GPU depth).

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <vector>

namespace nwii::runtime {

inline std::atomic<int>& depth_array_override() {
    static std::atomic<int> value{-1};
    return value;
}
inline void depth_array_set_for_test(int value) { depth_array_override().store(value); }
inline bool depth_array_enabled() {
    const int o = depth_array_override().load();
    if (o >= 0) return o != 0;
    static const bool on = [] {
        const char* v = std::getenv("NWIIU_DEPTH_ARRAY");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return on;
}

// wwhd4 NWIIU_DEPTH_ONLY_PASS=1 (default off; on in the wwhd profiles): a draw
// that writes no colour renders at its depth buffer's size. Latte has no
// render-area limit from an unwritten colour buffer (the scissor bounds the
// draw) and Cemu attaches no colour buffer to such a pass, so a 1024x1024
// shadow cascade drawn while a smaller colour buffer 0 stays bound fills the
// whole cascade. SDL_GPU clips the pass to the smallest attachment, so the
// draw gets a colour placeholder of the depth size (never written) instead of
// the bound buffer. Runtime only, no shader key changes.
inline std::atomic<int>& depth_only_pass_override() {
    static std::atomic<int> value{-1};
    return value;
}
inline void depth_only_pass_set_for_test(int value) { depth_only_pass_override().store(value); }
inline bool depth_only_pass_enabled() {
    const int o = depth_only_pass_override().load();
    if (o >= 0) return o != 0;
    static const bool on = [] {
        const char* v = std::getenv("NWIIU_DEPTH_ONLY_PASS");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return on;
}
// The pass size decision: a placeholder only when no colour slot is written,
// a depth surface is bound and its size differs from colour buffer 0.
constexpr bool depth_only_pass_resize(bool on, uint8_t active_colour_mask, bool depth_bound,
                                      uint32_t colour_w, uint32_t colour_h, uint32_t depth_w,
                                      uint32_t depth_h) {
    return on && active_colour_mask == 0 && depth_bound && depth_w != 0 && depth_h != 0 &&
           (depth_w != colour_w || depth_h != colour_h);
}

// wwhd4 NWIIU_DL_DEPTH_VIEW=1 (default off; on in the wwhd profiles): a
// GX2SetDepthBuffer / GX2ClearDepthStencilEx recorded into a display list keeps
// the GX2DepthBuffer it was recorded with (a by-value copy, like the colour
// buffer and texture setters already do), so a replay sees the view slice the
// game had set at record time. On hardware the recorded PM4 carries
// DB_DEPTH_VIEW computed at that moment (Cemu: GX2SetDepthBuffer writes
// viewFirstSlice into DB_DEPTH_VIEW at call time). Wind Waker HD records its
// three shadow cascades with one GX2DepthBuffer whose viewFirstSlice it moves
// 0 -> 1 -> 2: replaying through the live pointer sent all three into slice 2.
inline std::atomic<int>& dl_depth_view_override() {
    static std::atomic<int> value{-1};
    return value;
}
inline void dl_depth_view_set_for_test(int value) { dl_depth_view_override().store(value); }
inline bool dl_depth_view_enabled() {
    const int o = dl_depth_view_override().load();
    if (o >= 0) return o != 0;
    static const bool on = [] {
        const char* v = std::getenv("NWIIU_DL_DEPTH_VIEW");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return on;
}
// Display-list payload bytes for a recorded GX2 command that takes a depth
// buffer in r3 (0 = the live pointer is replayed, the old behaviour).
inline uint32_t dl_depth_payload_bytes(bool on, bool depth_buffer_command,
                                       uint32_t depth_buffer_size) {
    return on && depth_buffer_command ? depth_buffer_size : 0u;
}

inline constexpr uint32_t kGx2SurfaceDim2DArray = 5;

// Slices of a GX2 view (depth / colour buffer viewFirstSlice, viewNumSlices)
// on a surface: `count` 0 = the view is not a slice of a 2D array (gate off,
// another dim, a single-slice surface or a first slice past the end): the
// caller keeps the whole-surface path. Rendering uses `first` only (the GPU
// writes one slice without a layer index from the shader, as on Latte);
// clears cover [first, first + count) (viewNumSlices 0 counts as 1).
struct Gx2ViewSlices {
    uint32_t first{};
    uint32_t count{};
    bool sliced() const { return count != 0; }
};
constexpr Gx2ViewSlices gx2_view_slices(bool on, uint32_t dim, uint32_t depth,
                                        uint32_t first_slice, uint32_t num_slices) {
    if (!on || dim != kGx2SurfaceDim2DArray || depth < 2 || first_slice >= depth) {
        return {};
    }
    const uint32_t wanted = num_slices == 0 ? 1u : num_slices;
    return {first_slice, std::min(wanted, depth - first_slice)};
}

// Surface dim the shader key sees for a pixel texture slot (the layer mask
// word): a 2D array is a sampler2DArray slot only when an array texture is
// bound for it (a static upload with NWIIU_TEX_ARRAY, or a GPU depth array
// with NWIIU_DEPTH_ARRAY), else the old flat slot (dim 1, slice 0).
constexpr uint32_t gx2_slot_layer_dim(uint32_t dim, bool static_array, bool gpu_depth_array) {
    if (dim != kGx2SurfaceDim2DArray) return dim;
    return (static_array || gpu_depth_array) ? kGx2SurfaceDim2DArray : 1u;
}

// Which layers of an assembled depth array must be copied again: a layer
// whose source target changed (another texture, e.g. recreated) or was
// written / cleared since the last copy. `sources` = per layer the handle id
// (0 = no GPU depth target for that slice) and its write serial.
struct DepthArrayLayerSource {
    uintptr_t handle{};
    uint64_t serial{};
    bool operator==(const DepthArrayLayerSource&) const = default;
};
inline std::vector<uint32_t> depth_array_stale_layers(
    const std::vector<DepthArrayLayerSource>& copied,
    const std::vector<DepthArrayLayerSource>& sources) {
    std::vector<uint32_t> stale;
    for (uint32_t layer = 0; layer < sources.size(); ++layer) {
        if (sources[layer].handle == 0) continue;  // nothing rendered there
        if (layer >= copied.size() || !(copied[layer] == sources[layer])) {
            stale.push_back(layer);
        }
    }
    return stale;
}

}  // namespace nwii::runtime

// wwhd4 NWIIU_DEPTH_ARRAY / NWIIU_DEPTH_ONLY_PASS: pure helpers for
// GPU-rendered depth arrays (render-to-slice keys, clear ranges, the slot dim
// of the shader key, stale layers of an assembled array) and the depth-only
// pass size. Synthetic data only.
#include "runtime/gx2_depth_array.h"
#include "runtime/gx2_format.h"
#include "test_support.h"

#include <cstdio>
#include <cstdlib>

namespace {
using namespace nwii::runtime;

// WWHD-like cascaded shadow map: 3-slice 1024x1024 D16 2D array.
constexpr uint32_t kImage = 0x21913800u;
constexpr uint32_t kSliceBytes = 1024u * 1024u * 2u;

void test_view_slices() {
    test::require(!gx2_view_slices(false, 5, 3, 1, 1).sliced(),
                  "gate off: whole-surface path");
    test::require(!gx2_view_slices(true, 1, 3, 1, 1).sliced() &&
                      !gx2_view_slices(true, 3, 6, 1, 1).sliced(),
                  "only 2D arrays (dim 5) are sliced (2D, cube keep their path)");
    test::require(!gx2_view_slices(true, 5, 1, 0, 1).sliced() &&
                      !gx2_view_slices(true, 5, 0, 0, 1).sliced(),
                  "a one-slice array keeps the whole-surface key (old behaviour)");
    test::require(!gx2_view_slices(true, 5, 3, 3, 1).sliced(),
                  "first slice past the end: whole surface");
    const auto c2 = gx2_view_slices(true, 5, 3, 2, 1);
    test::require(c2.sliced() && c2.first == 2 && c2.count == 1, "cascade 2 view");
    const auto zero = gx2_view_slices(true, 5, 3, 1, 0);
    test::require(zero.first == 1 && zero.count == 1, "viewNumSlices 0 counts as 1");
    const auto all = gx2_view_slices(true, 5, 3, 0, 3);
    test::require(all.first == 0 && all.count == 3, "a clear of the whole array covers 3 slices");
    const auto clip = gx2_view_slices(true, 5, 3, 1, 8);
    test::require(clip.first == 1 && clip.count == 2, "slice count clipped to the surface");
}

// The depth buffer view (render) and the texture view (sample) of the same
// memory give the same per-slice keys: both go through gx2_array_slices.
void test_slice_keys_agree() {
    const uint32_t swizzle = 0x000D0000u;
    const auto from_depth = gx2_array_slices(kImage, 3 * kSliceBytes, 3, swizzle);
    const auto from_texture = gx2_array_slices(kImage, 3 * kSliceBytes, 3, swizzle);
    test::require(from_depth.size() == 3 && from_texture.size() == 3, "3 slices");
    for (size_t i = 0; i < 3; ++i) {
        test::require(from_depth[i].image == from_texture[i].image &&
                          from_depth[i].size == from_texture[i].size &&
                          from_depth[i].swizzle == from_texture[i].swizzle,
                      "render and sample sides agree per slice");
        test::require(from_depth[i].image == kImage + static_cast<uint32_t>(i) * kSliceBytes,
                      "slice i at image + i * sliceSize");
    }
    test::require(from_depth[0].image == kImage,
                  "slice 0 keeps the base image (old single-slice key image)");
    test::require(from_depth[1].image != from_depth[0].image &&
                      from_depth[2].image != from_depth[1].image,
                  "cascades no longer share one depth target");
}

void test_slot_layer_dim() {
    test::require(gx2_slot_layer_dim(1, false, false) == 1 &&
                      gx2_slot_layer_dim(3, false, true) == 3,
                  "non-array dims pass through");
    test::require(gx2_slot_layer_dim(5, false, false) == 1,
                  "GPU-written 2D array without the gate: flat slot (old)");
    test::require(gx2_slot_layer_dim(5, true, false) == 5,
                  "static upload: sampler2DArray (NWIIU_TEX_ARRAY)");
    test::require(gx2_slot_layer_dim(5, false, true) == 5,
                  "GPU depth array: sampler2DArray (NWIIU_DEPTH_ARRAY)");
}

void test_stale_layers() {
    const std::vector<DepthArrayLayerSource> now{{0x10, 4}, {0x20, 9}, {0x30, 1}};
    auto stale = depth_array_stale_layers({}, now);
    test::require(stale.size() == 3 && stale[0] == 0 && stale[2] == 2,
                  "fresh array: every layer copied");
    test::require(depth_array_stale_layers(now, now).empty(),
                  "nothing written since: no copy (sampled twice in a frame)");
    auto moved = now;
    moved[1].serial = 10;
    stale = depth_array_stale_layers(now, moved);
    test::require(stale.size() == 1 && stale[0] == 1, "only the re-rendered cascade");
    moved = now;
    moved[2].handle = 0x31;
    stale = depth_array_stale_layers(now, moved);
    test::require(stale.size() == 1 && stale[0] == 2, "a recreated source target is copied");
    moved = now;
    moved[0].handle = 0;
    test::require(depth_array_stale_layers({}, moved).size() == 2,
                  "a slice without a GPU target is not copied");
}

void test_gate() {
    depth_array_set_for_test(0);
    test::require(!depth_array_enabled(), "override off");
    depth_array_set_for_test(1);
    test::require(depth_array_enabled(), "override on");
    depth_array_set_for_test(-1);
    test::require(depth_array_enabled() == (std::getenv("NWIIU_DEPTH_ARRAY") != nullptr &&
                                            std::getenv("NWIIU_DEPTH_ARRAY")[0] != '\0' &&
                                            std::getenv("NWIIU_DEPTH_ARRAY")[0] != '0'),
                  "env follows NWIIU_DEPTH_ARRAY (default off)");
}

// wwhd4 NWIIU_DEPTH_ONLY_PASS: the pass follows the depth buffer only for
// draws that write no colour and whose depth size differs from colour 0.
void test_depth_only_pass_resize() {
    test::require(depth_only_pass_resize(true, 0, true, 1280, 720, 1024, 1024),
                  "cascade drawn with a 1280x720 colour buffer bound: depth size");
    test::require(!depth_only_pass_resize(false, 0, true, 1280, 720, 1024, 1024),
                  "gate off: colour buffer size (old)");
    test::require(!depth_only_pass_resize(true, 1, true, 1280, 720, 1024, 1024),
                  "a draw that writes colour 0 keeps its colour target");
    test::require(!depth_only_pass_resize(true, 2, true, 1280, 720, 1024, 1024),
                  "a draw that writes an MRT slot keeps the colour set");
    test::require(!depth_only_pass_resize(true, 0, true, 1024, 1024, 1024, 1024),
                  "same size: nothing to change (depth pre-pass of the scene)");
    test::require(!depth_only_pass_resize(true, 0, false, 1280, 720, 1024, 1024) &&
                      !depth_only_pass_resize(true, 0, true, 1280, 720, 0, 1024),
                  "no depth surface: nothing to size by");
    depth_only_pass_set_for_test(1);
    test::require(depth_only_pass_enabled(), "override on");
    depth_only_pass_set_for_test(0);
    test::require(!depth_only_pass_enabled(), "override off");
    depth_only_pass_set_for_test(-1);
}

}  // namespace

int main() {
    test_view_slices();
    test_slice_keys_agree();
    test_slot_layer_dim();
    test_stale_layers();
    test_gate();
    test_depth_only_pass_resize();
    std::puts("gx2_depth_array_test ok");
    return 0;
}

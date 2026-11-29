#include "runtime/gx2_surface_cache.h"
#include "test_support.h"

#include <optional>
#include <vector>

namespace {
using namespace nwii::runtime;

constexpr Gx2RtKey kScene{0xF4000800, 1280, 720, 0x816, 0x3A0000, 4, 0, 1280};
constexpr Gx2RtKey kBloom{0xF5000000, 640, 360, 0x816, 0xE8000, 4, 0, 640};
constexpr Gx2RtKey kSceneView{0xF4000800, 640, 360, 0x816, 0x3A0000, 4, 0, 1280};

void test_state_machine() {
    SurfaceCache cache;
    test::require(cache.find(kScene) == nullptr, "unknown surface has no entry");
    test::require(cache.sample_source(kScene) == SampleSource::upload_guest,
                  "a guest-only surface is uploaded");
    cache.on_gpu_write(kScene, 7, kRoleColor);
    const auto* entry = cache.find(kScene);
    test::require(entry && entry->gpu_valid && !entry->guest_valid,
                  "a GPU write sets gpu_valid and clears guest_valid");
    test::require(entry->last_render_swap == 7 && entry->roles == kRoleColor,
                  "swap and role recorded");
    cache.on_gpu_write(kScene, 9, kRoleDepth);
    test::require(cache.find(kScene)->roles == (kRoleColor | kRoleDepth) &&
                      cache.find(kScene)->last_render_swap == 9,
                  "roles accumulate, swap advances");
    cache.on_readback(kScene);
    test::require(cache.find(kScene)->gpu_valid && cache.find(kScene)->guest_valid,
                  "readback makes both copies valid");
    cache.on_gpu_write(kScene, 10, kRoleColor);
    test::require(!cache.find(kScene)->guest_valid,
                  "rendering again stales guest RAM again");
    cache.on_guest_write(kScene);
    test::require(!cache.find(kScene)->gpu_valid && cache.find(kScene)->guest_valid,
                  "a CPU write stales the GPU copy");
    test::require(cache.sample_source(kScene) == SampleSource::upload_guest,
                  "then the surface is decoded from RAM again");
    cache.erase(kScene);
    test::require(cache.size() == 0, "erase drops the entry");
}

void test_overlap_lookup() {
    SurfaceCache cache;
    cache.on_gpu_write(kScene, 1, kRoleColor);
    test::require(cache.gpu_source(kScene) == kScene, "exact key wins");
    test::require(cache.gpu_source(kSceneView) == kScene,
                  "reduced view resolves to the GPU entry on the same image");
    test::require(cache.sample_source(kSceneView) == SampleSource::gpu,
                  "so it is not decoded from stale RAM");
    test::require(!cache.gpu_source(kBloom).has_value(),
                  "unrelated image has no GPU source");
    cache.on_guest_write(kScene);
    test::require(!cache.gpu_source(kSceneView).has_value(),
                  "a stale GPU entry is not returned");
    cache.touch(kBloom);  // guest-only entry
    test::require(!cache.gpu_source(kBloom).has_value(),
                  "a guest-only entry is not a GPU source");
}

void test_revalidation_only_for_guest_surfaces() {
    SurfaceCache cache;
    test::require(cache.should_revalidate(kBloom), "unknown surface revalidates");
    cache.on_gpu_write(kBloom, 3, kRoleColor);
    test::require(!cache.should_revalidate(kBloom),
                  "a rendered surface must not be revalidated from RAM");
    cache.on_guest_write(kBloom);
    test::require(cache.should_revalidate(kBloom), "stale GPU copy revalidates");
}
}  // namespace

// gpu_source() fallback must equal a full walk: first gpu_valid same-backing
// entry in key order (the range walk only looks at the same image address).
void test_gpu_source_matches_full_walk() {
    SurfaceCache cache;
    std::vector<Gx2RtKey> keys;
    for (const uint32_t image : {0x10000000u, 0x30000000u, 0x30001000u})
        for (const uint32_t width : {256u, 512u, 1024u})
            for (const uint32_t format : {0x19u, 0x1Au})
                keys.push_back({image, width, width / 2, format, 0x80000, 4, 0, 1024});
    for (size_t i = 0; i < keys.size(); ++i) {
        if (i % 3 == 0) cache.on_gpu_write(keys[i], 1, kRoleColor);
        else cache.touch(keys[i]).roles |= kRoleSampled;
    }
    std::vector<Gx2RtKey> views = keys;
    views.push_back({0x30000000, 128, 64, 0x19, 0x80000, 4, 0, 1024});
    views.push_back({0x20000000, 128, 64, 0x19, 0x80000, 4, 0, 1024});
    for (const auto& view : views) {
        std::optional<Gx2RtKey> expected;
        if (const auto* exact = cache.find(view); exact && exact->gpu_valid) {
            expected = view;
        } else {
            for (const auto& [key, state] : cache.entries()) {
                if (state.gpu_valid && rt_same_backing(key, view)) {
                    expected = key;
                    break;
                }
            }
        }
        test::require(cache.gpu_source(view) == expected,
                      "gpu_source range walk equals the full walk");
    }
}

int main() {
    test_gpu_source_matches_full_walk();
    test_state_machine();
    test_overlap_lookup();
    test_revalidation_only_for_guest_surfaces();
    return 0;
}

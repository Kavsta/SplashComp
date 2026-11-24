#include "runtime/gx2_surface_copy.h"
#include "test_support.h"

namespace {
using namespace nwii::runtime;

CopyRequest scene_copy() {
    CopyRequest r;
    r.enabled = true;
    r.source_gpu_valid = true;
    r.source_format = r.destination_format = 0x816;
    r.source_width = r.destination_width = 1280;
    r.source_height = r.destination_height = 720;
    return r;
}

void test_routes() {
    test::require(route_copy(scene_copy()) == CopyRoute::gpu_copy,
                  "same-size, same-format copy of a GPU surface stays on the GPU");
    auto r = scene_copy();
    r.enabled = false;
    test::require(route_copy(r) == CopyRoute::cpu, "gate off keeps the CPU copy");
    r = scene_copy();
    r.source_gpu_valid = false;
    test::require(route_copy(r) == CopyRoute::cpu, "guest-only source uses RAM");
    r = scene_copy();
    r.destination_format = 0x1A;
    test::require(route_copy(r) == CopyRoute::cpu, "format change is not a plain copy");
    r = scene_copy();
    r.destination_width = 640;
    test::require(route_copy(r) == CopyRoute::cpu, "scaling copy stays on the CPU path");
    r = scene_copy();
    r.destination_height = 360;
    test::require(route_copy(r) == CopyRoute::cpu, "height change likewise");
    r = scene_copy();
    r.source_aa = 1;
    test::require(route_copy(r) == CopyRoute::cpu, "AA source");
    r = scene_copy();
    r.destination_aa = 2;
    test::require(route_copy(r) == CopyRoute::cpu, "AA destination");
    r = scene_copy();
    r.sub_resource_args = 1;
    test::require(route_copy(r) == CopyRoute::cpu, "mip / slice copies stay on the CPU path");
    r = scene_copy();
    r.source_width = r.destination_width = 0;
    test::require(route_copy(r) == CopyRoute::cpu, "empty surface");
}

void test_region_clamp() {
    auto c = clamp_copy_region(1280, 720, 1280, 720);
    test::require(c.width == 1280 && c.height == 720, "equal sizes");
    c = clamp_copy_region(1280, 720, 640, 360);
    test::require(c.width == 640 && c.height == 360, "smaller destination clamps");
    c = clamp_copy_region(640, 360, 1280, 720);
    test::require(c.width == 640 && c.height == 360, "smaller source clamps");
    c = clamp_copy_region(1280, 100, 100, 720);
    test::require(c.width == 100 && c.height == 100, "each axis clamps independently");
}

void test_clear_routing() {
    test::require(clear_skips_ram_fill(true, true), "GPU-resident surface skips the RAM fill");
    test::require(!clear_skips_ram_fill(true, false),
                  "a surface the GPU never touched keeps the RAM fill (seed)");
    test::require(!clear_skips_ram_fill(false, true), "gate off keeps the RAM fill");
}

// A pending clear followed by a copy: the copy source must see the clear,
// the destination must not be re-cleared afterwards. Modelled with the cache
// state the renderer drives.
void test_clear_copy_ordering() {
    SurfaceCache cache;
    const Gx2RtKey src{0xF4000800, 1280, 720, 0x816, 0x3A0000, 4, 0, 1280};
    const Gx2RtKey dst{0xF4FB5000, 1280, 720, 0x816, 0x3A0000, 4, 0, 1280};
    cache.on_gpu_write(src, 1, kRoleColor);  // drawn once
    const auto* s = cache.find(src);
    test::require(clear_skips_ram_fill(true, s != nullptr && s->gpu_valid),
                  "clear of the drawn target skips the RAM fill");
    // copy into dst: source resolves, destination becomes a GPU entry
    CopyRequest r = scene_copy();
    r.source_gpu_valid = cache.gpu_source(src).has_value();
    test::require(route_copy(r) == CopyRoute::gpu_copy, "copy routes to the GPU");
    cache.on_gpu_write(dst, 2, kRoleSampled);
    test::require(cache.sample_source(dst) == SampleSource::gpu,
                  "the copy destination is sampled from the GPU, not stale RAM");
    test::require(!cache.find(dst)->guest_valid, "its RAM is stale until a readback");
    r.source_gpu_valid = cache.gpu_source(dst).has_value();
    test::require(route_copy(r) == CopyRoute::gpu_copy, "copies chain");
}

void test_gate_parse() {
    test::require(!gpu_copy_enabled(nullptr) && !gpu_copy_enabled("") && !gpu_copy_enabled("0"),
                  "default off");
    test::require(gpu_copy_enabled("1"), "1 on");
}
}  // namespace

int main() {
    test_routes();
    test_region_clamp();
    test_clear_routing();
    test_clear_copy_ordering();
    test_gate_parse();
    return 0;
}

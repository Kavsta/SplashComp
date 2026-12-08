#include "runtime/gx2_rt_sample.h"
#include "test_support.h"

#include <array>
#include <map>
#include <vector>
#include <span>

namespace {
using nwii::runtime::Gx2RtKey;
using nwii::runtime::rt_direct_sample_enabled;
using nwii::runtime::rt_same_backing;
using nwii::runtime::for_each_same_backing;
using nwii::runtime::rt_sample_path;
using nwii::runtime::RtSamplePath;
using nwii::runtime::RtSnapshotShape;
using nwii::runtime::rt_snapshot_gpu_enabled;
using nwii::runtime::rt_snapshot_gpu_exact;

// synthetic surfaces: image, width, height, format, size, mode, swizzle, pitch
constexpr Gx2RtKey kScene{0xF4000800, 1280, 720, 0x816, 0x3A0000, 4, 0, 1280};
constexpr Gx2RtKey kBloom{0xF5000000, 640, 360, 0x816, 0xE8000, 4, 0, 640};

void test_legacy_path_is_kept_when_the_gate_is_off() {
    test::require(rt_sample_path(false, kScene, nullptr) ==
                      RtSamplePath::cpu_snapshot,
                  "gate off without output keeps the CPU snapshot");
    test::require(rt_sample_path(false, kScene, &kScene) ==
                      RtSamplePath::cpu_snapshot,
                  "gate off with feedback keeps the CPU snapshot");
    test::require(rt_sample_path(false, kScene, &kBloom) ==
                      RtSamplePath::cpu_snapshot,
                  "gate off with another output keeps the CPU snapshot");
}

void test_other_target_is_bound_directly() {
    test::require(rt_sample_path(true, kScene, &kBloom) ==
                      RtSamplePath::bind_target,
                  "sampling scene while rendering bloom binds the target");
    test::require(rt_sample_path(true, kScene, nullptr) ==
                      RtSamplePath::bind_target,
                  "no colour output binds the target");
}

void test_feedback_takes_a_gpu_copy() {
    // post-processing that reads the buffer it writes: never bind one host
    // texture as attachment and sampler in the same pass
    test::require(rt_sample_path(true, kScene, &kScene) ==
                      RtSamplePath::gpu_snapshot,
                  "sampling the output target copies on the GPU");
    Gx2RtKey same_image_other_format = kScene;
    std::get<3>(same_image_other_format) = 0x41A;
    test::require(rt_sample_path(true, kScene, &same_image_other_format) ==
                      RtSamplePath::bind_target,
                  "a different surface key is a different host texture");
}

void test_feedback_on_any_active_mrt_target() {
    constexpr Gx2RtKey kNormals{0xF4519800, 1280, 720, 0x21A, 0x3A0000, 4, 0, 1280};
    const std::array<Gx2RtKey, 3> outputs{kScene, kNormals, kBloom};
    test::require(rt_sample_path(true, kNormals, std::span<const Gx2RtKey>(outputs)) ==
                      RtSamplePath::gpu_snapshot,
                  "sampling MRT target 1 while it is active copies");
    const std::array<Gx2RtKey, 1> only0{kScene};
    test::require(rt_sample_path(true, kNormals, std::span<const Gx2RtKey>(only0)) ==
                      RtSamplePath::bind_target,
                  "an inactive (dropped) target is bound directly");
    test::require(rt_sample_path(false, kNormals, std::span<const Gx2RtKey>(outputs)) ==
                      RtSamplePath::cpu_snapshot,
                  "gate off keeps the CPU snapshot");
    test::require(rt_sample_path(true, kScene, std::span<const Gx2RtKey>{}) ==
                      RtSamplePath::bind_target,
                  "no outputs binds");
}

void test_view_with_reduced_dimensions_shares_the_backing_image() {
    Gx2RtKey view = kScene;
    std::get<1>(view) = 640;
    std::get<2>(view) = 360;
    test::require(rt_same_backing(kScene, view),
                  "reduced logical size on the same allocation aliases");
    test::require(rt_same_backing(kScene, kScene), "a key aliases itself");
    for (const size_t field : {0u, 3u, 4u, 5u, 6u, 7u}) {
        Gx2RtKey other = view;
        const auto bump = [](uint32_t& value) { value += 1; };
        switch (field) {
        case 0: bump(std::get<0>(other)); break;
        case 3: bump(std::get<3>(other)); break;
        case 4: bump(std::get<4>(other)); break;
        case 5: bump(std::get<5>(other)); break;
        case 6: bump(std::get<6>(other)); break;
        default: bump(std::get<7>(other)); break;
        }
        test::require(!rt_same_backing(kScene, other),
                      "image/format/size/mode/swizzle/pitch must all match");
    }
}

void test_same_backing_range_walk_matches_the_full_walk() {
    std::map<Gx2RtKey, int> targets;
    int id = 0;
    for (const uint32_t image : {0x10000000u, 0xF4000800u, 0xF4000900u, 0xFFFFF000u}) {
        for (const uint32_t width : {320u, 640u, 1280u}) {
            for (const uint32_t format : {0x816u, 0x81Au}) {
                targets.emplace(Gx2RtKey{image, width, width / 2, format,
                                         0x3A0000, 4, 0, 1280}, id++);
            }
        }
    }
    targets.emplace(Gx2RtKey{0xF4000800, 1280, 720, 0x816, 0x3A0000, 4, 1, 1280}, id++);
    for (const auto& [view, unused] : targets) {
        (void)unused;
        std::vector<int> full, range;
        for (const auto& [key, value] : targets)
            if (rt_same_backing(key, view)) full.push_back(value);
        for_each_same_backing(targets, view, [&](const Gx2RtKey&, int value) {
            range.push_back(value);
            return false;
        });
        test::require(full == range && !full.empty(),
                      "range walk visits the same targets in the same order");
    }
    const Gx2RtKey missing{0xF4000880, 640, 360, 0x816, 0x3A0000, 4, 0, 1280};
    test::require(!for_each_same_backing(targets, missing,
                                         [](const Gx2RtKey&, int) { return true; }),
                  "an image with no target visits nothing");
    int visits = 0;
    const Gx2RtKey view{0xF4000800, 640, 320, 0x816, 0x3A0000, 4, 0, 1280};
    test::require(for_each_same_backing(targets, view, [&](const Gx2RtKey&, int) {
                      return ++visits == 1;
                  }) && visits == 1,
                  "the walk stops at the first accepted target");
}

void test_env_gate_defaults_to_off() {
    test::require(!rt_direct_sample_enabled(nullptr), "unset is off");
    test::require(!rt_direct_sample_enabled(""), "empty is off");
    test::require(!rt_direct_sample_enabled("0"), "0 is off");
    test::require(rt_direct_sample_enabled("1"), "1 is on");
}

// tphd-perf NWIIU_RT_SNAPSHOT_GPU: the CPU snapshot becomes a GPU copy only
// where download + upload is a plain byte copy (RGBA8 target, scale 1, and a
// snapshot that is absent or RGBA8 / 1 level / scale 1 / same size).
void test_snapshot_gpu_copy_only_when_byte_identical() {
    constexpr RtSnapshotShape kTarget{true, 1920, 1080, 1, 1};
    test::require(!rt_snapshot_gpu_exact(false, kTarget, nullptr),
                  "gate off keeps the CPU snapshot");
    test::require(rt_snapshot_gpu_exact(true, kTarget, nullptr),
                  "RGBA8 scale-1 target without a snapshot takes the GPU copy");
    const RtSnapshotShape same{true, 1920, 1080, 1, 1};
    test::require(rt_snapshot_gpu_exact(true, kTarget, &same),
                  "existing RGBA8 snapshot of the target size takes the GPU copy");
    // the CPU download converts (sRGB / float / SNORM) or box-filters (scale)
    const RtSnapshotShape srgb{false, 1920, 1080, 1, 1};
    test::require(!rt_snapshot_gpu_exact(true, srgb, nullptr),
                  "non-RGBA8 target keeps the converting CPU path");
    const RtSnapshotShape scaled{true, 1920, 1080, 2, 1};
    test::require(!rt_snapshot_gpu_exact(true, scaled, nullptr),
                  "scaled target keeps the box-filtering CPU path");
    const RtSnapshotShape empty{true, 0, 1080, 1, 1};
    test::require(!rt_snapshot_gpu_exact(true, empty, nullptr),
                  "zero-sized target keeps the CPU path");
    const RtSnapshotShape smaller{true, 960, 540, 1, 1};
    test::require(!rt_snapshot_gpu_exact(true, kTarget, &smaller),
                  "snapshot of another size keeps the CPU path");
    const RtSnapshotShape mipped{true, 1920, 1080, 1, 4};
    test::require(!rt_snapshot_gpu_exact(true, kTarget, &mipped),
                  "mip-mapped snapshot keeps the CPU path");
    const RtSnapshotShape float_snapshot{false, 1920, 1080, 1, 1};
    test::require(!rt_snapshot_gpu_exact(true, kTarget, &float_snapshot),
                  "snapshot of another format keeps the CPU path");
    const RtSnapshotShape scaled_snapshot{true, 1920, 1080, 2, 1};
    test::require(!rt_snapshot_gpu_exact(true, kTarget, &scaled_snapshot),
                  "scaled snapshot keeps the CPU path");
}

void test_snapshot_gpu_gate_parsing() {
    test::require(!rt_snapshot_gpu_enabled(nullptr), "unset is off");
    test::require(!rt_snapshot_gpu_enabled(""), "empty is off");
    test::require(!rt_snapshot_gpu_enabled("0"), "0 is off");
    test::require(!rt_snapshot_gpu_enabled("2"), "2 is off");
    test::require(!rt_snapshot_gpu_enabled("10"), "10 is off");
    test::require(rt_snapshot_gpu_enabled("1"), "1 is on");
}

}  // namespace

int main() {
    test_same_backing_range_walk_matches_the_full_walk();
    test_legacy_path_is_kept_when_the_gate_is_off();
    test_other_target_is_bound_directly();
    test_feedback_takes_a_gpu_copy();
    test_feedback_on_any_active_mrt_target();
    test_view_with_reduced_dimensions_shares_the_backing_image();
    test_env_gate_defaults_to_off();
    test_snapshot_gpu_copy_only_when_byte_identical();
    test_snapshot_gpu_gate_parsing();
    return 0;
}

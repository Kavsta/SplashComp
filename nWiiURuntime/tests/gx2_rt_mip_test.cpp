#include "runtime/gx2_rt_mip.h"
#include "test_support.h"

namespace {
using nwii::runtime::Gx2RtKey;
using nwii::runtime::rt_mip_dim;
using nwii::runtime::rt_mip_enabled;
using nwii::runtime::rt_mip_image;
using nwii::runtime::rt_mip_key;
using nwii::runtime::rt_mip_sample_level;

// synthetic bloom surface: 480x270, 4 levels
constexpr Gx2RtKey kBase{0xF4000800, 480, 270, 0x816, 0x80000, 4, 0, 512};

void test_gate_defaults_to_off() {
    test::require(!rt_mip_enabled(nullptr), "unset is off");
    test::require(!rt_mip_enabled(""), "empty is off");
    test::require(!rt_mip_enabled("0"), "0 is off");
    test::require(rt_mip_enabled("1"), "1 is on");
}

void test_level_dimensions_halve_and_clamp() {
    test::require(rt_mip_dim(480, 0) == 480, "level 0 is the base");
    test::require(rt_mip_dim(480, 1) == 240, "level 1");
    test::require(rt_mip_dim(270, 1) == 135, "level 1 height");
    test::require(rt_mip_dim(270, 2) == 67, "level 2 height truncates");
    test::require(rt_mip_dim(1, 5) == 1, "never below one texel");
    test::require(rt_mip_dim(64, 40) == 1, "huge level does not overflow the shift");
}

void test_pinned_sampler_selects_a_level() {
    // MIN_LOD == MAX_LOD == 1.0 (decoded from sampler word1 0x00010040)
    test::require(rt_mip_sample_level(0, 4, 1.0f, 1.0f) == 1, "lod 1 pins level 1");
    test::require(rt_mip_sample_level(0, 4, 2.0f, 2.0f) == 2, "lod 2 pins level 2");
    test::require(rt_mip_sample_level(0, 4, 0.0f, 0.0f) == 0, "lod 0 pins the base");
    test::require(rt_mip_sample_level(0, 4, 9.0f, 9.0f) == 3, "pinned lod clamps to the last level");
    test::require(rt_mip_sample_level(1, 3, 1.0f, 1.0f) == 2, "view first mip is the origin");
}

void test_ranges_keep_the_base_level() {
    test::require(rt_mip_sample_level(0, 4, 0.0f, 15.99f) == 0, "full range keeps level 0");
    test::require(rt_mip_sample_level(0, 4, 1.0f, 2.0f) == 0, "two-level range keeps level 0");
    test::require(rt_mip_sample_level(2, 4, 0.0f, 15.99f) == 2, "view first mip kept");
}

void test_level_addresses() {
    test::require(rt_mip_image(0x1000, 0x8000, 0, 0, 0, 0) == 0x1000, "level 0");
    test::require(rt_mip_image(0x1000, 0x8000, 0, 1, 0x8000, 0) == 0x9000, "level 1 from offset0");
    test::require(rt_mip_image(0x1000, 0x8000, 0, 1, 0, 0) == 0x9000, "level 1 fallback to image size");
    test::require(rt_mip_image(0x1000, 0x8000, 0x9000, 2, 0x8000, 0x2000) == 0xB000,
                  "level 2 from mipPtr + offset");
    test::require(rt_mip_image(0x1000, 0x8000, 0, 2, 0x8000, 0x2000) == 0xB000,
                  "level 2 without mipPtr derives it");
}

void test_level_keys_are_distinct_and_consistent() {
    const auto l1 = rt_mip_key(kBase, 1, 0xF4080800);
    const auto l2 = rt_mip_key(kBase, 2, 0xF40A0800);
    test::require(rt_mip_key(kBase, 0, 0) == kBase, "level 0 key is the base key");
    test::require(std::get<1>(l1) == 240 && std::get<2>(l1) == 135, "level 1 size");
    test::require(std::get<1>(l2) == 120 && std::get<2>(l2) == 67, "level 2 size");
    test::require(l1 != kBase && l1 != l2, "levels never alias the base or each other");
    test::require(std::get<3>(l1) == std::get<3>(kBase) && std::get<7>(l1) == std::get<7>(kBase),
                  "format and pitch are kept");
    // writer (viewMip = 1) and reader (sampler pinned to lod 1) derive one key
    test::require(rt_mip_key(kBase, rt_mip_sample_level(0, 4, 1.0f, 1.0f), 0xF4080800) == l1,
                  "render-to-level and sample-level agree");
}
}  // namespace

int main() {
    test_gate_defaults_to_off();
    test_level_dimensions_halve_and_clamp();
    test_pinned_sampler_selects_a_level();
    test_ranges_keep_the_base_level();
    test_level_addresses();
    test_level_keys_are_distinct_and_consistent();
    return 0;
}

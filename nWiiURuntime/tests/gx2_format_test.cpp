#include "runtime/gx2_format.h"
#include "runtime/gx2_sampler.h"
#include "test_support.h"

namespace {
using namespace nwii::runtime;

void test_format_table() {
    const auto check = [](uint32_t gx2, HostFormat host, uint8_t bytes,
                          const char* what) {
        const auto info = gx2_color_format_info(gx2);
        test::require(info.has_value() && info->host == host &&
                          info->bytes_per_texel == bytes && info->exact,
                      what);
    };
    check(0x1A, HostFormat::rgba8, 4, "0x1A rgba8");
    check(0x41A, HostFormat::rgba8_srgb, 4, "0x41A srgb");
    check(0x816, HostFormat::r11g11b10f, 4, "0x816 r11g11b10f");
    check(0x80E, HostFormat::r32f, 4, "0x80E r32f");
    check(0x820, HostFormat::rgba16f, 8, "0x820 rgba16f");
    check(0x81F, HostFormat::rgba16f, 8, "0x81F rgba16f");
    check(0x01, HostFormat::r8, 1, "0x01 r8");
    check(0x07, HostFormat::rg8, 2, "0x07 rg8");
    check(0x19, HostFormat::rgb10a2, 4, "0x19 rgb10a2");
    check(0x201, HostFormat::r8_snorm, 1, "0x201 r8 snorm");
    check(0x207, HostFormat::rg8_snorm, 2, "0x207 rg8 snorm (RT-FORMAT unknown 207)");
    check(0x21A, HostFormat::rgba8_snorm, 4, "0x21A rgba8 snorm");
    check(0x31, HostFormat::bc1, 8, "bc1");
    check(0x433, HostFormat::bc3_srgb, 16, "bc3 srgb");
    check(0x35, HostFormat::bc5, 16, "bc5");
    test::require(gx2_color_format_info(0x31)->block_compressed, "bc is block");
    test::require(!gx2_color_format_info(0x11).has_value(), "D24S8 not colour");
    const auto unknown = gx2_color_format_info(0x2A);
    test::require(unknown && !unknown->exact &&
                      unknown->host == HostFormat::rgba8,
                  "unknown falls back to rgba8");
}

void test_pack_is_zero_for_legacy() {
    const HostFormat one[] = {HostFormat::rgba8};
    test::require(host_format_pack(one, 1) == 0, "single rgba8 key unchanged");
    const HostFormat two[] = {HostFormat::rgba8, HostFormat::r32f};
    test::require(host_format_pack(two, 2) != 0, "mrt changes the key");
    const HostFormat other[] = {HostFormat::rgba16f};
    test::require(host_format_pack(other, 1) != 0, "format changes the key");
}

void test_texel_conversion() {
    uint8_t out[4];
    const uint8_t half_one[8] = {0x00, 0x3C, 0x00, 0x38, 0x00, 0x00, 0x00, 0x3C};
    texel_to_rgba8(HostFormat::rgba16f, half_one, out);  // 1.0 0.5 0 1
    test::require(out[0] == 255 && out[1] == 128 && out[2] == 0 && out[3] == 255,
                  "rgba16f -> rgba8 clamps and scales");
    const float f[1] = {2.0f};
    texel_to_rgba8(HostFormat::r32f, reinterpret_cast<const uint8_t*>(f), out);
    test::require(out[0] == 255, "r32f above 1 clamps");
    // r11g11b10: r = 1.0 (exp 15, man 0 -> 0x3C0), g = 0.5 (0x380), b = 0
    const uint32_t word = 0x3C0u | (0x380u << 11);
    texel_to_rgba8(HostFormat::r11g11b10f,
                   reinterpret_cast<const uint8_t*>(&word), out);
    test::require(out[0] == 255 && out[1] == 128 && out[2] == 0,
                  "r11g11b10f decode");
    const uint32_t ten = 0x3FFu | (3u << 30);
    texel_to_rgba8(HostFormat::rgb10a2, reinterpret_cast<const uint8_t*>(&ten),
                   out);
    test::require(out[0] == 255 && out[1] == 0 && out[3] == 255, "rgb10a2");
    test::require(texels_to_rgba8(HostFormat::r8, 1,
                                  reinterpret_cast<const uint8_t*>("ab"), 2)
                          .size() == 8,
                  "bulk size");
}

void test_sampler_decode() {
    // clampX=2(clamp last) clampY=1(mirror) clampZ=0, mag=1 min=0, mip=2,
    // aniso=3, border=1, compare=3
    const uint32_t w0 = 2u | 1u << 3 | 1u << 9 | 0u << 12 | 2u << 17 |
                        3u << 19 | 1u << 22 | 3u << 26;
    // 6-bit fraction (Cemu): min_lod 1.0 (64), max_lod 8.0 (512), bias -0.5 (-32 -> 0xFE0)
    const uint32_t w1 = 64u | 512u << 10 | 0xFE0u << 20;
    const auto d = decode_gx2_sampler(w0, w1, 0);
    test::require(d.clamp_x == SamplerClamp::clamp_last &&
                      d.clamp_y == SamplerClamp::mirror &&
                      d.clamp_z == SamplerClamp::wrap,
                  "clamp modes");
    test::require(d.mag_linear && !d.min_linear, "filters");
    test::require(d.mip_filter == 2 && d.max_aniso == 3 && d.border_type == 1 &&
                      d.depth_compare == 3,
                  "mip/aniso/border/compare");
    test::require(d.min_lod == 1.0f && d.max_lod == 8.0f && d.lod_bias == -0.5f,
                  "lod fields");
    test::require(sampler_address(d.clamp_x) == SamplerAddress::clamp_to_edge &&
                      sampler_address(d.clamp_y) == SamplerAddress::mirrored_repeat &&
                      sampler_address(SamplerClamp::wrap) == SamplerAddress::repeat &&
                      sampler_address(SamplerClamp::clamp_border) ==
                          SamplerAddress::clamp_to_edge,
                  "address modes");
}

void test_lod_clamp_and_key() {
    auto d = decode_gx2_sampler(2u << 17, 0 | 320u << 10, 0);
    auto single = d;
    clamp_lod_to_levels(single, 1);
    test::require(single.mip_filter == 0 && single.max_lod == 0.0f,
                  "one level disables mips");
    auto many = d;
    clamp_lod_to_levels(many, 4);
    test::require(many.max_lod == 3.0f && many.mip_filter == 2, "levels cap lod");
    test::require(sampler_key(single) != sampler_key(many), "keys differ");
    test::require(sampler_key(many) == sampler_key(many), "key stable");
}

void test_mip_layout() {
    test::require(full_mip_count(1280, 720) == 11, "1280x720 chain");
    test::require(full_mip_count(1, 1) == 1, "1x1");
    test::require(mip_dim(5, 1) == 2 && mip_dim(5, 4) == 1, "mip dims");
    test::require(clamp_mip_count(64, 64, 99) == 7, "clamped to chain");
    test::require(clamp_mip_count(64, 64, 0) == 1, "at least one");
    // 8x8 rgba8: 256 + 64 + 16 + 4
    test::require(mip_chain_bytes(8, 8, 4, 4, false) == 340, "rgba8 bytes");
    // 8x8 bc1: 4 + 1 + 1 + 1 blocks of 8 bytes
    test::require(mip_chain_bytes(8, 8, 4, 8, true) == 56, "bc1 bytes");
}
} // namespace

void test_array_slice_swizzle() {
    const uint32_t expect[6] = {0, 2, 4, 6, 0, 2};
    for (uint32_t k = 0; k < 6; ++k) {
        test::require(((gx2_array_slice_swizzle(0x10000u, k) >> 8) & 7u) == expect[k],
                      "array slice bank/pipe swizzle rotates by 2 per slice");
    }
    test::require((gx2_array_slice_swizzle(0x10300u, 1) >> 8 & 7u) == 5u &&
                      (gx2_array_slice_swizzle(0x10300u, 1) & ~(7u << 8)) == 0x10000u,
                  "other swizzle bits are preserved, base bank/pipe is added");
}

// wwhd2 NWIIU_TEX_ARRAY: 2D array slices (a 2-sheet NintendoWare font).
void test_array_slices() {
    const auto two = gx2_array_slices(0x20000000u, 0x100000u, 2, 0x10000u);
    test::require(two.size() == 2 && two[0].image == 0x20000000u && two[0].size == 0x80000u &&
                      two[1].image == 0x20080000u && two[1].size == 0x80000u,
                  "two equal slices back to back");
    test::require(((two[0].swizzle >> 8) & 7u) == 0u && ((two[1].swizzle >> 8) & 7u) == 2u &&
                      (two[1].swizzle & ~(7u << 8)) == 0x10000u,
                  "each slice gets the per-slice bank/pipe swizzle");
    const auto one = gx2_array_slices(0x1000u, 0x400u, 0, 0);
    test::require(one.size() == 1 && one[0].image == 0x1000u && one[0].size == 0x400u,
                  "depth 0 counts as one slice");
    test::require(gx2_array_slices(0x1000u, 0x401u, 2, 0).empty() &&
                      gx2_array_slices(0x1000u, 0, 2, 0).empty() &&
                      gx2_array_slices(0x1000u, 0x1000u, 4096, 0).empty(),
                  "uneven / empty / absurd sizes give no slices (caller keeps one slice)");
}

void test_comp_sel_replicate() {
    // BC4 (0x34) and R8 (0x01): selectors 1..3 read R; 0, 4, 5 unchanged
    for (const uint32_t fmt : {0x34u, 0x01u}) {
        test::require(comp_sel_replicate(fmt, 0) == 0 && comp_sel_replicate(fmt, 1) == 0 &&
                          comp_sel_replicate(fmt, 2) == 0 && comp_sel_replicate(fmt, 3) == 0 &&
                          comp_sel_replicate(fmt, 4) == 4 && comp_sel_replicate(fmt, 5) == 5,
                      "single-channel formats replicate R");
    }
    // BC5: alpha reads green, the rest unchanged
    test::require(comp_sel_replicate(0x35, 3) == 1 && comp_sel_replicate(0x35, 0) == 0 &&
                      comp_sel_replicate(0x35, 1) == 1 && comp_sel_replicate(0x35, 2) == 2 &&
                      comp_sel_replicate(0x35, 5) == 5,
                  "BC5 alpha reads G");
    // other formats never change (BC1, RGBA8, RG8)
    for (const uint32_t fmt : {0x31u, 0x1Au, 0x07u}) {
        for (uint32_t sel = 0; sel < 6; ++sel) {
            test::require(comp_sel_replicate(fmt, sel) == sel, "other formats unchanged");
        }
    }
    // mask bits: BC5 alpha only with bit1, R8/BC4 only with bit0
    test::require(comp_sel_replicate(0x35, 3, 1) == 3 && comp_sel_replicate(0x35, 3, 2) == 1 &&
                      comp_sel_replicate(0x34, 2, 2) == 2 && comp_sel_replicate(0x34, 2, 1) == 0 &&
                      comp_sel_replicate(0x01, 1, 0) == 1,
                  "replicate mask bits");
    // whole word: identity map 00010203 of a BC4 texture becomes 00000000; (X,0,0,1) = 00040405 keeps constants
    test::require(comp_map_replicate(0x34, 0x00010203u) == 0x00000000u &&
                      comp_map_replicate(0x34, 0x00040405u) == 0x00040405u &&
                      comp_map_replicate(0x35, 0x00010203u) == 0x00010201u &&
                      comp_map_replicate(0x31, 0x00010203u) == 0x00010203u,
                  "component word replicate");
}

void test_r4g4_r5g6b5_texels() {
    // R4G4: R high nibble, G low nibble
    test::require(r4g4_to_rgba8(0xF0) == std::array<uint8_t, 4>{255, 0, 0, 255}, "R4G4 red = high nibble");
    test::require(r4g4_to_rgba8(0x0F) == std::array<uint8_t, 4>{0, 255, 0, 255}, "R4G4 green = low nibble");
    test::require(r4g4_to_rgba8(0x5A) == std::array<uint8_t, 4>{0x55, 0xAA, 0, 255}, "R4G4 x17 replication");
    // NWIIU_TEX_R4G4_SWAP order (Cemu's view swaps red / green): R low nibble, G high.
    test::require(r4g4_to_rgba8_sampled(0x0F) == std::array<uint8_t, 4>{255, 0, 0, 255},
                  "R4G4 sampled red = low nibble");
    test::require(r4g4_to_rgba8_sampled(0xF0) == std::array<uint8_t, 4>{0, 255, 0, 255},
                  "R4G4 sampled green = high nibble");
    test::require(r4g4_to_rgba8_sampled(0x5A) == std::array<uint8_t, 4>{0xAA, 0x55, 0, 255},
                  "R4G4 sampled x17 replication");
    // GX IA4 ripple mask texel (alpha 0x3 high, intensity 0xF low) through the XXXY map:
    // white colour, alpha 0x33 - not colour 0x33 with alpha 1 (opaque dark square).
    const auto ia4 = r4g4_to_rgba8_sampled(0x3F);
    test::require(ia4[0] == 255 && ia4[1] == 0x33, "R4G4 sampled IA4: intensity -> red, alpha -> green");
    // Gate: default on (unset / empty / "1"), "0" = the old upload order.
    test::require(tex_r4g4_swap_enabled(nullptr) && tex_r4g4_swap_enabled("") &&
                      tex_r4g4_swap_enabled("1") && !tex_r4g4_swap_enabled("0"),
                  "R4G4 swap gate default on, =0 opts out");
    // R5G6B5 little-endian texel: R bits 0-4, G 5-10, B 11-15
    test::require(r5g6b5_to_rgba8(0x001F) == std::array<uint8_t, 4>{255, 0, 0, 255}, "R5G6B5 red = low 5 bits");
    test::require(r5g6b5_to_rgba8(0x07E0) == std::array<uint8_t, 4>{0, 255, 0, 255}, "R5G6B5 green = middle 6 bits");
    test::require(r5g6b5_to_rgba8(0xF800) == std::array<uint8_t, 4>{0, 0, 255, 255}, "R5G6B5 blue = high 5 bits");
    test::require(r5g6b5_to_rgba8(0x0000) == std::array<uint8_t, 4>{0, 0, 0, 255} &&
                      r5g6b5_to_rgba8(0xFFFF) == std::array<uint8_t, 4>{255, 255, 255, 255},
                  "R5G6B5 extremes");
    // mid values: 5-bit 16 -> 132, 6-bit 32 -> 130
    test::require(r5g6b5_to_rgba8(16u | (32u << 5) | (16u << 11)) == std::array<uint8_t, 4>{132, 130, 132, 255},
                  "R5G6B5 bit replication");
}

int main() {
    test_comp_sel_replicate();
    test_array_slice_swizzle();
    test_array_slices();
    test_format_table();
    test_pack_is_zero_for_legacy();
    test_texel_conversion();
    test_sampler_decode();
    test_lod_clamp_and_key();
    test_mip_layout();
    test_r4g4_r5g6b5_texels();
    return 0;
}

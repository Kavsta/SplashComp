// wwhd4 NWIIU_POLY_OFFSET: GX2 polygon offset -> pipeline depth bias (Cemu:
// constant = FRONT_OFFSET, slope = FRONT_SCALE / 16, clamp; front only),
// D16 -> D32F constant units, and the pipeline-key packing. Synthetic data.
#include "runtime/gx2_poly_offset.h"
#include "test_support.h"

#include <bit>
#include <cstdio>

namespace {
using namespace nwii::runtime;

void test_reg_decode() {
    // GX2InitPolygonOffsetReg(frontOffset 2, frontScale 1.5, backOffset 3, backScale 0.5, clamp 0.01)
    const std::array<uint32_t, 5> w{std::bit_cast<uint32_t>(1.5f * 16.0f), std::bit_cast<uint32_t>(2.0f),
                                    std::bit_cast<uint32_t>(0.5f * 16.0f), std::bit_cast<uint32_t>(3.0f),
                                    std::bit_cast<uint32_t>(0.01f)};
    const auto o = poly_offset_from_reg(w);
    test::require(o.front_offset == 2.0f && o.front_scale == 1.5f && o.back_offset == 3.0f &&
                      o.back_scale == 0.5f && o.clamp == 0.01f,
                  "register words: scales stored x16, offsets / clamp as floats");
    const auto a = poly_offset_from_args(2.0f, 1.5f, 3.0f, 0.5f, 0.01f);
    test::require(a.front_offset == o.front_offset && a.front_scale == o.front_scale &&
                      a.clamp == o.clamp,
                  "GX2SetPolygonOffset args = the same values as the register form");
}

void test_host_bias() {
    const auto o = poly_offset_from_args(2.0f, 1.5f, 3.0f, 0.5f, 0.01f);
    test::require(!host_depth_bias(false, true, o), "gate off: no bias (old pipelines)");
    test::require(!host_depth_bias(true, false, o), "front offset disabled: no bias");
    const auto b = host_depth_bias(true, true, o);
    test::require(b && b->constant == 2.0f * kD16ToD32Units && b->slope == 1.5f && b->clamp == 0.01f,
                  "front values: constant in D32F units (x256), slope as is, clamp");
    test::require(!host_depth_bias(true, true, poly_offset_from_args(0, 0, 5, 5, 0)),
                  "zero front offset and scale: no bias (back values ignored, like Cemu)");
}

void test_key_packing() {
    const HostDepthBias b{512.0f, 1.5f, 0.01f};
    std::array<uint32_t, 7> words{0x11u, 0x22u, 0, 0, 0, 0, 0};  // targets 1-2 blend words stay
    test::require(pack_depth_bias(words, 3, b), "3 colour targets: packed");
    test::require(words[0] == 0x11u && words[1] == 0x22u, "real blend words untouched");
    const auto back = unpack_depth_bias(words, 3);
    test::require(back && *back == b, "round trip");
    test::require(!unpack_depth_bias(std::array<uint32_t, 7>{}, 1), "all-zero words: no bias (old keys)");
    std::array<uint32_t, 7> six{};
    test::require(!pack_depth_bias(six, 6, b) && six[4] == 0,
                  "6+ targets: the words are real blend words, nothing packed");
    test::require(!unpack_depth_bias(words, 6), "6+ targets never read as a bias");
    test::require(pack_depth_bias(six, kPolyOffsetMaxTargets, b), "5 targets: still free");
}

void test_gate() {
    poly_offset_set_for_test(1);
    test::require(poly_offset_enabled(), "override on");
    poly_offset_set_for_test(0);
    test::require(!poly_offset_enabled(), "override off");
    poly_offset_set_for_test(-1);
}

}  // namespace

int main() {
    test_reg_decode();
    test_host_bias();
    test_key_packing();
    test_gate();
    std::puts("gx2_poly_offset_test ok");
    return 0;
}

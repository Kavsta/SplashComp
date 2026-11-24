#include "runtime/gx2_raster_state.h"
#include "runtime/gx2_state_regs.h"
#include "test_support.h"

namespace {
using namespace nwii::runtime;

// Pack the arguments of GX2SetDepthStencilControl back into DB_DEPTH_CONTROL
// the way the hardware register is laid out (independent of the decoder).
uint32_t pack_db_depth_control(const std::array<uint32_t, 13>& a) {
    return a[3] | (a[0] << 1) | (a[1] << 2) | (a[2] << 4) | (a[4] << 7) |
           (a[5] << 8) | (a[8] << 11) | (a[6] << 14) | (a[7] << 17) |
           (a[9] << 20) | (a[12] << 23) | (a[10] << 26) | (a[11] << 29);
}

void test_depth_stencil_roundtrip() {
    // depth test + write, LEQUAL (3), no stencil: DB_DEPTH_CONTROL = 0x36
    const auto a = decode_depth_stencil_reg(0x36);
    test::require(a[0] == 1 && a[1] == 1 && a[2] == 3 && a[3] == 0 && a[4] == 0,
                  "z test+write LEQUAL");
    // full stencil with separate back face
    const std::array<uint32_t, 13> args{1, 0, 2, 1, 1, 4, 2, 3, 1, 6, 5, 7, 4};
    test::require(decode_depth_stencil_reg(pack_db_depth_control(args)) == args,
                  "register round trip");
    // feeds decode_raster_state: test on, write off, EQUAL
    const auto z = decode_depth_stencil_reg(0x22);  // z enable, func 2
    const auto state = decode_raster_state(
        z, std::array<uint32_t, 6>{}, std::array<uint32_t, 9>{}, 0xF, true);
    test::require(state.has_depth && state.depth_test && !state.depth_write &&
                      state.depth_func == 2,
                  "decoded register drives the raster state");
    // all zero register = depth off (what a stale state used to show)
    const auto off = decode_raster_state(decode_depth_stencil_reg(0),
                                         std::array<uint32_t, 6>{},
                                         std::array<uint32_t, 9>{}, 0xF, true);
    test::require(!off.has_depth, "zero register has no depth attachment");
}

void test_depth_only() {
    const auto a = depth_only_to_depth_stencil(1, 2, 9);
    test::require(a[0] == 1 && a[1] == 1 && a[2] == 1 && a[3] == 0, "depth only args");
    test::require(depth_only_to_depth_stencil(0, 0, 3)[0] == 0, "test off");
}

void test_polygon_control() {
    // cull back (bit 1), CW front face (bit 2)
    const auto p = decode_polygon_control_reg(0x6);
    test::require(p[0] == 1 && p[1] == 0 && p[2] == 1, "front CW, cull back");
    const auto raster = decode_raster_state(
        std::array<uint32_t, 13>{}, std::array<uint32_t, 6>{}, p, 0xF, false);
    test::require(raster.cull == 2 && raster.front_cw && !raster.cull_all,
                  "feeds the raster state");
    test::require(decode_polygon_control_reg(0x3)[1] == 1 &&
                      decode_polygon_control_reg(0x3)[2] == 1,
                  "both faces culled");
    test::require(decode_polygon_control_reg(1u << 13)[8] == 1, "offset para");
    const auto c = cull_only_to_polygon_control(1, 0, 5);
    test::require(c[0] == 1 && c[1] == 0 && c[2] == 1, "cull only args");
}

void test_alpha_and_stencil() {
    test::require(decode_alpha_test_reg(0x0E) == AlphaTestRegs{1, 6},
                  "alpha enable + GEQUAL");
    test::require(decode_alpha_test_reg(0x06) == AlphaTestRegs{0, 6},
                  "alpha disabled");
    const auto s = decode_stencil_mask_reg(0x00FFFF05, 0x00AA5509);
    test::require(s[0] == 0xFF && s[1] == 0xFF && s[2] == 5 && s[3] == 0x55 &&
                      s[4] == 0xAA && s[5] == 9,
                  "stencil ref/mask/write");
}

void test_gate() {
    test::require(!state_regs_enabled(nullptr) && !state_regs_enabled("0") &&
                      state_regs_enabled("1"),
                  "gate parsing");
}
}  // namespace

int main() {
    test_depth_stencil_roundtrip();
    test_depth_only();
    test_polygon_control();
    test_alpha_and_stencil();
    test_gate();
    return 0;
}

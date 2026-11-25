#include "runtime/gx2_raster_state.h"
#include "test_support.h"

namespace {
using namespace nwii::runtime;

// GX2 default state (apply_default_state in gx2_runtime.cpp)
const std::array<uint32_t, 13> kDefaultDs{1, 1, 1, 0, 0, 7, 2, 2, 2, 7, 2, 2, 2};
const std::array<uint32_t, 6> kDefaultMask{0xFF, 0xFF, 1, 0xFF, 0xFF, 1};
const std::array<uint32_t, 9> kDefaultPoly{0, 0, 0, 0, 2, 2, 0, 0, 0};

void test_depth_decode() {
    auto s = decode_raster_state(kDefaultDs, kDefaultMask, kDefaultPoly, 0xF, true);
    test::require(s.has_depth && s.depth_test && s.depth_write && s.depth_func == 1,
                  "default: depth test+write, LESS");
    test::require(!s.stencil_test && s.stencil_write_mask == 0,
                  "stencil off clears ops and write mask");
    test::require(sdl_compare_op_value(s.depth_func) == 2, "LESS -> SDL LESS (2)");
    test::require(sdl_compare_op_value(7) == 8 && sdl_compare_op_value(0) == 1,
                  "ALWAYS -> 8, NEVER -> 1");

    auto no_buffer = decode_raster_state(kDefaultDs, kDefaultMask, kDefaultPoly, 0xF, false);
    test::require(!no_buffer.has_depth && !no_buffer.depth_test && !no_buffer.depth_write,
                  "no depth buffer bound: no depth state");

    auto ds = kDefaultDs;
    ds[0] = 0;  // test off: write must not survive, func ALWAYS
    auto off = decode_raster_state(ds, kDefaultMask, kDefaultPoly, 0xF, true);
    test::require(!off.has_depth && !off.depth_write && off.depth_func == 7,
                  "depth test off and no stencil: no attachment, no write");

    ds = kDefaultDs;
    ds[1] = 0;  // test on, write off (transparent pass)
    auto ro = decode_raster_state(ds, kDefaultMask, kDefaultPoly, 0xF, true);
    test::require(ro.has_depth && ro.depth_test && !ro.depth_write, "read-only depth");

    ds = kDefaultDs;
    ds[0] = 0; ds[3] = 1;  // stencil only
    ds[5] = 2; ds[6] = 2; ds[7] = 0; ds[8] = 0;  // EQUAL, REPLACE pass
    auto st = decode_raster_state(ds, kDefaultMask, kDefaultPoly, 0xF, true);
    test::require(st.has_depth && st.stencil_test && !st.depth_test && st.front.func == 2 &&
                      st.front.pass == 2,
                  "stencil-only needs the attachment");
    test::require(st.back == st.front, "no separate back stencil: back mirrors front");
    ds[4] = 1; ds[9] = 5; ds[10] = 1; ds[11] = 1; ds[12] = 1;
    st = decode_raster_state(ds, kDefaultMask, kDefaultPoly, 0xF, true);
    test::require(st.back.func == 5 && st.back.pass == 1 && st.front.func == 2,
                  "separate back stencil");
    test::require(sdl_stencil_op_value(0) == 1 && sdl_stencil_op_value(7) == 8,
                  "stencil op mapping KEEP..DECR_WRAP -> 1..8");
}

void test_cull_mask() {
    auto poly = kDefaultPoly;
    poly[0] = 1; poly[2] = 1;
    auto s = decode_raster_state(kDefaultDs, kDefaultMask, poly, 0xA, true);
    test::require(s.front_cw && s.cull == 2 && !s.cull_all, "CW front, cull back");
    test::require(s.color_mask == 0xA, "write mask nibble 0");
    poly[1] = 1;
    s = decode_raster_state(kDefaultDs, kDefaultMask, poly, 0xF, true);
    test::require(s.cull_all, "cull both = nothing drawn");
    poly = {0, 1, 0, 0, 2, 2, 0, 0, 0};
    s = decode_raster_state(kDefaultDs, kDefaultMask, poly, 0xFFFFFFF0u, true);
    test::require(s.cull == 1 && s.color_mask == 0, "cull front; target 0 mask 0 (depth-only pass)");
}

void test_key_roundtrip() {
    auto ds = kDefaultDs;
    ds[3] = 1; ds[4] = 1; ds[5] = 3; ds[6] = 4; ds[7] = 5; ds[8] = 6;
    ds[9] = 2; ds[10] = 7; ds[11] = 1; ds[12] = 3;
    auto poly = kDefaultPoly;
    poly[0] = 1; poly[1] = 1;
    auto mask = kDefaultMask;
    mask[0] = 0x0F; mask[1] = 0xF0;
    const auto s = decode_raster_state(ds, mask, poly, 0x9, true);
    const uint64_t key = pack_raster_key(s);
    test::require((key >> 63) == 1, "bit 63 marks the key active");
    const auto back = unpack_raster_key(key);
    test::require(back.has_value() && *back == s, "pack/unpack round trip");
    test::require(!unpack_raster_key(0).has_value(), "0 = legacy pipeline");
    auto other = s;
    other.depth_func = 3;
    test::require(pack_raster_key(other) != key, "different func, different key");
    other = s;
    other.color_mask = 0;
    test::require(pack_raster_key(other) != key, "different mask, different key");
}

void test_viewport_scissor() {
    const std::array<uint32_t, 6> full{
        std::bit_cast<uint32_t>(0.0f), std::bit_cast<uint32_t>(0.0f),
        std::bit_cast<uint32_t>(1280.0f), std::bit_cast<uint32_t>(720.0f),
        std::bit_cast<uint32_t>(0.0f), std::bit_cast<uint32_t>(1.0f)};
    test::require(!decode_viewport(true, full, 1280, 720).has_value(),
                  "full-target viewport is the SDL default");
    test::require(!decode_viewport(false, full, 1280, 720).has_value(), "unset");
    auto half = full;
    half[2] = std::bit_cast<uint32_t>(640.0f);
    const auto v = decode_viewport(true, half, 1280, 720);
    test::require(v && v->rect.w == 640.0f && v->max_depth == 1.0f, "half-width viewport");
    auto depth = full;
    depth[4] = std::bit_cast<uint32_t>(0.25f);
    depth[5] = std::bit_cast<uint32_t>(0.75f);
    const auto vd = decode_viewport(true, depth, 1280, 720);
    test::require(vd && vd->min_depth == 0.25f && vd->max_depth == 0.75f, "depth range");
    // pmfix2: viewport larger than / offset outside the target is clamped
    auto big = full;
    big[2] = std::bit_cast<uint32_t>(2048.0f);
    big[3] = std::bit_cast<uint32_t>(1024.0f);
    test::require(!decode_viewport(true, big, 1280, 720).has_value(),
                  "oversize viewport clamps to the full target");
    auto off = full;
    off[0] = std::bit_cast<uint32_t>(-100.0f);
    off[2] = std::bit_cast<uint32_t>(1000.0f);
    const auto vo = decode_viewport(true, off, 1280, 720);
    test::require(vo && vo->rect.x == 0.0f && vo->rect.w == 900.0f &&
                      vo->rect.x + vo->rect.w <= 1280.0f,
                  "negative-origin viewport is clipped to the target");
    auto bad = full;
    bad[3] = std::bit_cast<uint32_t>(0.0f);
    test::require(!decode_viewport(true, bad, 1280, 720).has_value(), "zero height ignored");

    test::require(!decode_scissor(true, {0, 0, 1280, 720}, 1280, 720).has_value(), "full scissor");
    test::require(!decode_scissor(true, {0, 0, 8192, 8192}, 1280, 720).has_value(),
                  "oversize scissor clamps to the full target");
    const auto sc = decode_scissor(true, {100, 50, 300, 200}, 1280, 720);
    test::require(sc && sc->x == 100 && sc->y == 50 && sc->w == 300 && sc->h == 200, "rect");
    const auto edge = decode_scissor(true, {1200, 700, 300, 200}, 1280, 720);
    test::require(edge && edge->w == 80 && edge->h == 20, "clamped at the far edge");
    const auto empty = decode_scissor(true, {2000, 0, 10, 10}, 1280, 720);
    test::require(empty && empty->w == 0, "fully outside = empty");
    const auto zero = decode_scissor(true, {0, 0, 0, 100}, 1280, 720);
    test::require(zero && zero->w == 0, "zero width = empty");
    test::require(vertex_zmode_value(false) == 1.0f && vertex_zmode_value(true) == 0.0f,
                  "GL-style clip needs the z remap, half-Z does not");
}

void test_depth_clear() {
    const auto both = decode_depth_clear(1.0f, 0, 3);
    test::require(both.depth && both.stencil && both.depth_value == 1.0f, "flags 3");
    const auto d = decode_depth_clear(0.5f, 7, 1);
    test::require(d.depth && !d.stencil, "depth only");
    const auto s = decode_depth_clear(0.0f, 9, 2);
    test::require(!s.depth && s.stencil && s.stencil_value == 9, "stencil only");
    const auto m = merge_depth_clear(d, s);
    test::require(m.depth && m.stencil && m.depth_value == 0.5f && m.stencil_value == 9,
                  "partial clears merge");
    const auto later = merge_depth_clear(both, decode_depth_clear(0.25f, 0, 1));
    test::require(later.depth_value == 0.25f && later.stencil && later.stencil_value == 0,
                  "newer depth clear wins, older stencil kept");
    test::require(decode_depth_clear(std::nanf(""), 0, 1).depth_value == 1.0f, "NaN -> 1");
    test::require(!decode_depth_clear(1.0f, 0, 0).pending(), "no flags = nothing pending");
    test::require(fresh_depth_clear().pending(), "new depth texture starts cleared");
}

void test_clear_route() {
    test::require(route_clear(true, true) == ClearRoute::gpu_deferred, "GPU-resident: GPU clear");
    test::require(route_clear(true, false) == ClearRoute::guest_fill, "not resident: RAM");
    test::require(route_clear(false, true) == ClearRoute::guest_fill, "gate off: RAM");
    test::require(!raster_state_enabled(nullptr) && !raster_state_enabled("0") &&
                      raster_state_enabled("1"),
                  "gate parse");
}
}  // namespace

int main() {
    test_depth_decode();
    test_cull_mask();
    test_key_roundtrip();
    test_viewport_scissor();
    test_depth_clear();
    test_clear_route();
    return 0;
}

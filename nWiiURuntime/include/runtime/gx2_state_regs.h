#pragma once

// pmfix F4 (gate NWIIU_STATE_REGS, default off): the register-struct variants
// of the GX2 state setters. Color Splash sets its per-draw render state with
// GX2SetDepthStencilControlReg / GX2SetPolygonControlReg / GX2SetAlphaTestReg /
// GX2SetStencilMaskReg (75k calls in 1000 swaps) and GX2SetDepthOnlyControl /
// GX2SetCullOnlyControl; the runtime used to ignore the Reg forms (no-op list)
// and never fed the "Only" forms to the renderer, so depth test, cull, alpha
// test and stencil state stayed at whatever the last non-Reg call left
// (VISUAL_TRACE v2 showed ds=0,0,7 / pc=0,0,0 for the whole G-buffer pass).
// These decoders turn the Latte register words into the argument layout of
// the non-Reg setters, which decode_raster_state() already consumes.
// Register layouts: R6xx/Latte DB_DEPTH_CONTROL, PA_SU_SC_MODE_CNTL,
// SX_ALPHA_TEST_CONTROL, DB_STENCILREFMASK(_BF).

#include <array>
#include <cstdint>

namespace nwii::runtime {

inline bool state_regs_enabled(const char* value) {
    return value != nullptr && value[0] != '\0' && value[0] != '0';
}

// DB_DEPTH_CONTROL -> GX2SetDepthStencilControl args (13):
// depthTest, depthWrite, depthFunc, stencilTest, backStencil,
// front func/zpass/zfail/fail, back func/zpass/zfail/fail.
// bits: 0 STENCIL_ENABLE, 1 Z_ENABLE, 2 Z_WRITE_ENABLE, 4-6 ZFUNC,
// 7 BACKFACE_ENABLE, 8-10 STENCILFUNC, 11-13 STENCILFAIL, 14-16 STENCILZPASS,
// 17-19 STENCILZFAIL, 20-22 STENCILFUNC_BF, 23-25 STENCILFAIL_BF,
// 26-28 STENCILZPASS_BF, 29-31 STENCILZFAIL_BF.
constexpr std::array<uint32_t, 13> decode_depth_stencil_reg(uint32_t reg) {
    return {(reg >> 1) & 1u,  (reg >> 2) & 1u,  (reg >> 4) & 7u,
            reg & 1u,         (reg >> 7) & 1u,
            (reg >> 8) & 7u,  (reg >> 14) & 7u, (reg >> 17) & 7u, (reg >> 11) & 7u,
            (reg >> 20) & 7u, (reg >> 26) & 7u, (reg >> 29) & 7u, (reg >> 23) & 7u};
}

// GX2SetDepthOnlyControl(depthTest, depthWrite, depthFunc): stencil disabled.
constexpr std::array<uint32_t, 13> depth_only_to_depth_stencil(uint32_t test,
                                                               uint32_t write,
                                                               uint32_t func) {
    return {test != 0 ? 1u : 0u, write != 0 ? 1u : 0u, func & 7u, 0, 0,
            7, 0, 0, 0, 7, 0, 0, 0};
}

// PA_SU_SC_MODE_CNTL -> GX2SetPolygonControl args (9): frontFace (1 = CW),
// cullFront, cullBack, polyMode, polyModeFront, polyModeBack, offsetFront,
// offsetBack, offsetPara. bits: 0 CULL_FRONT, 1 CULL_BACK, 2 FACE,
// 3-4 POLY_MODE, 5-7 POLYMODE_FRONT_PTYPE, 8-10 POLYMODE_BACK_PTYPE,
// 11 POLY_OFFSET_FRONT_ENABLE, 12 POLY_OFFSET_BACK_ENABLE, 13 POLY_OFFSET_PARA_ENABLE.
constexpr std::array<uint32_t, 9> decode_polygon_control_reg(uint32_t reg) {
    return {(reg >> 2) & 1u, reg & 1u, (reg >> 1) & 1u, (reg >> 3) & 3u,
            (reg >> 5) & 7u, (reg >> 8) & 7u, (reg >> 11) & 1u,
            (reg >> 12) & 1u, (reg >> 13) & 1u};
}

// GX2SetCullOnlyControl(frontFace, cullFront, cullBack).
constexpr std::array<uint32_t, 9> cull_only_to_polygon_control(uint32_t front_face,
                                                               uint32_t cull_front,
                                                               uint32_t cull_back) {
    return {front_face != 0 ? 1u : 0u, cull_front != 0 ? 1u : 0u,
            cull_back != 0 ? 1u : 0u, 0, 0, 0, 0, 0, 0};
}

// SX_ALPHA_TEST_CONTROL: bits 0-2 ALPHA_FUNC, 3 ALPHA_TEST_ENABLE,
// 8 ALPHA_TEST_BYPASS. Returns {enable, func} as GX2SetAlphaTest takes them.
struct AlphaTestRegs {
    uint32_t enable{};
    uint32_t func{};
    bool operator==(const AlphaTestRegs&) const = default;
};
constexpr AlphaTestRegs decode_alpha_test_reg(uint32_t control) {
    return {(control >> 3) & 1u, control & 7u};
}

// DB_STENCILREFMASK (+_BF): STENCILREF 0-7, STENCILMASK 8-15,
// STENCILWRITEMASK 16-23 -> GX2SetStencilMask args:
// {frontMask, frontWriteMask, frontRef, backMask, backWriteMask, backRef}.
constexpr std::array<uint32_t, 6> decode_stencil_mask_reg(uint32_t front,
                                                          uint32_t back) {
    return {(front >> 8) & 0xFFu, (front >> 16) & 0xFFu, front & 0xFFu,
            (back >> 8) & 0xFFu,  (back >> 16) & 0xFFu,  back & 0xFFu};
}

}  // namespace nwii::runtime

// pmharden: these tests use assert(); keep it live in Release (-DNDEBUG) builds.
#undef NDEBUG
// tphd-gx2: the gx2 imports Twilight Princess HD needs that no other title used
// (clear values, swap/timeout/misc queries, TV gamma, AA mode, GX2R allocator,
// GX2CopySurfaceEx, the tiling aperture) and the Cafe EABI stack-argument gate
// (NWIIU_EABI_STACK_ARGS). Synthetic data only.
#include "runtime/cafe_runtime.h"
#include "runtime/executor.h"
#include "runtime/gx2_runtime.h"
#include "runtime/latte_surface.h"
#include "runtime/latte_tiling.h"
#include "test_support.h"

#include <array>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace {
using nwii::runtime::CafeRuntime;
using nwii::runtime::CPUContext;
using nwii::runtime::ExecutionImage;
using nwii::runtime::Executor;
using nwii::runtime::ImportTarget;
using nwii::runtime::StopCategory;

constexpr uint32_t kReturn = 0x02000000;
constexpr uint32_t kImportBase = 0xC0001000;
constexpr uint32_t kData = 0x10000000;  // 1 MB scratch
constexpr uint32_t kDataSize = 0x100000;
constexpr uint32_t kStack = 0x10080000;

// The 98 gx2 imports of Twilight Princess HD EU v81 (Zelda.rpx import table).
const std::vector<std::string> kTphdGx2 = {
    "GX2AllocateTilingApertureEx", "GX2CalcColorBufferAuxInfo", "GX2CalcDRCSize",
    "GX2CalcDepthBufferHiZInfo", "GX2CalcFetchShaderSizeEx", "GX2CalcSurfaceSizeAndAlignment",
    "GX2CalcTVSize", "GX2ClearBuffersEx", "GX2ClearColor", "GX2ClearDepthStencilEx",
    "GX2ConvertDepthBufferToTextureSurface", "GX2CopyColorBufferToScanBuffer", "GX2CopySurface",
    "GX2CopySurfaceEx", "GX2DebugTagUserString", "GX2DebugTagUserStringVA", "GX2DrawDone",
    "GX2DrawEx", "GX2DrawIndexedEx", "GX2Flush", "GX2FreeTilingAperture", "GX2GetGPUTimeout",
    "GX2GetMiscParam", "GX2GetSurfaceFormatBits", "GX2GetSurfaceSwizzle", "GX2GetSwapInterval",
    "GX2GetSwapStatus", "GX2Init", "GX2InitColorBufferRegs", "GX2InitDepthBufferHiZEnable",
    "GX2InitDepthBufferRegs", "GX2InitFetchShaderEx", "GX2InitSampler", "GX2InitSamplerClamping",
    "GX2InitSamplerLOD", "GX2InitSamplerXYFilter", "GX2InitSamplerZMFilter", "GX2InitTextureRegs",
    "GX2Invalidate", "GX2PrintGPUStatus", "GX2RGetDebugOptions", "GX2RSetAllocator",
    "GX2SetAAMode", "GX2SetAlphaTest", "GX2SetAlphaToMask", "GX2SetAttribBuffer",
    "GX2SetBlendControl", "GX2SetClearDepth", "GX2SetClearStencil", "GX2SetColorBuffer",
    "GX2SetColorControl", "GX2SetContextState", "GX2SetCullOnlyControl", "GX2SetDRCBuffer",
    "GX2SetDRCEnable", "GX2SetDRCGamma", "GX2SetDepthBuffer", "GX2SetDepthOnlyControl",
    "GX2SetDepthStencilControl", "GX2SetFetchShader", "GX2SetHiStencilInfo", "GX2SetLineWidth",
    "GX2SetMaxTessellationLevel", "GX2SetMinTessellationLevel", "GX2SetMiscParam",
    "GX2SetPixelSampler", "GX2SetPixelShader", "GX2SetPixelTexture", "GX2SetPixelUniformBlock",
    "GX2SetPixelUniformReg", "GX2SetPolygonControl", "GX2SetPolygonOffset",
    "GX2SetPrimitiveRestartIndex", "GX2SetRasterizerClipControl", "GX2SetScissor",
    "GX2SetShaderModeEx", "GX2SetSpecialState", "GX2SetStencilMask", "GX2SetStreamOutEnable",
    "GX2SetSurfaceSwizzle", "GX2SetSwapInterval", "GX2SetTVBuffer", "GX2SetTVEnable",
    "GX2SetTVGamma", "GX2SetTargetChannelMasks", "GX2SetTessellation", "GX2SetVertexShader",
    "GX2SetVertexUniformBlock", "GX2SetVertexUniformReg", "GX2SetViewport",
    "GX2SetupContextStateEx", "GX2Shutdown", "GX2SurfaceIsCompressed", "GX2SwapScanBuffers",
    "GX2TempDumpResources", "GX2TempGetGPUVersion", "GX2TempGetResourceCount", "GX2WaitForVsync"};

struct Rig {
    ExecutionImage image;
    std::unique_ptr<CafeRuntime> runtime;
    std::unique_ptr<Executor> executor;
    std::vector<std::string> names;

    explicit Rig(const std::vector<std::string>& imports) : names(imports) {
        constexpr std::array<uint8_t, 4> branch{0x48, 0, 0, 0};
        image.memory.map(kReturn, branch.size(), {true, false, true}, branch);
        image.memory.map(kData, kDataSize, {true, true, false});
        for (size_t i = 0; i < imports.size(); ++i) {
            image.imports.emplace(kImportBase + static_cast<uint32_t>(i) * 4,
                                  ImportTarget{"gx2", imports[i]});
        }
        runtime = std::make_unique<CafeRuntime>(image);
        executor = std::make_unique<Executor>(image);
        runtime->register_imports(*executor);
    }
    uint32_t at(const std::string& name) const {
        for (size_t i = 0; i < names.size(); ++i) {
            if (names[i] == name) return kImportBase + static_cast<uint32_t>(i) * 4;
        }
        test::require(false, "import in rig");
        return 0;
    }
    CPUContext cpu_for(const std::string& name, std::array<uint32_t, 8> args = {}, double f1 = 0.0) {
        CPUContext cpu;
        cpu.pc = at(name);
        cpu.lr = kReturn;
        cpu.gpr[1] = kStack;
        for (size_t i = 0; i < args.size(); ++i) cpu.gpr[3 + i] = args[i];
        cpu.fpr[1][0] = std::bit_cast<uint64_t>(f1);
        return cpu;
    }
    StopCategory run(CPUContext& cpu) { return executor->run(cpu, 1).category; }
    uint32_t r32(uint32_t a) { return image.memory.read32(a, 0); }
    void w32(uint32_t a, uint32_t v) { image.memory.write32(a, v, 0); }
    const nwii::runtime::Gx2State& state() { return runtime->gx2().state(); }
};

void test_every_tphd_gx2_import_is_bound() {
    test::require(kTphdGx2.size() == 98, "98 TPHD gx2 imports listed");
    Rig rig(kTphdGx2);
    for (const auto& name : kTphdGx2) {
        auto cpu = rig.cpu_for(name, {kData + 0x1000, 0, 0, kData + 0x2000, 0, 0, 0, 0});
        StopCategory category = StopCategory::guest_fault;
        try {
            category = rig.run(cpu);
        } catch (const std::exception&) {
            // a bound handler refusing junk arguments is fine here
        }
        if (category == StopCategory::missing_hle) {
            std::fprintf(stderr, "unbound gx2 import: %s\n", name.c_str());
        }
        test::require(category != StopCategory::missing_hle, "TPHD gx2 import has a handler");
    }
}

void test_clear_values_and_queries() {
    Rig rig({"GX2SetClearDepth", "GX2SetClearStencil", "GX2SetSwapInterval", "GX2GetSwapInterval",
             "GX2GetGPUTimeout", "GX2SetTVGamma", "GX2SetAAMode", "GX2SetMiscParam",
             "GX2GetMiscParam", "GX2TempGetResourceCount", "GX2RGetDebugOptions",
             "GX2RSetAllocator", "GX2PrintGPUStatus", "GX2TempDumpResources",
             "GX2SetHiStencilInfo"});
    constexpr uint32_t depth = kData + 0x100;
    rig.w32(depth + 0x8C, 0x77);
    auto c = rig.cpu_for("GX2SetClearDepth", {depth}, 0.25);
    test::require(rig.run(c) == StopCategory::instruction_budget &&
                      rig.r32(depth + 0x88) == std::bit_cast<uint32_t>(0.25f) &&
                      rig.r32(depth + 0x8C) == 0x77,
                  "GX2SetClearDepth writes only the depth clear value");
    c = rig.cpu_for("GX2SetClearStencil", {depth, 0x1A5});
    test::require(rig.run(c) == StopCategory::instruction_budget && rig.r32(depth + 0x8C) == 0xA5 &&
                      rig.r32(depth + 0x88) == std::bit_cast<uint32_t>(0.25f),
                  "GX2SetClearStencil writes only the 8-bit stencil clear value");
    c = rig.cpu_for("GX2SetSwapInterval", {2});
    rig.run(c);
    c = rig.cpu_for("GX2GetSwapInterval");
    test::require(rig.run(c) == StopCategory::instruction_budget && c.gpr[3] == 2,
                  "GX2GetSwapInterval returns the interval set last");
    c = rig.cpu_for("GX2GetGPUTimeout");
    test::require(rig.run(c) == StopCategory::instruction_budget && c.gpr[3] == 0x3E8,
                  "GX2GetGPUTimeout returns 1000 (Cemu)");
    c = rig.cpu_for("GX2SetTVGamma", {}, 1.5);
    rig.run(c);
    test::require(rig.state().tv_gamma.valid &&
                      rig.state().tv_gamma.args[0] == std::bit_cast<uint32_t>(1.5f),
                  "GX2SetTVGamma records the gamma (f1)");
    c = rig.cpu_for("GX2SetAAMode", {1});
    rig.run(c);
    test::require(rig.state().aa_mode == 1, "GX2SetAAMode records the mode");
    c = rig.cpu_for("GX2SetMiscParam", {1, 2});
    rig.run(c);
    test::require(c.gpr[3] == 1 && rig.state().misc_params[1] == 2, "GX2SetMiscParam hang response");
    c = rig.cpu_for("GX2SetMiscParam", {1, 3});
    rig.run(c);
    test::require(c.gpr[3] == 0 && rig.state().misc_params[1] == 2, "GX2SetMiscParam refuses a bad response");
    c = rig.cpu_for("GX2SetMiscParam", {0, 5});
    rig.run(c);
    test::require(c.gpr[3] == 0 && rig.state().misc_params[0] == 0, "GX2SetMiscParam: hang state is read only");
    c = rig.cpu_for("GX2SetMiscParam", {2, 600});
    rig.run(c);
    c = rig.cpu_for("GX2GetMiscParam", {2});
    rig.run(c);
    test::require(c.gpr[3] == 600, "GX2GetMiscParam returns the stored value");
    c = rig.cpu_for("GX2GetMiscParam", {9});
    rig.run(c);
    test::require(c.gpr[3] == 0xFFFFFFFFu, "GX2GetMiscParam: unknown param = -1");
    for (const char* name : {"GX2TempGetResourceCount", "GX2RGetDebugOptions"}) {
        c = rig.cpu_for(name, {0x1234});
        test::require(rig.run(c) == StopCategory::instruction_budget && c.gpr[3] == 0,
                      "resource count / debug options are 0");
    }
    c = rig.cpu_for("GX2RSetAllocator", {0x02001000, 0x02002000});
    rig.run(c);
    test::require(rig.state().gx2r_allocator.valid && rig.state().gx2r_allocator.args[0] == 0x02001000 &&
                      rig.state().gx2r_allocator.args[1] == 0x02002000,
                  "GX2RSetAllocator stores the pair");
    for (const char* name : {"GX2PrintGPUStatus", "GX2TempDumpResources", "GX2SetHiStencilInfo"}) {
        c = rig.cpu_for(name, {kData});
        test::require(rig.run(c) == StopCategory::instruction_budget, "debug / hi-stencil calls return");
    }
}

// a linear RGBA8 GX2Surface (tile mode 1) at `desc`, image at `image`
void put_surface(Rig& rig, uint32_t desc, uint32_t image, uint32_t w, uint32_t h,
                 uint32_t mode = 1, uint32_t format = 0x1A) {
    for (uint32_t i = 0; i < 0x74; i += 4) rig.w32(desc + i, 0);
    rig.w32(desc + 0x00, 1);
    rig.w32(desc + 0x04, w);
    rig.w32(desc + 0x08, h);
    rig.w32(desc + 0x0C, 1);
    rig.w32(desc + 0x10, 1);
    rig.w32(desc + 0x14, format);
    rig.w32(desc + 0x24, image);
    rig.w32(desc + 0x30, mode);
    rig.w32(desc + 0x34, 0);
}

void test_copy_surface_ex_full_rect_copies() {
    Rig rig({"GX2CopySurfaceEx"});
    constexpr uint32_t src = kData + 0x100, dst = kData + 0x200;
    constexpr uint32_t src_img = kData + 0x10000, dst_img = kData + 0x20000;
    constexpr uint32_t rects = kData + 0x300, points = kData + 0x380;
    put_surface(rig, src, src_img, 64, 8);
    put_surface(rig, dst, dst_img, 64, 8);
    for (uint32_t d : {src, dst}) {
        rig.w32(d + 0x20, 64 * 8 * 4);
        rig.w32(d + 0x3C, 64);
    }
    for (uint32_t i = 0; i < 64 * 8; ++i) rig.w32(src_img + i * 4, 0xA0000000u | i);
    // a partial rect: skipped (Cemu), destination untouched
    rig.w32(rects + 0, 0);
    rig.w32(rects + 4, 0);
    rig.w32(rects + 8, 32);
    rig.w32(rects + 12, 8);
    rig.w32(points, 0);
    rig.w32(points + 4, 0);
    rig.w32(kStack + 8, points);
    auto c = rig.cpu_for("GX2CopySurfaceEx", {src, 0, 0, dst, 0, 0, 1, rects});
    test::require(rig.run(c) == StopCategory::instruction_budget && rig.r32(dst_img) == 0,
                  "GX2CopySurfaceEx skips a rect that does not cover the source");
    rig.w32(rects + 8, 64);
    rig.w32(points, 4);
    c = rig.cpu_for("GX2CopySurfaceEx", {src, 0, 0, dst, 0, 0, 1, rects});
    test::require(rig.run(c) == StopCategory::instruction_budget && rig.r32(dst_img) == 0,
                  "GX2CopySurfaceEx leaves the destination intact for an offset copy");
    rig.w32(points, 0);
    rig.w32(dst + 0x04, 128);
    c = rig.cpu_for("GX2CopySurfaceEx", {src, 0, 0, dst, 0, 0, 1, rects});
    test::require(rig.run(c) == StopCategory::instruction_budget && rig.r32(dst_img) == 0,
                  "GX2CopySurfaceEx does not scale a rectangle into a larger destination");
    rig.w32(dst + 0x04, 64);
    c = rig.cpu_for("GX2CopySurfaceEx", {src, 0, 0, dst, 0, 0, 1, rects});
    test::require(rig.run(c) == StopCategory::instruction_budget &&
                      rig.r32(dst_img) == 0xA0000000u && rig.r32(dst_img + (64 * 8 - 1) * 4) == 0xA00001FFu,
                  "GX2CopySurfaceEx with a full rect copies like GX2CopySurface");
}

// GX2CopySurface beyond the legacy RGBA8/RG8 level-0 path: an R8 surface and a
// mip-level source (the legacy path threw "unsupported GX2CopySurface layout").
void test_copy_surface_generic_formats_and_mips() {
    Rig rig({"GX2CopySurface"});
    {
        constexpr uint32_t src = kData + 0x100, dst = kData + 0x200;
        constexpr uint32_t src_img = kData + 0x10000, dst_img = kData + 0x20000;
        put_surface(rig, src, src_img, 64, 4, 1, 0x01);
        put_surface(rig, dst, dst_img, 64, 4, 1, 0x01);
        for (uint32_t d : {src, dst}) {
            rig.w32(d + 0x20, 64 * 4);
            rig.w32(d + 0x3C, 64);
        }
        for (uint32_t i = 0; i < 64; ++i) rig.w32(src_img + i * 4, 0x01020304u + i);
        auto c = rig.cpu_for("GX2CopySurface", {src, 0, 0, dst, 0, 0});
        test::require(rig.run(c) == StopCategory::instruction_budget &&
                          rig.r32(dst_img) == 0x01020304u && rig.r32(dst_img + 63 * 4) == 0x01020304u + 63,
                      "GX2CopySurface copies an R8 surface");
    }
    {
        // source: 64x32 RGBA8 2D thin1, two levels; copy level 1 (32x16) into a 32x16 level-0 surface
        constexpr uint32_t src = kData + 0x300, dst = kData + 0x400;
        constexpr uint32_t src_img = kData + 0x30000, src_mip = kData + 0x40000, dst_img = kData + 0x50000;
        put_surface(rig, src, src_img, 64, 32, 4);
        rig.w32(src + 0x10, 2);
        rig.w32(src + 0x20, 64 * 32 * 4);
        rig.w32(src + 0x2C, src_mip);
        rig.w32(src + 0x3C, 64);
        put_surface(rig, dst, dst_img, 32, 16, 4);
        rig.w32(dst + 0x20, 32 * 16 * 4);
        rig.w32(dst + 0x3C, 32);
        const auto l1 = nwii::runtime::latte_mip_level_layout(4, 0x1A, 64, 32, 1);
        const auto d0 = nwii::runtime::latte_mip_level_layout(4, 0x1A, 32, 16, 0);
        test::require(l1 && d0 && l1->width == 32 && l1->height == 16, "mip layout available");
        for (uint32_t i = 0; i < l1->size / 4; ++i) rig.w32(src_mip + i * 4, 0x50000000u | i);
        auto c = rig.cpu_for("GX2CopySurface", {src, 1, 0, dst, 0, 0});
        test::require(rig.run(c) == StopCategory::instruction_budget, "mip copy returns");
        bool ok = true;
        for (uint32_t y = 0; y < 16; ++y) {
            for (uint32_t x = 0; x < 32; ++x) {
                const uint32_t so = nwii::runtime::latte::tiled_offset(x, y, l1->pitch, l1->tile_mode, 0, 4);
                const uint32_t dofs = nwii::runtime::latte::tiled_offset(x, y, d0->pitch, d0->tile_mode, 0, 4);
                ok = ok && rig.r32(dst_img + dofs) == (0x50000000u | (so / 4));
            }
        }
        test::require(ok, "GX2CopySurface copies a source mip level element by element");
        // BC1 with mismatched block sizes is still refused
        put_surface(rig, src, src_img, 64, 32, 1, 0x31);
        put_surface(rig, dst, dst_img, 32, 16, 1, 0x31);
        rig.w32(src + 0x20, 16 * 8 * 8);
        rig.w32(dst + 0x20, 8 * 4 * 8);
        c = rig.cpu_for("GX2CopySurface", {src, 0, 0, dst, 0, 0});
        test::require(rig.run(c) == StopCategory::guest_fault, "BC copy with a scale is refused");
    }
}

// tphd-perf: a surface mapped every frame (TPHD's depth peek) through
// allocate / free pairs; the window must hold the current tiled bytes each
// time, also when NWIIU_APERTURE_FAST=1 reuses the previous result (ctest
// runs this binary with the gate off and on).
void test_tiling_aperture_repeat_sees_changes() {
    Rig rig({"GX2AllocateTilingApertureEx", "GX2FreeTilingAperture"});
    constexpr uint32_t desc = kData + 0x100, image = kData + 0x40000, outs = kData + 0x200;
    constexpr uint32_t w = 64, h = 32;
    put_surface(rig, desc, image, w, h, 4);
    rig.w32(desc + 0x20, w * h * 4);
    rig.w32(desc + 0x3C, w);
    rig.w32(desc + 0x34, 0x00000500);
    for (uint32_t i = 0; i < w * h; ++i) rig.w32(image + i * 4, 0xA0000000u | i);
    const auto check = [&](uint32_t frame, const char* what) {
        auto c = rig.cpu_for("GX2AllocateTilingApertureEx", {desc, 0, 0, 0, outs, outs + 4});
        test::require(rig.run(c) == StopCategory::instruction_budget, "allocate returns");
        const uint32_t window = rig.r32(outs + 4);
        bool ok = true;
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t t = nwii::runtime::latte::tiled_offset(x, y, w, 4, 0x500, 4);
                ok = ok && rig.r32(window + (y * w + x) * 4) == rig.r32(image + t);
            }
        }
        test::require(ok, what);
        c = rig.cpu_for("GX2FreeTilingAperture", {rig.r32(outs)});
        rig.run(c);
        static_cast<void>(frame);
    };
    check(0, "frame 0: window holds the detiled surface");
    check(1, "frame 1 (unchanged surface): same window bytes");
    rig.w32(image + 4 * 77, 0x12345678);  // one element changed between peeks
    check(2, "frame 2: the changed element is visible in the window");
    for (uint32_t i = 0; i < w * h; ++i) rig.w32(image + i * 4, 0x0F000000u ^ (i * 2654435761u));
    check(3, "frame 3: a rewritten surface is detiled again");
    check(4, "frame 4 (unchanged again): same window bytes");
    // a CPU write through the window is written back and seen by the next peek
    auto c = rig.cpu_for("GX2AllocateTilingApertureEx", {desc, 0, 0, 0, outs, outs + 4});
    rig.run(c);
    const uint32_t window = rig.r32(outs + 4);
    rig.w32(window + (9 * w + 3) * 4, 0xCAFEF00D);
    c = rig.cpu_for("GX2FreeTilingAperture", {rig.r32(outs)});
    rig.run(c);
    const uint32_t t = nwii::runtime::latte::tiled_offset(3, 9, w, 4, 0x500, 4);
    test::require(rig.r32(image + t) == 0xCAFEF00D, "window write reached the surface");
    check(5, "frame 5: the written-back element is in the next window");
}

void test_tiling_aperture_round_trip() {
    Rig rig({"GX2AllocateTilingApertureEx", "GX2FreeTilingAperture"});
    // 2D thin1 RGBA8 64x32 surface (pitch 64): tiled image filled with its own offsets
    constexpr uint32_t desc = kData + 0x100, image = kData + 0x40000, outs = kData + 0x200;
    constexpr uint32_t w = 64, h = 32;
    put_surface(rig, desc, image, w, h, 4);
    rig.w32(desc + 0x20, w * h * 4);
    rig.w32(desc + 0x3C, w);
    rig.w32(desc + 0x34, 0x00000300);  // bank/pipe swizzle 3
    for (uint32_t i = 0; i < w * h; ++i) rig.w32(image + i * 4, 0xC0000000u | i);
    auto c = rig.cpu_for("GX2AllocateTilingApertureEx", {desc, 0, 0, 0, outs, outs + 4});
    test::require(rig.run(c) == StopCategory::instruction_budget, "aperture allocate returns");
    const uint32_t handle = rig.r32(outs), window = rig.r32(outs + 4);
    test::require(handle == 0 && window == 0xE8000000u, "first aperture: handle 0 at 0xE8000000");
    // linear element (x, y) = the tiled element the address function names
    bool linear_ok = true;
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t t = nwii::runtime::latte::tiled_offset(x, y, w, 4, 0x300, 4);
            linear_ok = linear_ok && rig.r32(window + (y * w + x) * 4) == (0xC0000000u | (t / 4));
        }
    }
    test::require(linear_ok, "aperture holds the level detiled (row stride = pitch)");
    // a second window does not overlap the first
    auto c2 = rig.cpu_for("GX2AllocateTilingApertureEx", {desc, 0, 0, 0, outs + 8, outs + 12});
    rig.run(c2);
    test::require(rig.r32(outs + 8) == 1 && rig.r32(outs + 12) >= window + w * h * 4,
                  "second aperture gets the next handle and a separate window");
    // read-only free: surface untouched
    rig.w32(image, 0x11111111);  // GPU-side change after the peek must survive a read-only free
    c = rig.cpu_for("GX2FreeTilingAperture", {1});
    rig.run(c);
    test::require(rig.r32(image) == 0x11111111, "unchanged aperture is not written back");
    // CPU write through the window: written back tiled
    rig.w32(window + (5 * w + 7) * 4, 0xDEADBEEF);
    c = rig.cpu_for("GX2FreeTilingAperture", {0});
    rig.run(c);
    const uint32_t t = nwii::runtime::latte::tiled_offset(7, 5, w, 4, 0x300, 4);
    test::require(rig.r32(image + t) == 0xDEADBEEF, "changed aperture is retiled into the surface");
    // handles are free again; an invalid handle is ignored
    c = rig.cpu_for("GX2FreeTilingAperture", {7});
    test::require(rig.run(c) == StopCategory::instruction_budget, "invalid handle ignored");
    c = rig.cpu_for("GX2AllocateTilingApertureEx", {desc, 0, 0, 0, outs, outs + 4});
    rig.run(c);
    test::require(rig.r32(outs) == 0 && rig.r32(outs + 4) == 0xE8000000u, "freed handle and window reused");
    // unsupported layout (slice 1): zeroed window, never written back
    c = rig.cpu_for("GX2AllocateTilingApertureEx", {desc, 0, 1, 0, outs + 16, outs + 20});
    rig.run(c);
    const uint32_t z = rig.r32(outs + 20);
    test::require(rig.r32(outs + 16) == 1 && z != 0 && rig.r32(z) == 0, "unsupported layout: zeroed window");
    rig.w32(z, 0x55);
    const uint32_t before = rig.r32(image);
    c = rig.cpu_for("GX2FreeTilingAperture", {1});
    rig.run(c);
    test::require(rig.r32(image) == before, "unsupported layout window is not written back");
}

void stack_args_case(bool eabi) {
    // Default (unset) = EABI since upstream 203ec86; =0 keeps the legacy slot.
    if (eabi) unsetenv("NWIIU_EABI_STACK_ARGS");
    else setenv("NWIIU_EABI_STACK_ARGS", "0", 1);
    Rig rig({"GX2SetDepthStencilControl", "GX2SetPolygonControl"});
    // EABI slots r1+8.. hold the real arguments; r1+40.. hold caller locals
    for (uint32_t i = 0; i < 5; ++i) {
        rig.w32(kStack + 8 + i * 4, 10 + i);
        rig.w32(kStack + 40 + i * 4, 0x900 + i);
    }
    auto c = rig.cpu_for("GX2SetDepthStencilControl", {1, 1, 3, 1, 1, 2, 3, 4});
    test::require(rig.run(c) == StopCategory::instruction_budget, "depth-stencil control returns");
    const auto& ds = rig.state().depth_stencil.args;
    test::require(eabi ? (ds[8] == 10 && ds[12] == 14) : (ds[8] == 0x900 && ds[12] == 0x904),
                  eabi ? "default: arguments 9-13 from r1+8 (EABI)" : "=0: arguments 9-13 from r1+40 (legacy)");
    c = rig.cpu_for("GX2SetPolygonControl", {1, 0, 1, 0, 2, 2, 0, 0});
    rig.run(c);
    test::require(rig.state().polygon_control.args[8] == (eabi ? 10u : 0x900u),
                  "polygon control argument 9 follows the gate");
    unsetenv("NWIIU_EABI_STACK_ARGS");
}

void test_eabi_stack_args_gate() {
    stack_args_case(false);
    stack_args_case(true);
}

}  // namespace

int main() {
    test_every_tphd_gx2_import_is_bound();
    test_clear_values_and_queries();
    test_copy_surface_ex_full_rect_copies();
    test_copy_surface_generic_formats_and_mips();
    test_tiling_aperture_round_trip();
    test_tiling_aperture_repeat_sees_changes();
    test_eabi_stack_args_gate();
    std::printf("gx2_tphd_test: ok\n");
    return 0;
}

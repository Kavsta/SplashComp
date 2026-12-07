// pm31 (2026-12-07): NWIIU_EABI_STACK_ARGS, the Cafe (PPC EABI) slot of GX2
// import arguments 9 and later. A caller stores them in its outgoing parameter
// area at r1+8, r1+12, ... (every GX2SetDepthStencilControl /
// GX2SetPolygonControl call site of Color Splash, WWHD and TPHD does
// `stw rN, 8..24(r1)` before the bl); the legacy runtime read r1+40, i.e. the
// caller's own locals. Synthetic call frames only:
//  - unset / `1` / other values read arguments 9-13 from r1+8 (the default
//    since upstream 203ec86), `0` keeps the legacy r1+40;
//  - the decoded raster state (front stencil fail op, back-face ops) and its
//    pipeline-key word follow the slot that was read;
//  - the stack preflight covers exactly the slot that is read (fault address,
//    width, no state change);
//  - a display list recorded under either form replays the values the call
//    stored, on the generic and the gx2lean replay paths, even after the
//    caller's frame was overwritten.
#include "runtime/cafe_runtime.h"
#include "runtime/execution_image.h"
#include "runtime/executor.h"
#include "runtime/gx2_lean.h"
#include "runtime/gx2_raster_state.h"
#include "runtime/gx2_runtime.h"
#include "test_support.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <memory>
#include <string>

namespace {
using namespace nwii::runtime;
namespace gl = nwii::runtime::gx2lean;

constexpr uint32_t kReturn = 0x02000000;
constexpr uint32_t kImportBase = 0xC0000000;
constexpr uint32_t kFramePage = 0x10000000;  // 4 KB, read/write
constexpr uint32_t kSp = kFramePage + 0x800;  // r1 of the calling function
constexpr uint32_t kList = 0x30000000;        // display-list buffer

enum Import : uint32_t { kBegin, kEnd, kCall, kDepthStencil, kPolygon, kImportCount };
constexpr std::array<const char*, kImportCount> kNames{
    "GX2BeginDisplayListEx", "GX2EndDisplayList", "GX2CallDisplayList",
    "GX2SetDepthStencilControl", "GX2SetPolygonControl"};

// GX2SetDepthStencilControl(depthTest, depthWrite, depthFunc, stencilTest,
// backStencil, frontFunc, frontZPass, frontZFail | frontFail, backFunc,
// backZPass, backZFail, backFail): r3..r10 hold the first eight.
constexpr std::array<uint32_t, 8> kDsRegs{1, 1, 3, 1, 1, 7, 2, 0};
// The caller's real arguments 9-13 (EABI slots r1+8..r1+24): front fail
// INVERT(5), back func LEQUAL(3), back zpass ZERO(1), back zfail REPLACE(2),
// back fail INCR_WRAP(6).
constexpr std::array<uint32_t, 5> kEabiArgs{5, 3, 1, 2, 6};
// What sits at r1+40.. (the caller's locals): different low bits.
constexpr std::array<uint32_t, 5> kLocals{0x100, 0x101, 0x102, 0x103, 0x104};

struct Rig {
    ExecutionImage image;
    std::unique_ptr<CafeRuntime> runtime;
    std::unique_ptr<Executor> executor;

    // `stack_bytes` mapped at kFramePage (read/write); 0 = no frame page.
    Rig(const char* env, uint32_t stack_bytes = 0x1000, uint32_t stack_base = kFramePage) {
        if (env != nullptr) setenv("NWIIU_EABI_STACK_ARGS", env, 1);
        else unsetenv("NWIIU_EABI_STACK_ARGS");
        const std::array<uint8_t, 4> branch{0x48, 0, 0, 0};
        image.memory.map(kReturn, branch.size(), {true, false, true}, branch);
        if (stack_bytes != 0) image.memory.map(stack_base, stack_bytes, {true, true, false});
        image.memory.map(kList, 0x2000, {true, true, false});
        for (uint32_t i = 0; i < kImportCount; ++i)
            image.imports.emplace(kImportBase + i * 4, ImportTarget{"gx2", kNames[i]});
        runtime = std::make_unique<CafeRuntime>(image);
        executor = std::make_unique<Executor>(image);
        runtime->register_imports(*executor);
        unsetenv("NWIIU_EABI_STACK_ARGS");
    }
    void w32(uint32_t a, uint32_t v) { image.memory.write32(a, v, 0); }
    void frame(const std::array<uint32_t, 5>& eabi, const std::array<uint32_t, 5>& locals) {
        for (uint32_t i = 0; i < 5; ++i) {
            w32(kSp + 8 + i * 4, eabi[i]);
            w32(kSp + 40 + i * 4, locals[i]);
        }
    }
    ExecutionStop call(Import id, std::initializer_list<uint32_t> regs, uint32_t sp = kSp) {
        CPUContext cpu;
        cpu.pc = kImportBase + id * 4;
        cpu.lr = kReturn;
        cpu.gpr[1] = sp;
        uint32_t r = 3;
        for (const uint32_t v : regs) cpu.gpr[r++] = v;
        const auto stop = executor->run(cpu, 1);
        last_r3 = cpu.gpr[3];
        returned = cpu.pc == kReturn;
        return stop;
    }
    ExecutionStop depth_stencil(uint32_t sp = kSp) {
        return call(kDepthStencil, {kDsRegs[0], kDsRegs[1], kDsRegs[2], kDsRegs[3], kDsRegs[4],
                                    kDsRegs[5], kDsRegs[6], kDsRegs[7]},
                    sp);
    }
    const Gx2State& state() { return runtime->gx2().state(); }
    std::array<uint32_t, 5> stack_args() {
        const auto& a = state().depth_stencil.args;
        return {a[8], a[9], a[10], a[11], a[12]};
    }
    uint32_t last_r3{};
    bool returned{};
};

RasterState decoded(const Gx2State& s) {
    const std::array<uint32_t, 6> mask{0xFF, 0xFF, 0, 0xFF, 0xFF, 0};
    const std::array<uint32_t, 9> polygon{0, 0, 0, 0, 2, 2, 0, 0, 0};
    return decode_raster_state(s.depth_stencil.args, mask, polygon, 0xF, true);
}

// Which slot each env value selects; the registers always hold arguments 1-8.
void test_slot_per_env_value() {
    struct Case { const char* env; bool eabi; };
    for (const Case c : {Case{nullptr, true}, Case{"0", false}, Case{"", true},
                         Case{"2", true}, Case{"1", true}}) {
        Rig rig(c.env);
        rig.frame(kEabiArgs, kLocals);
        const auto stop = rig.depth_stencil();
        test::require(stop.category == StopCategory::instruction_budget && rig.returned,
                      "GX2SetDepthStencilControl returns");
        const auto& a = rig.state().depth_stencil.args;
        for (uint32_t i = 0; i < 8; ++i)
            test::require(a[i] == kDsRegs[i], "arguments 1-8 come from r3..r10");
        test::require(rig.stack_args() == (c.eabi ? kEabiArgs : kLocals),
                      c.eabi ? "unset / 1 / other: arguments 9-13 from r1+8"
                             : "NWIIU_EABI_STACK_ARGS=0: arguments 9-13 from r1+40 (legacy)");
        // GX2SetPolygonControl: argument 9 (point/line offset enable) from the same slot.
        rig.w32(kSp + 8, 1);
        rig.w32(kSp + 40, 0x77);
        rig.call(kPolygon, {1, 0, 1, 0, 2, 2, 1, 1});
        test::require(rig.returned && rig.state().polygon_control.args[8] == (c.eabi ? 1u : 0x77u),
                      "GX2SetPolygonControl argument 9 follows the same slot");
        test::require(rig.state().polygon_control.args[6] == 1 &&
                          rig.state().polygon_control.args[7] == 1,
                      "polygon control arguments 7-8 stay register arguments");
    }
}

// The raster state the renderer keys pipelines on: only the stencil fields fed
// by arguments 9-13 differ between the two forms.
void test_raster_state_follows_slot() {
    Rig legacy("0"), eabi(nullptr);
    legacy.frame(kEabiArgs, kLocals);
    eabi.frame(kEabiArgs, kLocals);
    legacy.depth_stencil();
    eabi.depth_stencil();
    const RasterState e = decoded(eabi.state()), l = decoded(legacy.state());
    test::require(e.stencil_test && e.front.func == 7 && e.front.pass == 2 && e.front.zfail == 0 &&
                      e.front.fail == 5,
                  "EABI: front stencil ops = the call's (fail op from argument 9)");
    test::require(e.back == StencilFace{3, 1, 2, 6},
                  "EABI: back-face stencil = the call's arguments 10-13");
    test::require(l.front.fail == (kLocals[0] & 7u) &&
                      l.back == StencilFace{kLocals[1] & 7u, kLocals[2] & 7u, kLocals[3] & 7u,
                                            kLocals[4] & 7u},
                  "legacy: the same fields come from the caller's locals");
    test::require(e.depth_test == l.depth_test && e.depth_write == l.depth_write &&
                      e.depth_func == l.depth_func && e.front.func == l.front.func &&
                      e.front.pass == l.front.pass && e.front.zfail == l.front.zfail,
                  "register arguments decode the same under both forms");
    test::require(pack_raster_key(e) != pack_raster_key(l),
                  "the pipeline raster key of a stencil draw changes (shipped lists re-harvested)");
    // Stencil off: the stack arguments do not reach the key (canonical faces).
    Rig off_l("0"), off_e(nullptr);
    off_l.frame(kEabiArgs, kLocals);
    off_e.frame(kEabiArgs, kLocals);
    off_l.call(kDepthStencil, {1, 1, 3, 0, 1, 7, 2, 0});
    off_e.call(kDepthStencil, {1, 1, 3, 0, 1, 7, 2, 0});
    test::require(pack_raster_key(decoded(off_l.state())) ==
                      pack_raster_key(decoded(off_e.state())),
                  "stencil-off draws keep their raster key");
    // Back face not separate: back = front, so only the front fail op moves.
    Rig nb_l("0"), nb_e(nullptr);
    nb_l.frame(kEabiArgs, kLocals);
    nb_e.frame(kEabiArgs, kLocals);
    nb_l.call(kDepthStencil, {1, 1, 3, 1, 0, 7, 2, 0});
    nb_e.call(kDepthStencil, {1, 1, 3, 1, 0, 7, 2, 0});
    const RasterState nl = decoded(nb_l.state()), ne = decoded(nb_e.state());
    test::require(ne.back == ne.front && nl.back == nl.front && ne.front.fail == 5 &&
                      nl.front.fail == (kLocals[0] & 7u),
                  "single-sided stencil: back = front, fail op from argument 9");
}

// The preflight validates exactly the 20 bytes that are read.
void test_stack_preflight() {
    // Frame page ends 24 bytes past r1: r1+8..r1+28 is not fully mapped.
    {
        Rig rig("1", 0x18, kSp);
        const auto before = rig.state();
        const auto stop = rig.depth_stencil();
        test::require(stop.category == StopCategory::guest_fault &&
                          stop.fault_access == MemoryAccess::read &&
                          stop.fault_address == kSp + 8 && stop.fault_width == 20,
                      "EABI: preflight of r1+8..r1+28 faults before reading");
        test::require(rig.state() == before, "EABI: no state change on a stack fault");
    }
    // Exactly r1..r1+28 mapped: the EABI form reads it, the legacy form faults at r1+40.
    {
        Rig rig("1", 0x1C, kSp);
        for (uint32_t i = 0; i < 5; ++i) rig.w32(kSp + 8 + i * 4, kEabiArgs[i]);
        const auto stop = rig.depth_stencil();
        test::require(stop.category == StopCategory::instruction_budget &&
                          rig.stack_args() == kEabiArgs,
                      "EABI: a frame that ends after argument 13 is enough");
    }
    {
        Rig rig("0", 0x1C, kSp);
        const auto before = rig.state();
        const auto stop = rig.depth_stencil();
        test::require(stop.category == StopCategory::guest_fault &&
                          stop.fault_address == kSp + 40 && stop.fault_width == 20 &&
                          rig.state() == before,
                      "legacy: the same frame faults at r1+40");
    }
}

// Record GX2SetDepthStencilControl into a display list, overwrite the caller's
// frame, replay: the replayed state holds the values of the slot read at record
// time. mask = gx2lean parts (0 = generic record/replay).
void display_list_case(const char* env, uint32_t mask) {
    gl::set_mask_for_test(mask);
    const bool eabi = env == nullptr || env[0] != '0';
    {
        Rig rig(env);
        rig.frame(kEabiArgs, kLocals);
        rig.call(kBegin, {kList, 0x1000});
        test::require(rig.returned, "GX2BeginDisplayListEx returns");
        rig.depth_stencil();
        test::require(rig.returned && !rig.state().depth_stencil.valid,
                      "a recorded GX2SetDepthStencilControl does not run yet");
        rig.call(kEnd, {kList});
        const uint32_t size = rig.last_r3;
        test::require(size != 0, "display list has commands");
        // the caller's frame is gone by replay time
        rig.frame({0x7A, 0x7B, 0x7C, 0x7D, 0x7E}, {0x6A, 0x6B, 0x6C, 0x6D, 0x6E});
        rig.call(kCall, {kList, size});
        test::require(rig.returned && rig.state().depth_stencil.valid,
                      "GX2CallDisplayList replays the command");
        const auto& a = rig.state().depth_stencil.args;
        for (uint32_t i = 0; i < 8; ++i)
            test::require(a[i] == kDsRegs[i], "replayed register arguments");
        if (rig.stack_args() != (eabi ? kEabiArgs : kLocals)) {
            std::fprintf(stderr, "env=%s mask=%u replayed %X %X %X %X %X\n", env ? env : "(unset)",
                         mask, a[8], a[9], a[10], a[11], a[12]);
        }
        test::require(rig.stack_args() == (eabi ? kEabiArgs : kLocals),
                      eabi ? "display list replays arguments 9-13 recorded from r1+8"
                           : "display list replays arguments 9-13 recorded from r1+40");
        // Polygon control through a display list as well (1 stack word).
        rig.w32(kSp + 8, 1);
        rig.w32(kSp + 40, 0x55);
        rig.call(kBegin, {kList, 0x1000});
        rig.call(kPolygon, {1, 0, 1, 0, 2, 2, 0, 0});
        rig.call(kEnd, {kList});
        const uint32_t psize = rig.last_r3;
        rig.w32(kSp + 8, 0x99);
        rig.w32(kSp + 40, 0x99);
        rig.call(kCall, {kList, psize});
        test::require(rig.state().polygon_control.args[8] == (eabi ? 1u : 0x55u),
                      "display list replays polygon control argument 9 from the recorded slot");
    }
    gl::set_mask_for_test(0);
}

void test_display_list_record_replay() {
    for (const uint32_t mask : {0u, static_cast<uint32_t>(gl::kRecord | gl::kReplay)}) {
        display_list_case(nullptr, mask);
        display_list_case("0", mask);
        display_list_case("1", mask);
    }
}

}  // namespace

int main() {
    test_slot_per_env_value();
    test_raster_state_follows_slot();
    test_stack_preflight();
    test_display_list_record_replay();
    std::printf("gx2_stack_args_test: ok\n");
    return 0;
}

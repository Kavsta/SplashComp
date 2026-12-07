#include "runtime/cafe_runtime.h"
#include "runtime/execution_image.h"
#include "runtime/gx2_runtime.h"
#include "test_support.h"

#include <array>
#include <initializer_list>
#include <string>
#include <tuple>
#include <vector>

namespace nwii::runtime {
struct Gx2RuntimeTestAccess {
    static void mode(Gx2Runtime& gx2, bool prepared, bool diagnostics) {
        gx2.prepared_replay_ = prepared;
        gx2.prepared_replay_trace_ = true;
        gx2.prepared_replay_diagnostics_ = diagnostics;
    }
    static void replay(Gx2Runtime& gx2, uint32_t list, uint32_t bytes) {
        gx2.replay_display_list(list, bytes, 0x02000100);
    }
    static std::vector<uint8_t> payload(Gx2Runtime& gx2, uint32_t list) {
        const auto& rec = gx2.recorded_display_lists_.at(list);
        std::vector<uint8_t> bytes(rec.replay_capacity);
        if (!bytes.empty()) gx2.memory_.read_bytes(rec.replay_address, bytes, 0);
        return bytes;
    }
    static std::pair<uint64_t, uint64_t> counts(Gx2Runtime& gx2) {
        return {gx2.prepared_replay_commands_, gx2.generic_replay_commands_};
    }
};
}

namespace {
using namespace nwii::runtime;
constexpr uint32_t kReturn = 0x02000000, kData = 0x10000000;
constexpr uint32_t kOuter = 0x30000000, kInner = kOuter + 0x1000;
constexpr std::array<const char*, 15> kNames{
    "GX2BeginDisplayListEx", "GX2EndDisplayList", "GX2CallDisplayList",
    "GX2SetVertexShader", "GX2SetPixelShader", "GX2SetFetchShader",
    "GX2SetVertexUniformReg", "GX2SetPixelUniformReg",
    "GX2SetVertexUniformBlock", "GX2SetPixelUniformBlock",
    "GX2SetVertexTexture", "GX2SetPixelTexture", "GX2SetAttribBuffer",
    "GX2DrawEx", "GX2SetSpecialState"};

struct Outcome {
    Gx2State state;
    std::vector<Gx2State> draws;
    std::vector<uint8_t> outer_payload, inner_payload;
    std::string fault;
    std::tuple<uint32_t, uint32_t, uint32_t, MemoryAccess> fault_site{};
    uint32_t overrides{};
    bool operator==(const Outcome&) const = default;
};

Outcome run(bool prepared, unsigned scenario, bool diagnostics = false) {
    ExecutionImage image;
    const std::array<uint8_t, 4> branch{0x48, 0, 0, 0};
    image.memory.map(kReturn, 4, {true, false, true}, branch);
    image.memory.map(kData, 0x1000, {true, true, false});
    image.memory.map(kOuter, 0x2000, {true, true, false});
    for (uint32_t i = 0; i < 0x1000; i += 4)
        image.memory.write32(kData + i, 0x12340000 + i, 0);
    for (uint32_t i = 0; i < kNames.size(); ++i)
        image.imports.emplace(0xC0000000 + i * 4, ImportTarget{"gx2", kNames[i]});
    CafeRuntime runtime(image);
    Executor executor(image);
    Outcome result;
    // A same-name extension must not be silently replaced by builtin semantics.
    const uint32_t custom = scenario == 9
        ? runtime.gx2().register_display_list_handler("GX2SetAttribBuffer",
            [&](CPUContext&, GuestMemory&) {
                ++result.overrides;
                return HleAction::return_to_lr;
            }) : 0;
    runtime.register_imports(executor);
    Gx2RuntimeTestAccess::mode(runtime.gx2(), prepared, diagnostics);
    runtime.gx2().attach_event_callback(&result,
        [](void* context, Gx2Event event, const Gx2State& state) {
            if (event == Gx2Event::draw)
                static_cast<Outcome*>(context)->draws.push_back(state);
        });
    const auto issue = [&](uint32_t id, std::initializer_list<uint32_t> args) {
        CPUContext cpu;
        cpu.pc = 0xC0000000 + id * 4;
        cpu.lr = kReturn;
        uint32_t i = 3;
        for (auto a : args) cpu.gpr[i++] = a;
        executor.run(cpu, 1);
        test::require(cpu.pc == kReturn, "prepared replay fixture command returns");
        return cpu.gpr[3];
    };
    issue(0, {kInner, 0x1000});
    issue(6, {12, 4, kData + 0x500});
    issue(13, {4, 3, 0, 1});
    const uint32_t inner_size = issue(1, {kInner});
    issue(0, {kOuter, 0x1000});
    issue(3, {kData});
    issue(4, {kData + 0x200});
    issue(5, {kData + 0x300});
    issue(6, {8, 4, kData + 0x500});
    issue(7, {4, 4, kData + 0x510});
    issue(8, {1, 64, kData + 0x600});
    issue(9, {2, 64, kData + 0x640});
    issue(10, {kData + 0x700, 1});
    issue(11, {kData + 0x800, 2});
    if (custom != 0) {
        CPUContext cpu;
        cpu.gpr[3] = 3; cpu.gpr[4] = 64;
        cpu.gpr[5] = 16; cpu.gpr[6] = kData + 0x900;
        test::require(runtime.gx2().record_display_list_command(custom, cpu),
                      "prepared replay records a custom same-name handler");
    } else issue(12, {3, 64, 16, kData + 0x900});
    issue(2, {kInner, inner_size});
    issue(14, {77, 88});
    switch (scenario) {
    case 3: issue(3, {0x40000000}); break;
    case 4: issue(12, {16, 64, 16, kData}); break;
    case 5: issue(6, {1023, 2, kData}); break;
    case 6: issue(8, {16, 64, kData}); break;  // slot out of range (size 0 unbinds since tphd)
    case 7: issue(11, {kData, 32}); break;
    case 8: issue(10, {0x40000000, 1}); break;
    case 10: issue(6, {1024, 0, 0x40000000}); break;
    case 11: issue(11, {0, 2}); break;
    default: break;
    }
    issue(13, {4, 3, 0, 1});
    const uint32_t size = issue(1, {kOuter});
    // Captured uniforms and pixel descriptors must retain their old contents;
    // live block/vertex descriptor memory remains mutable and must stay live.
    for (uint32_t i = 0; i < 0x400; i += 4)
        image.memory.write32(kData + 0x500 + i, 0xABC00000 + i, 0);
    try {
        Gx2RuntimeTestAccess::replay(runtime.gx2(), kOuter,
            scenario == 1 ? 6 * 4 : scenario == 2 ? 6 * 4 + 1 : size);
        if (scenario == 0 || scenario == 9 || scenario == 10 || scenario == 11)
            Gx2RuntimeTestAccess::replay(runtime.gx2(), kOuter, size);
    } catch (const GuestFault& fault) {
        result.fault = fault.what();
        result.fault_site = {fault.address, fault.width, fault.pc, fault.access};
    }
    result.state = runtime.gx2().state();
    result.outer_payload = Gx2RuntimeTestAccess::payload(runtime.gx2(), kOuter);
    result.inner_payload = Gx2RuntimeTestAccess::payload(runtime.gx2(), kInner);
    const auto [typed, generic] = Gx2RuntimeTestAccess::counts(runtime.gx2());
    if (scenario == 0 || scenario == 9)
        test::require(generic != 0, "prepared replay retains draw/nested/custom fallback");
    test::require((typed != 0) == (prepared && !diagnostics),
                  "prepared replay actually exercises the requested path");
    if (scenario >= 2 && scenario <= 8)
        test::require(!result.fault.empty(), "prepared replay exercises guest faults");
    if (scenario == 9)
        test::require(result.overrides == 2,
                      "prepared replay executes custom same-name handlers on both replays");
    if (scenario == 0) {
        test::require(result.state.vertex_uniform_registers[12] == 0x12340500,
                      "prepared replay retains recorded uniform bytes");
        test::require(result.draws.size() == 4 &&
                      result.draws[0].vertex_uniform_registers[12] == 0x12340500,
                      "prepared replay preserves ordered draw-visible state");
    }
    return result;
}
}

int main() {
    for (unsigned scenario = 0; scenario <= 11; ++scenario) {
        const auto baseline = run(false, scenario);
        test::require(baseline == run(true, scenario),
            "typed and generic replay match state, payloads, ordered draws and faults");
        test::require(baseline == run(true, scenario, true),
            "prepared replay retains generic behavior when diagnostics are active");
    }
}

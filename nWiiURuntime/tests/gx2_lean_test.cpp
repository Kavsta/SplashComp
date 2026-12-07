// gx2lean (2026-12-05) NWIIU_GX2_LEAN: every part must leave guest-visible
// results unchanged. Synthetic data only.
//  - parse: env value -> part mask;
//  - record + replay: a display-list fixture (nested lists, payload commands,
//    stack-argument commands, faults, a custom same-name handler) gives the
//    same state, payload bytes, ordered draws and faults with each part on;
//  - import: the per-thread pc cache sees imports / handlers added later and
//    aliasing slots;
//  - copydl: raw PM4 shader lists copied repeatedly while the game rewrites
//    the program bytes and the list words give the same bound objects and
//    object bytes as the uncached path.
#include "runtime/cafe_runtime.h"
#include "runtime/execution_image.h"
#include "runtime/executor.h"
#include "runtime/gx2_lean.h"
#include "runtime/gx2_runtime.h"
#include "support/fsha_builder.h"
#include "support/latte_fixtures.h"
#include "test_support.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace nwii::runtime {
struct Gx2RuntimeTestAccess {
    static void replay(Gx2Runtime& gx2, uint32_t list, uint32_t bytes) {
        gx2.replay_display_list(list, bytes, 0x02000100);
    }
    static std::vector<uint8_t> payload(Gx2Runtime& gx2, uint32_t list) {
        const auto& rec = gx2.recorded_display_lists_.at(list);
        std::vector<uint8_t> bytes(rec.replay_capacity);
        if (!bytes.empty()) gx2.memory_.read_bytes(rec.replay_address, bytes, 0);
        return bytes;
    }
    static size_t commands(Gx2Runtime& gx2, uint32_t list) {
        return gx2.recorded_display_lists_.at(list).commands.size();
    }
    static size_t recording_capacity(Gx2Runtime& gx2) {
        return gx2.recording_display_lists_[0].capacity();
    }
};
}  // namespace nwii::runtime

namespace {
using namespace nwii::runtime;
namespace gl = nwii::runtime::gx2lean;

void test_parse() {
    test::require(gl::parse(nullptr) == 0 && gl::parse("") == 0 && gl::parse("0") == 0,
                  "gx2lean unset / empty / 0 is off");
    test::require(gl::parse("1") == gl::kAll && gl::parse("all") == gl::kAll,
                  "gx2lean 1 / all = every part");
    test::require(gl::parse("record") == gl::kRecord && gl::parse("replay") == gl::kReplay &&
                      gl::parse("import") == gl::kImport && gl::parse("copydl") == gl::kCopyDl,
                  "gx2lean single parts");
    test::require(gl::parse("record,import") == (gl::kRecord | gl::kImport) &&
                      gl::parse("replay,bogus,,copydl") == (gl::kReplay | gl::kCopyDl),
                  "gx2lean lists; unknown names ignored");
}

// ---- record / replay: the prepared-replay fixture, generic path ----
constexpr uint32_t kReturn = 0x02000000, kData = 0x10000000;
constexpr uint32_t kOuter = 0x30000000, kInner = kOuter + 0x1000;
constexpr std::array<const char*, 16> kNames{
    "GX2BeginDisplayListEx", "GX2EndDisplayList", "GX2CallDisplayList",
    "GX2SetVertexShader", "GX2SetPixelShader", "GX2SetFetchShader",
    "GX2SetVertexUniformReg", "GX2SetPixelUniformReg",
    "GX2SetVertexUniformBlock", "GX2SetPixelUniformBlock",
    "GX2SetVertexTexture", "GX2SetPixelTexture", "GX2SetAttribBuffer",
    "GX2DrawEx", "GX2SetSpecialState", "GX2DrawIndexedEx"};

struct Outcome {
    Gx2State state;
    std::vector<Gx2State> draws;
    std::vector<uint8_t> outer_payload, inner_payload;
    size_t outer_commands{}, inner_commands{};
    std::string fault;
    std::tuple<uint32_t, uint32_t, uint32_t, MemoryAccess> fault_site{};
    uint32_t overrides{};
    std::vector<uint32_t> seen;  // registers a custom handler observed
    bool operator==(const Outcome&) const = default;
};

Outcome run_lists(uint32_t mask, unsigned scenario) {
    gl::set_mask_for_test(mask);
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
    // A custom handler records every register a GX2 handler could look at,
    // and scribbles over registers to prove the next command starts clean.
    const uint32_t custom = runtime.gx2().register_display_list_handler(
        "GX2SetAttribBuffer", [&](CPUContext& cpu, GuestMemory&) {
            ++result.overrides;
            for (uint32_t r = 0; r < 32; ++r) result.seen.push_back(cpu.gpr[r]);
            for (uint32_t f = 0; f < 32; ++f) {
                result.seen.push_back(static_cast<uint32_t>(cpu.fpr[f][0]));
                result.seen.push_back(static_cast<uint32_t>(cpu.fpr[f][1]));
            }
            result.seen.insert(result.seen.end(),
                               {cpu.pc, cpu.lr, cpu.ctr, cpu.xer, cpu.cr[0], cpu.cr[7]});
            for (auto& g : cpu.gpr) g = 0xDEADBEEF;
            cpu.lr = cpu.ctr = cpu.xer = 0x5A5A5A5A;
            cpu.cr.fill(0xF);
            cpu.fpr[1][1] = 0x1234;
            return HleAction::return_to_lr;
        });
    runtime.register_imports(executor);
    runtime.gx2().attach_event_callback(&result,
        [](void* context, Gx2Event event, const Gx2State& state) {
            if (event == Gx2Event::draw)
                static_cast<Outcome*>(context)->draws.push_back(state);
        });
    const auto issue = [&](uint32_t id, std::initializer_list<uint32_t> args) {
        CPUContext cpu;
        cpu.pc = 0xC0000000 + id * 4;
        cpu.lr = kReturn;
        cpu.gpr[1] = kData + 0xF00;  // stack for stack-argument commands
        uint32_t i = 3;
        for (auto a : args) cpu.gpr[i++] = a;
        cpu.fpr[1][0] = 0x3FF0000000000000ull;
        const auto stop = executor.run(cpu, 1);
        if (cpu.pc != kReturn)
            std::fprintf(stderr, "command %s: %s addr=%08X mask=%u scenario=%u\n", kNames[id], stop.reason.c_str(), stop.fault_address, mask, scenario);
        test::require(cpu.pc == kReturn, "gx2lean fixture command returns");
        return cpu.gpr[3];
    };
    const auto custom_record = [&](uint32_t a) {
        CPUContext cpu;
        cpu.gpr[3] = a; cpu.gpr[4] = 64;
        cpu.gpr[5] = 16; cpu.gpr[6] = kData + 0x900;
        cpu.fpr[2][0] = 0x4000000000000000ull;
        test::require(runtime.gx2().record_display_list_command(custom, cpu),
                      "gx2lean records a custom handler");
    };
    issue(0, {kInner, 0x1000});
    issue(6, {12, 4, kData + 0x500});
    issue(15, {4, 6, 0, kData + 0x40, 0, 0});  // indexed draw: index payload
    issue(13, {4, 3, 0, 1});
    custom_record(1);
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
    custom_record(3);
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
    // A second recording of the inner list on the same core: with `record`
    // the buffer keeps its capacity, the stored list is still exact.
    issue(0, {kInner, 0x1000});
    issue(6, {12, 4, kData + 0x500});
    issue(1, {kInner});
    result.state = runtime.gx2().state();
    result.outer_payload = Gx2RuntimeTestAccess::payload(runtime.gx2(), kOuter);
    result.inner_payload = Gx2RuntimeTestAccess::payload(runtime.gx2(), kInner);
    result.outer_commands = Gx2RuntimeTestAccess::commands(runtime.gx2(), kOuter);
    result.inner_commands = Gx2RuntimeTestAccess::commands(runtime.gx2(), kInner);
    if ((mask & gl::kRecord) != 0)
        test::require(Gx2RuntimeTestAccess::recording_capacity(runtime.gx2()) != 0,
                      "gx2lean record keeps the recording buffer's capacity");
    if (scenario >= 3 && scenario <= 8)
        test::require(!result.fault.empty(), "gx2lean fixture exercises guest faults");
    if (scenario == 0)
        test::require(result.draws.size() >= 4 && result.overrides >= 4,
                      "gx2lean fixture replays draws and the custom handler");
    gl::set_mask_for_test(0);
    return result;
}

void test_record_replay() {
    for (unsigned scenario = 0; scenario <= 11; ++scenario) {
        const auto off = run_lists(0, scenario);
        for (const uint32_t mask : {uint32_t{gl::kRecord}, uint32_t{gl::kReplay},
                                    uint32_t{gl::kRecord | gl::kReplay}, uint32_t{gl::kAll}}) {
            test::require(off == run_lists(mask, scenario),
                          "gx2lean record/replay: same state, payloads, draws, faults, "
                          "handler-visible registers (scenario " +
                              std::to_string(scenario) + ")");
        }
    }
}

// ---- import cache ----
void test_import_cache() {
    gl::set_mask_for_test(gl::kImport);
    ExecutionImage image;
    const std::array<uint8_t, 4> branch{0x48, 0, 0, 0};
    image.memory.map(kReturn, 4, {true, false, true}, branch);
    constexpr uint32_t kA = 0xC0000000;
    constexpr uint32_t kB = kA + 1024 * 4;  // same cache slot as kA
    constexpr uint32_t kC = kA + 8;
    image.imports.emplace(kA, ImportTarget{"x", "A"});
    Executor executor(image);
    std::vector<char> calls;
    executor.register_hle(kA, [&](CPUContext& cpu, GuestMemory&) {
        calls.push_back('A');
        cpu.gpr[3] = 1;
        return HleAction::return_to_lr;
    });
    const auto call = [&](uint32_t pc) {
        CPUContext cpu;
        cpu.pc = pc;
        cpu.lr = kReturn;
        return executor.run(cpu, 1);
    };
    call(kA);
    call(kA);
    // an import without a handler stops as missing_hle, also once cached
    image.imports.emplace(kC, ImportTarget{"x", "C"});
    test::require(call(kC).category == StopCategory::missing_hle,
                  "gx2lean import: an import without handler is missing_hle");
    test::require(call(kC).category == StopCategory::missing_hle,
                  "gx2lean import: cached miss stays missing_hle");
    // registering it later is seen (handler count changed)
    executor.register_hle(kC, [&](CPUContext&, GuestMemory&) {
        calls.push_back('C');
        return HleAction::return_to_lr;
    });
    call(kC);
    // an aliasing pc in the same slot gets its own handler
    image.imports.emplace(kB, ImportTarget{"x", "B"});
    executor.register_hle(kB, [&](CPUContext&, GuestMemory&) {
        calls.push_back('B');
        return HleAction::return_to_lr;
    });
    call(kB);
    call(kA);
    call(kB);
    test::require(calls == std::vector<char>{'A', 'A', 'C', 'B', 'A', 'B'},
                  "gx2lean import: cached dispatch calls the right handlers");
    // a second executor on another image never sees the first one's slots
    ExecutionImage other;
    other.memory.map(kReturn, 4, {true, false, true}, branch);
    other.imports.emplace(kA, ImportTarget{"x", "A2"});
    Executor executor2(other);
    executor2.register_hle(kA, [&](CPUContext&, GuestMemory&) {
        calls.push_back('Z');
        return HleAction::return_to_lr;
    });
    CPUContext cpu;
    cpu.pc = kA;
    cpu.lr = kReturn;
    executor2.run(cpu, 1);
    test::require(calls.back() == 'Z', "gx2lean import: slots are per executor");
    // An executor built at the address of a destroyed one (same maps sizes)
    // must not reuse its slots: they point into the destroyed handler map.
    std::optional<Executor> reused;
    for (const char tag : {'P', 'Q'}) {
        reused.emplace(other);
        reused->register_hle(kA, [&calls, tag](CPUContext&, GuestMemory&) {
            calls.push_back(tag);
            return HleAction::return_to_lr;
        });
        CPUContext c;
        c.pc = kA;
        c.lr = kReturn;
        reused->run(c, 1);
        test::require(calls.back() == tag,
                      "gx2lean import: a new executor at a reused address has fresh slots");
    }
    gl::set_mask_for_test(0);
}

// ---- copydl: raw PM4 shader lists ----
constexpr uint32_t kCopyImport = 0xC0006100;
constexpr uint32_t kList = 0x30000000, kProgs = 0x31000000;

// The synthesised-object caches are process-wide statics (one guest region
// per process), so both paths run in ONE runtime: every step copies the list
// with the part on, then again with it off, and the two must bind the same
// objects with the same bytes. A stale hit of the lean cache (program bytes
// rewritten) would bind the old object while the off path binds a new one.
void test_copydl() {
    // patched-shader-list path + SYNTH_FAST are cached on first use
    setenv("NWIIU_DL_PATCH_SHADERS", "1", 1);
    setenv("NWIIU_SYNTH_FAST", "1", 1);
    namespace fx = latte_fx;
    ExecutionImage image;
    constexpr std::array<uint8_t, 4> branch{0x48, 0, 0, 0};
    image.memory.map(kReturn, branch.size(), {true, false, true}, branch);
    image.memory.map(kList, 0x1000, {true, true, false});
    image.memory.map(kProgs, 0x4000, {true, true, false});
    image.imports.emplace(kCopyImport, ImportTarget{"gx2", "GX2CopyDisplayList"});
    const auto vs = fx::vertex_program(2), ps = fx::pixel_program(), fs = fx::fetch_program();
    const uint32_t vs_at = kProgs + 0x100, ps_at = kProgs + 0x800, fs_at = kProgs + 0x1000;
    image.memory.write_bytes(vs_at, vs, 0);
    image.memory.write_bytes(ps_at, ps, 0);
    image.memory.write_bytes(fs_at, fs, 0);
    const auto make_list = [&](uint32_t sx_misc) {
        fsha::Words list;
        fsha::set_regs(list, 0x216, {vs_at >> 8, static_cast<uint32_t>(vs.size() / 8), 0x100000, 0x100000, 0x104});
        fsha::set_regs(list, 0x1B1, {2});
        fsha::set_regs(list, 0x185, {0xFFFF0001});
        fsha::set_regs(list, 0xE0, {0});
        fsha::set_regs(list, 0x210, {ps_at >> 8, static_cast<uint32_t>(ps.size() / 8), 0x100000, 0x100000, 2});
        fsha::set_regs(list, 0x1B3, {0x14000002});
        fsha::set_regs(list, 0x191, {sx_misc});
        fsha::set_regs(list, 0x203, {0x10});
        fsha::set_regs(list, 0x225, {fs_at >> 8, static_cast<uint32_t>(fs.size() / 8), 3});
        fsha::set_regs(list, 0x202, {0xCC0010});  // blend: color control
        return list;
    };
    CafeRuntime runtime(image);
    Executor executor(image);
    runtime.register_imports(executor);
    const auto copy = [&](const fsha::Words& list, uint32_t mask) {
        gl::set_mask_for_test(mask);
        for (size_t i = 0; i < list.size(); ++i)
            image.memory.write32(kList + static_cast<uint32_t>(i * 4), list[i], 0);
        CPUContext cpu;
        cpu.pc = kCopyImport;
        cpu.lr = kReturn;
        cpu.gpr[3] = kList;
        cpu.gpr[4] = static_cast<uint32_t>(list.size() * 4);
        executor.run(cpu, 1);
        gl::set_mask_for_test(0);
        const auto& st = runtime.gx2().state();
        std::vector<uint32_t> row{st.vertex_shader_address, st.pixel_shader_address,
                                  st.fetch_shader_address, st.cb_color_control};
        // object words and the program bytes they point at
        for (const auto [object, n, size_off, ptr_off] :
             {std::tuple{st.vertex_shader_address, 0xD8u / 4, 0xD0u, 0xD4u},
              std::tuple{st.pixel_shader_address, 0xACu / 4, 0xA4u, 0xA8u},
              std::tuple{st.fetch_shader_address, 4u, 0x08u, 0x0Cu}}) {
            for (uint32_t i = 0; i < n; ++i) row.push_back(image.memory.read32(object + i * 4, 0));
            std::vector<uint8_t> b(image.memory.read32(object + size_off, 0));
            image.memory.read_bytes(image.memory.read32(object + ptr_off, 0), b, 0);
            for (const uint8_t v : b) row.push_back(v);
        }
        return row;
    };
    std::vector<std::vector<uint32_t>> rows;
    const auto step = [&](const fsha::Words& list) {
        for (const uint32_t mask : {uint32_t{gl::kCopyDl}, uint32_t{gl::kAll}}) {
            const auto lean = copy(list, mask);
            const auto off = copy(list, 0);
            if (lean != off) {
                std::fprintf(stderr, "copydl step %zu mask %u differs (len %zu vs %zu)\n",
                             rows.size(), mask, lean.size(), off.size());
            }
            test::require(lean == off,
                          "gx2lean copydl: same bound objects and bytes as the uncached path");
        }
        rows.push_back(copy(list, gl::kCopyDl));
    };
    const auto a = make_list(0x100), b = make_list(0x101);
    step(a);
    step(a);                                  // repeat: cached decode + synth
    auto vs2 = vs;
    vs2[8] ^= 0x5A;                           // the game rewrites the program
    image.memory.write_bytes(vs_at, vs2, 0);
    step(a);                                  // same list words, new program bytes
    step(a);
    vs2[vs2.size() - 1] ^= 0x01;              // last byte only
    image.memory.write_bytes(vs_at, vs2, 0);
    step(a);
    image.memory.write_bytes(vs_at, vs, 0);   // back to the first version
    step(a);
    step(b);                                  // different list words
    step(a);
    test::require(rows[0] == rows[1] && rows[2] != rows[0] && rows[4] != rows[2] &&
                      rows[5] == rows[0] && rows[7] == rows[0],
                  "gx2lean copydl: program rewrites give new objects, the old bytes the old one");
    test::require(rows[2][0] != rows[0][0] && rows[4][0] != rows[2][0],
                  "gx2lean copydl: a rewritten program binds a different object");
}

}  // namespace

int main() {
    test_parse();
    test_import_cache();
    test_copydl();
    test_record_replay();
    return 0;
}

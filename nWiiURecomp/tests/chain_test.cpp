// cschain (2026-12-05): F1 NWIIU_NATIVE_CHAIN (lean executor re-dispatch,
// direct block entry) and F2 --chain-blocks / NWIIU_BLOCK_CHAIN (guarded tail
// calls between blocks).
//
// A synthetic program of ten blocks in five two-block shards is generated with
// --chain-blocks; the shard sources are checked against a golden fixture that
// is compiled into this test. The program is then run under every mode
// (interpreter only, plain shard dispatch, lean, direct entry, chained tails,
// and their combinations) for every quantum 1..12 and every single-slice
// endpoint 1..64, with and without a runtime patch on a hooked block, and with
// a faulting load. Every slice boundary (pc, count, registers, stop) must match
// the interpreter exactly: pre-emption points do not move.
//
// Regenerate the fixture: NWIIU_REGEN_FIXTURE=1 ./chain_test, then rebuild.
#include "nwiiu/analyzer/analysis.h"
#include "nwiiu/analyzer/rpx.h"
#include "nwiiu/recomp/project_generator.h"
#include "runtime/block_chain.h"
#include "runtime/execution_image.h"
#include "runtime/executor.h"
#include "test_support.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

using nwii::runtime::CPUContext;
using nwii::runtime::ExecutionImage;
using nwii::runtime::ExecutionSlice;
using nwii::runtime::Executor;
using nwii::runtime::GuestMemory;
using nwii::runtime::HleAction;
using nwii::runtime::SliceCategory;

// Defined by the generated fixture (tests/generated/chain_project_fixture.cpp).
void register_recompiled_blocks_0000(Executor&);
void register_recompiled_blocks_0001(Executor&);
void register_recompiled_blocks_0002(Executor&);
void register_recompiled_blocks_0003(Executor&);
void register_recompiled_blocks_0004(Executor&);
extern "C" void dispatch_recompiled_blocks_0002(CPUContext&, GuestMemory&);
extern "C" void dispatch_recompiled_blocks_0004(CPUContext&, GuestMemory&);
extern "C" void recomp_02000024(CPUContext&, GuestMemory&);

namespace {
constexpr uint32_t kText = 0x02000000;
constexpr uint32_t kImport = 0x02000100;  // returns to lr
constexpr uint32_t kExit = 0x02000104;    // guest exit
constexpr uint32_t kData = 0x10000000;
constexpr uint32_t kUnmapped = 0x0F000000;
constexpr uint32_t kHook = kText + 0x24;

uint32_t addi(uint32_t d, uint32_t a, int16_t imm) {
    return (14u << 26) | (d << 21) | (a << 16) | static_cast<uint16_t>(imm);
}
uint32_t cmpwi(uint32_t a, int16_t imm) {
    return (11u << 26) | (a << 16) | static_cast<uint16_t>(imm);
}
uint32_t b(uint32_t from, uint32_t to, bool link) {
    return (18u << 26) | ((to - from) & 0x03FFFFFCu) | (link ? 1u : 0u);
}
uint32_t bc(uint32_t bo, uint32_t bi, uint32_t from, uint32_t to) {
    return (16u << 26) | (bo << 21) | (bi << 16) | ((to - from) & 0xFFFCu);
}
uint32_t lwz(uint32_t d, uint32_t a, int16_t imm) {
    return (32u << 26) | (d << 21) | (a << 16) | static_cast<uint16_t>(imm);
}
constexpr uint32_t kNop = 0x60000000;
constexpr uint32_t kBlr = 0x4E800020;

// Block layout (address offset, instructions), two blocks per shard:
//  s0: B0 00 addi r3,r3,1 ; bl F(30)          cross-shard call
//      B1 08 addi r4,r4,2 ; cmpwi r3,6 ; blt 00   in-shard loop, falls to B2
//  s1: B2 14 bl IMPORT                         import, returns to 18
//      B3 18 addi r5,r5,5 ; b 24               to the hookable block
//  s2: B4 20 nop                               never run
//      B5 24 lwz r7,0(r8) ; b 40               hook target, cross-shard branch
//  s3: B6 2C nop                               never run
//      B7 30 F: addi r6,r6,3 ; blr             dynamic return to B1
//  s4: B8 38 nop ; nop                         never run
//      B9 40 addi r9,r9,1 (relocated) ; bl EXIT
std::vector<uint32_t> program() {
    std::vector<uint32_t> w(0x48 / 4, kNop);
    const auto at = [&](uint32_t offset, uint32_t word) { w[offset / 4] = word; };
    at(0x00, addi(3, 3, 1));
    at(0x04, b(kText + 0x04, kText + 0x30, true));
    at(0x08, addi(4, 4, 2));
    at(0x0C, cmpwi(3, 6));
    at(0x10, bc(12, 0, kText + 0x10, kText + 0x00));
    at(0x14, b(kText + 0x14, kImport, true));
    at(0x18, addi(5, 5, 5));
    at(0x1C, b(kText + 0x1C, kText + 0x24, false));
    at(0x24, lwz(7, 8, 0));
    at(0x28, b(kText + 0x28, kText + 0x40, false));
    at(0x30, addi(6, 6, 3));
    at(0x34, kBlr);
    at(0x40, addi(9, 9, 1));
    at(0x44, b(kText + 0x44, kExit, true));
    return w;
}

nwiiu::analyzer::RpxImage make_rpx() {
    nwiiu::analyzer::RpxImage image;
    image.entry_point = kText;
    image.file_info = nwiiu::analyzer::RpxFileInfo{};
    image.file_info->core_stack_size = 0x1000;
    nwiiu::analyzer::Section text;
    text.index = 0;
    text.name = ".text";
    text.type = nwiiu::analyzer::kShtProgbits;
    text.flags = nwiiu::analyzer::kShfAlloc | nwiiu::analyzer::kShfExec;
    text.address = kText;
    for (const uint32_t word : program()) {
        for (int shift = 24; shift >= 0; shift -= 8) {
            text.data.push_back(static_cast<uint8_t>(word >> shift));
        }
    }
    text.stored_size = static_cast<uint32_t>(text.data.size());
    text.decompressed_size = text.stored_size;
    image.sections.push_back(std::move(text));
    // A loader-relocated immediate in B9: the block carries a relocated-word
    // check that only runs without an executor (external hosts).
    image.relocations.push_back(nwiiu::analyzer::Relocation{
        0, kText + 0x42, nwiiu::analyzer::kRppcAddr16Lo, 0, {}, 0, 0x00000002});
    return image;
}

nwiiu::analyzer::Analysis make_analysis() {
    nwiiu::analyzer::Analysis analysis;
    const std::array<std::pair<uint32_t, uint32_t>, 10> blocks{{
        {0x00, 2}, {0x08, 3}, {0x14, 1}, {0x18, 2}, {0x20, 1},
        {0x24, 2}, {0x2C, 1}, {0x30, 2}, {0x38, 2}, {0x40, 2}}};
    for (const auto& [offset, count] : blocks) {
        nwiiu::analyzer::Function function;
        function.start = kText + offset;
        function.end = kText + offset + count * 4;
        function.instruction_count = count;
        function.basic_blocks.push_back(nwiiu::analyzer::BasicBlock{
            kText + offset, kText + offset + count * 4, count});
        analysis.functions.emplace(kText + offset, std::move(function));
    }
    return analysis;
}

nwiiu::analyzer::GameConfig make_config() {
    nwiiu::analyzer::GameConfig config;
    config.project_name = "Chain Test";
    config.target_prefix_override = "chaintest";
    config.hle_hooks = {{kHook, "Yaz0Decode"}};
    return config;
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    test::require(static_cast<bool>(input), "file opens: " + path.string());
    return {std::istreambuf_iterator<char>(input),
            std::istreambuf_iterator<char>()};
}

std::string generate_shards(bool chain_blocks) {
    const auto root = std::filesystem::temp_directory_path() /
                      ("nwiiu_chain_test_" + std::to_string(chain_blocks));
    std::filesystem::remove_all(root);
    nwiiu::recomp::ProjectOptions options;
    options.chain_blocks = chain_blocks;
    options.blocks_per_shard = 2;
    const auto summary = nwiiu::recomp::generate_native_project(
        make_rpx(), make_analysis(), root, make_config(), options);
    test::require(summary.shard_count == 5, "five shards");
    std::string text;
    for (size_t shard = 0; shard < summary.shard_count; ++shard) {
        char name[32];
        std::snprintf(name, sizeof name, "block_%04zu.cpp", shard);
        text += read_file(root / name);
    }
    std::filesystem::remove_all(root);
    return text;
}

size_t count_of(const std::string& text, const std::string& needle) {
    size_t n = 0;
    for (size_t at = text.find(needle); at != std::string::npos;
         at = text.find(needle, at + 1)) {
        ++n;
    }
    return n;
}

void test_generator_output() {
    const std::string chained = generate_shards(true);
    if (std::getenv("NWIIU_REGEN_FIXTURE") != nullptr) {
        std::ofstream(NWIIU_CHAIN_FIXTURE_PATH, std::ios::binary) << chained;
        std::fprintf(stderr, "fixture written: rebuild and rerun\n");
        std::exit(0);
    }
    test::require(read_file(NWIIU_CHAIN_FIXTURE_PATH) == chained,
                  "chain fixture matches the generator output "
                  "(NWIIU_REGEN_FIXTURE=1 to refresh)");
    // Tails: B0 -> F (call) and B1 (fall-through after return is dynamic, but
    // bl also falls through statically), B1 -> B0 / B2, B5 -> B9, B9 -> none
    // (EXIT is an import, not a block). B3 -> B5 is a hook target: no tail.
    test::require(chained.find("chain_ok(cpu, 0x02000030, 2)") != std::string::npos,
                  "call into another shard chains");
    test::require(chained.find("chain_ok(cpu, 0x02000000, 2)") != std::string::npos,
                  "loop back edge chains");
    test::require(chained.find("chain_ok(cpu, 0x02000040, 2)") != std::string::npos,
                  "cross-shard branch chains");
    test::require(chained.find("chain_ok(cpu, 0x02000024") == std::string::npos,
                  "a hookable block is never a chain target");
    test::require(chained.find("chain_ok(cpu, 0x02000100") == std::string::npos,
                  "an import is never a chain target");
    test::require(count_of(chained, "if (nwii::runtime::g_block_chain)") ==
                      count_of(chained, "#include \"runtime/block_chain.h\""),
                  "every tail is behind the runtime gate");
    test::require(chained.find("&recomp_02000024);") != std::string::npos,
                  "blocks are registered with their own function");
    // Dispatchers are untouched by the option.
    const std::string plain = generate_shards(false);
    test::require(plain.find("block_chain.h") == std::string::npos &&
                      plain.find("NWII_MUSTTAIL") == std::string::npos &&
                      plain.find("&recomp_") == std::string::npos,
                  "default output carries no chain code");
    const auto dispatchers = [](const std::string& text) {
        std::string out;
        for (size_t at = text.find("extern \"C\" void dispatch_");
             at != std::string::npos;
             at = text.find("extern \"C\" void dispatch_", at + 1)) {
            out += text.substr(at, text.find("\nvoid register_", at) - at);
        }
        return out;
    };
    test::require(dispatchers(plain) == dispatchers(chained),
                  "shard dispatchers identical with and without the option");
}

struct Mode {
    const char* name;
    bool natives;
    int native_chain;
    bool block_chain;
};
constexpr std::array<Mode, 8> kModes{{
    {"interpreter", false, 0, false},
    {"plain", true, 0, false},
    {"lean", true, 1, false},
    {"direct", true, 2, false},
    {"chain", true, 0, true},
    {"lean+chain", true, 1, true},
    {"direct+chain", true, 2, true},
    {"direct+chain(no flag)", true, 2, false},
}};

struct Boundary {
    uint32_t pc{};
    uint64_t count{};
    std::array<uint32_t, 32> gpr{};
    uint32_t lr{};
    decltype(CPUContext::cr) cr{};
    int category{};
    int stop{};
    uint32_t stop_pc{};
    uint64_t stop_count{};
    bool operator==(const Boundary&) const = default;
};

struct Outcome {
    std::vector<Boundary> boundaries;
    uint64_t dispatches{};
    uint32_t import_calls{};
    uint32_t patch_calls{};
};

uint32_t g_patch_calls = 0;
void patch_thunk(CPUContext& cpu, GuestMemory&) {
    // Stands in for the hooked lwz: counted, different value, falls through.
    ++g_patch_calls;
    ++cpu.instruction_count;
    cpu.gpr[7] = 0x77;
    cpu.pc += 4;
}

enum class Scenario { normal, patched, fault };

Outcome run(const Mode& mode, Scenario scenario, uint64_t quantum,
            uint64_t limit) {
    static ExecutionImage image = [] {
        auto made = nwii::runtime::make_execution_image(make_rpx());
        made.imports[kImport] = {"coreinit", "ChainTestImport"};
        made.imports[kExit] = {"coreinit", "ChainTestExit"};
        made.memory.map(kData, 0x100, {true, true, false});
        made.memory.write32(kData, 0x12345678, 0);
        return made;
    }();
    Executor executor(image);
    executor.set_native_chain(mode.native_chain);
    nwii::runtime::set_block_chain(mode.block_chain);
    if (mode.natives) {
        register_recompiled_blocks_0000(executor);
        register_recompiled_blocks_0001(executor);
        register_recompiled_blocks_0002(executor);
        register_recompiled_blocks_0003(executor);
        register_recompiled_blocks_0004(executor);
    }
    g_patch_calls = 0;
    if (scenario == Scenario::patched) {
        executor.register_patch(kHook, &patch_thunk);
    }
    Outcome outcome;
    executor.register_hle(kImport, [&outcome](CPUContext& cpu, GuestMemory&) {
        ++outcome.import_calls;
        cpu.gpr[10] += 0x10;
        return HleAction::return_to_lr;
    });
    executor.register_hle(kExit, [](CPUContext&, GuestMemory&) {
        return HleAction::exit;
    });
    CPUContext cpu;
    cpu.pc = kText;
    cpu.gpr[8] = scenario == Scenario::fault ? kUnmapped : kData;
    for (int slices = 0; slices < 4000; ++slices) {
        const uint64_t endpoint =
            std::min(cpu.instruction_count + quantum, limit);
        const ExecutionSlice slice = executor.run_slice(cpu, endpoint);
        Boundary boundary;
        boundary.pc = cpu.pc;
        boundary.count = cpu.instruction_count;
        boundary.gpr = cpu.gpr;
        boundary.lr = cpu.lr;
        boundary.cr = cpu.cr;
        boundary.category = static_cast<int>(slice.category);
        if (slice.terminal) {
            boundary.stop = static_cast<int>(slice.terminal->category);
            boundary.stop_pc = slice.terminal->pc;
            boundary.stop_count = slice.terminal->instruction_count;
        }
        outcome.boundaries.push_back(boundary);
        if (slice.category == SliceCategory::terminal ||
            cpu.instruction_count >= limit) {
            break;
        }
    }
    outcome.dispatches = executor.native_dispatch_count();
    outcome.patch_calls = g_patch_calls;
    nwii::runtime::set_block_chain(false);
    return outcome;
}

void test_parity() {
    for (const Scenario scenario :
         {Scenario::normal, Scenario::patched, Scenario::fault}) {
        // Quantum sweep: many slices per run, every pre-emption point.
        for (uint64_t quantum = 1; quantum <= 12; ++quantum) {
            const Outcome reference = run(kModes[0], scenario, quantum, 100000);
            test::require(reference.boundaries.back().category ==
                              static_cast<int>(SliceCategory::terminal),
                          "reference run reaches its terminal stop");
            for (const Mode& mode : kModes) {
                const Outcome outcome = run(mode, scenario, quantum, 100000);
                test::require(outcome.boundaries == reference.boundaries,
                              std::string("slice boundaries match the "
                                          "interpreter: ") + mode.name);
                test::require(outcome.import_calls == reference.import_calls &&
                                  outcome.patch_calls == reference.patch_calls,
                              std::string("same HLE and patch calls: ") +
                                  mode.name);
            }
        }
        // Single slices: every endpoint, one run_slice each.
        for (uint64_t endpoint = 1; endpoint <= 64; ++endpoint) {
            const Outcome reference = run(kModes[0], scenario, endpoint, endpoint);
            for (const Mode& mode : kModes) {
                const Outcome outcome = run(mode, scenario, endpoint, endpoint);
                test::require(outcome.boundaries.front() ==
                                  reference.boundaries.front(),
                              std::string("endpoint parity: ") + mode.name);
            }
        }
    }
}

void test_dispatch_accounting() {
    // The census counts executor dispatches. The lean loop counts every
    // dispatch the full loop would have made; chained edges are not
    // dispatches (like in-shard edges today).
    const uint64_t big = 100000;
    const Outcome plain = run(kModes[1], Scenario::normal, big, big);
    const Outcome lean = run(kModes[2], Scenario::normal, big, big);
    const Outcome direct = run(kModes[3], Scenario::normal, big, big);
    const Outcome chained = run(kModes[6], Scenario::normal, big, big);
    test::require(lean.dispatches == plain.dispatches,
                  "lean loop counts the same dispatches as the full loop");
    test::require(direct.dispatches > plain.dispatches,
                  "direct entry dispatches each unchained block");
    test::require(chained.dispatches < direct.dispatches,
                  "chained tails replace dispatches");
}

void test_tail_needs_executor_and_flag() {
    static ExecutionImage image = nwii::runtime::make_execution_image(make_rpx());
    image.memory.map(kData, 0x100, {true, true, false});
    Executor executor(image);
#if defined(__clang__)
    test::require(NWII_CAN_CHAIN == 1, "clang builds compile the tails in");
#endif
    const auto fresh = [](const Executor* driver) {
        CPUContext cpu;
        cpu.pc = kHook;
        cpu.gpr[8] = kData;
        cpu.native_instruction_endpoint = 100;
        cpu.native_executor = driver;
        return cpu;
    };
    // Flag on, executor present: B5 chains into B9, which calls EXIT.
    nwii::runtime::set_block_chain(true);
    CPUContext on = fresh(&executor);
    recomp_02000024(on, image.memory);
    test::require(on.pc == kExit && on.instruction_count == 4 &&
                      on.gpr[9] != 0,
                  "B5 chains into B9 with the flag and an executor");
    // Budget: room for B5 only.
    CPUContext tight = fresh(&executor);
    tight.native_instruction_endpoint = 3;
    recomp_02000024(tight, image.memory);
    test::require(tight.pc == kText + 0x40 && tight.instruction_count == 2,
                  "a successor that does not fit is not entered");
    // A runtime patch covering the successor keeps it with the dispatcher.
    const std::array<uint32_t, 1> patched{kText + 0x44};
    nwii::runtime::set_patched_addresses(patched.data(), 1);
    CPUContext guarded = fresh(&executor);
    recomp_02000024(guarded, image.memory);
    test::require(guarded.pc == kText + 0x40 && guarded.instruction_count == 2,
                  "a patched successor is not entered");
    nwii::runtime::set_patched_addresses(nullptr, 0);
    // Flag off: plain return.
    nwii::runtime::set_block_chain(false);
    CPUContext off = fresh(&executor);
    recomp_02000024(off, image.memory);
    test::require(off.pc == kText + 0x40 && off.instruction_count == 2,
                  "no tail without the flag");
    // External host (no executor): no tail, and the relocated-word check in
    // B9's case still refuses a changed word.
    nwii::runtime::set_block_chain(true);
    CPUContext host = fresh(nullptr);
    dispatch_recompiled_blocks_0002(host, image.memory);
    test::require(host.pc == kText + 0x40 && host.instruction_count == 2,
                  "no tail without an executor");
    const uint32_t original = image.memory.fetch32(kText + 0x40);
    image.memory.patch32(kText + 0x40, original ^ 0x1u);
    dispatch_recompiled_blocks_0004(host, image.memory);
    test::require(host.pc == kText + 0x40 && host.instruction_count == 2,
                  "changed relocated word sends the external host back");
    image.memory.patch32(kText + 0x40, original);
    dispatch_recompiled_blocks_0004(host, image.memory);
    test::require(host.pc == kExit && host.instruction_count == 4,
                  "unchanged word runs the block");
    nwii::runtime::set_block_chain(false);
}
} // namespace

int main() {
    test_generator_output();
    test_parity();
    test_dispatch_accounting();
    test_tail_needs_executor_and_flag();
    std::puts("chain_test ok");
    return 0;
}

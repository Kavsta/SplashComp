#include "nwiiu/recomp/project_generator.h"
#include "nwiiu/static_module.h"

#include "nwiiu/analyzer/analysis.h"
#include "nwiiu/analyzer/rpx.h"
#include "test_support.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <cstring>
#include <stdexcept>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace {
using nwiiu::analyzer::Analysis;
using nwiiu::analyzer::BasicBlock;
using nwiiu::analyzer::Function;
using nwiiu::analyzer::Relocation;
using nwiiu::analyzer::RpxFileInfo;
using nwiiu::analyzer::RpxImage;
using nwiiu::analyzer::Section;
using nwiiu::recomp::generate_native_project;

// The generator now takes its names and gates from a profile.
// These tests assert the emitted shape, so they use the same
// prefix the port scripts expect rather than a test-only one.
nwiiu::analyzer::GameConfig profile() {
    nwiiu::analyzer::GameConfig config;
    config.project_name = "Wind Waker HD";
    config.target_prefix_override = "wwhd";
    config.target = nwiiu::analyzer::kWwhdEuV0;
    return config;
}

constexpr uint32_t kTextAddress = 0x02000000;

void append_be32(std::vector<uint8_t>& bytes, uint32_t word) {
    bytes.push_back(static_cast<uint8_t>(word >> 24));
    bytes.push_back(static_cast<uint8_t>(word >> 16));
    bytes.push_back(static_cast<uint8_t>(word >> 8));
    bytes.push_back(static_cast<uint8_t>(word));
}

RpxImage make_image(std::initializer_list<uint32_t> words) {
    RpxImage image;
    image.entry_point = kTextAddress;
    image.file_info = RpxFileInfo{};
    image.file_info->core_stack_size = 0x1000;

    Section text;
    text.index = 0;
    text.name = ".text";
    text.type = nwiiu::analyzer::kShtProgbits;
    text.flags = nwiiu::analyzer::kShfAlloc | nwiiu::analyzer::kShfExec;
    text.address = kTextAddress;
    for (const uint32_t word : words) {
        append_be32(text.data, word);
    }
    text.stored_size = static_cast<uint32_t>(text.data.size());
    text.decompressed_size = text.stored_size;
    image.sections.push_back(std::move(text));
    return image;
}

void add_block(Analysis& analysis, uint32_t address,
               uint32_t instruction_count = 1) {
    Function function;
    function.start = address;
    function.end = address + instruction_count * 4;
    function.instruction_count = instruction_count;
    function.basic_blocks.push_back(BasicBlock{
        address, address + instruction_count * 4, instruction_count});
    analysis.functions.emplace(address, std::move(function));
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    test::require(static_cast<bool>(input), "generated file opens");
    return {std::istreambuf_iterator<char>(input),
            std::istreambuf_iterator<char>()};
}

void require_contains(std::string_view text, std::string_view expected,
                      std::string_view message) {
    test::require(text.find(expected) != std::string_view::npos, message);
}

void test_deterministic_project() {
    auto image = make_image(
        {0x60000000, 0x4E800020, 0x48000000, 0x3D800290, 0x818CF408});
    image.relocations.push_back(Relocation{
        0, kTextAddress + 8, nwiiu::analyzer::kRppcRel24, 0, {}, 0,
        0x03000000});
    image.relocations.push_back(Relocation{
        0, kTextAddress + 14, nwiiu::analyzer::kRppcAddr16Ha, 0, {}, 0,
        0xC000A908});
    image.relocations.push_back(Relocation{
        0, kTextAddress + 18, nwiiu::analyzer::kRppcAddr16Lo, 0, {}, 0,
        0xC000A908});

    Analysis analysis;
    add_block(analysis, kTextAddress);
    add_block(analysis, kTextAddress + 4);
    add_block(analysis, kTextAddress + 12, 2);

    const auto root = std::filesystem::temp_directory_path() /
                      "nwiiu_project_generator_test";
    const auto first = root / "first";
    const auto second = root / "second";
    std::filesystem::remove_all(root);

    const auto first_summary = generate_native_project(image, analysis, first, profile());
    const auto second_summary =
        generate_native_project(image, analysis, second, profile());

    const std::vector<std::filesystem::path> expected_files{
        "block_0000.cpp", "registry.cpp", "main.cpp", "module.cpp",
        "program.cmake"};
    test::require(first_summary.block_count == 3, "summary block count");
    test::require(first_summary.instruction_count == 4,
                  "summary instruction count");
    test::require(first_summary.shard_count == 1, "summary shard count");
    test::require(first_summary.emitted_files == expected_files,
                  "stable emitted file list");
    test::require(second_summary.emitted_files == expected_files,
                  "second emitted file list");

    for (const auto& file : expected_files) {
        test::require(read_file(first / file) == read_file(second / file),
                      "generated files are byte-identical");
    }

    const auto shard = read_file(first / "block_0000.cpp");
    require_contains(shard, "recomp_02000000", "stable first symbol");
    require_contains(shard, "0x02000000: 0x60000000",
                     "big-endian fallthrough extraction");
    require_contains(shard, "recomp_02000004", "stable second symbol");
    require_contains(shard, "0x02000004: 0x4E800020",
                     "big-endian blr extraction");
    require_contains(shard, "0x0200000C: 0x3D80C001",
                     "ADDR16_HA relocation reaches native instruction");
    require_contains(shard, "0x02000010: 0x818CA908",
                     "ADDR16_LO relocation reaches native instruction");
    require_contains(shard, "switch (cpu.pc)",
                     "shard dispatches local blocks without executor lookup");
    test::require(shard.find("is_patched") == std::string::npos,
                  "a profile without hooks emits no patch test at all");
    const auto coverage = read_file(first / "registry.cpp");
    require_contains(coverage, "std::array<uint32_t, 0> kPatchCoverage",
                     "a profile without hooks declares an empty coverage");
    require_contains(coverage, "executor.declare_patch_coverage(kPatchCoverage);",
                     "the module declares its patch coverage when registering");
    require_contains(shard,
                     "memory.read32(0x0200000C, 0x0200000C) != 0x3D80C001",
                     "external host verifies a relocated word before running "
                     "the block that contains it");
    require_contains(shard,
                     "memory.read32(0x02000010, 0x02000010) != 0x818CA908",
                     "every relocated word is verified, not just the first "
                     "instruction");
    require_contains(shard, "nwii::runtime::range_has_patch(0x02000000, 1)",
                     "every block refuses to run if the host patched any word "
                     "inside it, which a first-instruction check cannot see");
    require_contains(
        shard,
        "memory.read32(0x02000000, 0x02000000) != 0x60000000",
        "external host defers blocks modified after recompilation");

    require_contains(
        shard,
        "executor.register_native(0x02000000, 1, "
        "&dispatch_recompiled_blocks_0000);",
        "first block registers the shard dispatcher");
    require_contains(
        shard,
        "executor.register_native(0x02000004, 1, "
        "&dispatch_recompiled_blocks_0000);",
        "second block registers the shard dispatcher");

    const auto registry = read_file(first / "registry.cpp");
    require_contains(registry, "register_recompiled_blocks_0000(executor);",
                     "registry dispatches bounded shard registration");
    require_contains(registry, "void register_recompiled_blocks(",
                     "registry interface");
    require_contains(registry, "find_recompiled_block",
                     "registry exposes static block lookup");

    const auto runner = read_file(first / "main.cpp");
    require_contains(runner, "parse_runner_options", "runner parses CLI");
    require_contains(runner, "load_rpx", "runner loads authenticated RPX");
    require_contains(runner, "nwii::runtime::Machine machine",
                     "runner constructs machine");
    require_contains(runner,
                     "register_recompiled_blocks(machine.executor());",
                     "runner installs native blocks");
    require_contains(runner, "nwii::runtime::kSchedulerQuantum",
                     "runner preempts guest threads");
    require_contains(runner, "format_stop", "runner formats stop");
    require_contains(runner, "Native dispatches: ",
                     "runner reports native dispatch count");
    require_contains(runner, "Native fallbacks: ",
                     "runner reports native fallback count");
    require_contains(runner, "nwii::runtime::SplashRenderer display",
                     "window mode starts the GX2 event renderer");

    test::require(sizeof(((nwiiu_static_module*)nullptr)->title_version) ==
                          sizeof(uint32_t) &&
                      offsetof(nwiiu_static_module, title_version) == 16 &&
                      offsetof(nwiiu_static_module, reserved) == 20 &&
                      offsetof(nwiiu_static_module, run) == 24,
                  "module metadata has stable C ABI layout");
    const auto module = read_file(first / "module.cpp");
    require_contains(module, "0x0005000010143600ULL,\n    0u,\n    0u,\n",
                     "module identifies WWHD EU title version 0");
    const auto runtime_cpu =
        module.find("    auto runtime_cpu = to_runtime(*cpu, instruction_limit);");
    const auto try_block = module.find("    try {");
    test::require(runtime_cpu != std::string::npos &&
                      try_block != std::string::npos &&
                      runtime_cpu < try_block,
                  "module keeps runtime CPU state available to fault handler");
    require_contains(
        module,
        "} catch (const std::exception&) {\n"
        "        from_runtime(runtime_cpu, *cpu);\n"
        "        return NWIIU_STATIC_RESULT_FAULT;\n",
        "module fault exports partial CPU progress");
    require_contains(module, "std::copy(source.gpr.begin(), source.gpr.end(), "
                             "result.gpr);",
                     "module exports registers");
    require_contains(
        module,
        "result.pc = source.pc;\n"
        "    result.fpscr = source.fpscr;\n"
        "    result.reservation_address = source.reservation_address;\n"
        "    result.reservation_value = source.reservation_value;\n"
        "    result.reservation_valid = source.reservation_valid;\n"
        "    result.instruction_count = source.instruction_count;",
        "module exports PC, reservation, and instruction count");

    const auto cmake = read_file(first / "program.cmake");
    require_contains(cmake, "add_executable(wwhd-native",
                     "cmake defines the generated build-hook target");
    require_contains(cmake, "${CMAKE_CURRENT_LIST_DIR}/block_0000.cpp",
                     "cmake locates shard beside fragment");
    require_contains(cmake, "${CMAKE_CURRENT_LIST_DIR}/registry.cpp",
                     "cmake locates registry beside fragment");
    require_contains(cmake, "${CMAKE_CURRENT_LIST_DIR}/main.cpp",
                     "cmake locates runner beside fragment");
    require_contains(cmake, "add_library(wwhd-module SHARED",
                     "cmake defines the loadable static module");
    require_contains(cmake, "OUTPUT_NAME wwhd-module",
                     "cmake gives the loadable module its package filename");
    require_contains(cmake, "${CMAKE_CURRENT_LIST_DIR}/module.cpp",
                     "cmake locates module ABI wrapper");
    require_contains(cmake, "SDL3::SDL3",
                     "generated native runner links SDL3");

    std::filesystem::remove_all(root);
}

// The point of profiles: a second game gets its own target names, its own
// title id and its own authentication, with no edit to the tree.
void test_profile_names_and_gates_reach_the_generated_project() {
    auto image = make_image({0x60000000});
    Analysis analysis;
    add_block(analysis, kTextAddress);

    nwiiu::analyzer::GameConfig config;
    config.project_name = "Splatoon 2";
    config.target = {"WUP-P-AAAA",
                     "00050000101C0000",
                     0,
                     "0011223344556677889900aabbccddeeff00112233445566778899aabb",
                     0x02000000,
                     "Some Other Game"};
    config.hle_hooks = {{0x02000000u, "Yaz0Decode"}};

    const auto root = std::filesystem::temp_directory_path() /
                      "nwiiu_project_generator_profile_test";
    std::filesystem::remove_all(root);
    generate_native_project(image, analysis, root, config);

    const auto cmake = read_file(root / "program.cmake");
    require_contains(cmake, "add_executable(splatoon-2-native",
                     "the profile names the native executable");
    require_contains(cmake, "add_library(splatoon-2-module SHARED",
                     "the profile names the loadable module");
    require_contains(cmake, "add_library(splatoon-2-recompiled OBJECT",
                     "the profile names the object library");
    test::require(cmake.find("wwhd") == std::string::npos,
                  "no WWHD name survives a different profile");

    const auto module = read_file(root / "module.cpp");
    require_contains(module, "0x00050000101C0000ULL",
                     "the module reports the profile's title id");

    const auto runner = read_file(root / "main.cpp");
    require_contains(runner, "target.product_code = \"WUP-P-AAAA\"",
                     "the runner authenticates the profile's build");
    require_contains(runner, "target.entry_point = 0x2000000u",
                     "the runner pins the profile's entry point");
    require_contains(runner, "{0x2000000u, \"Yaz0Decode\"}",
                     "the runner carries the profile's hooks");
    test::require(runner.find("resolve_target") == std::string::npos,
                  "the runner no longer reaches for a built-in target");

    std::filesystem::remove_all(root);
}

// Only blocks that start at a profile hook address test Executor::is_patched;
// a test on every block transition cost ~18 % of guest time once any patch
// was registered. Hook addresses inside a block are reported and left out of
// the declared coverage so the runtime refuses them.
void test_patch_test_only_in_hooked_blocks() {
    auto image = make_image({0x60000000, 0x60000000, 0x60000000, 0x60000000,
                             0x60000000, 0x60000000, 0x60000000});
    Analysis analysis;
    add_block(analysis, kTextAddress);           // hooked (Yaz0Decode)
    add_block(analysis, kTextAddress + 4);       // plain
    add_block(analysis, kTextAddress + 8, 2);    // holds 0x0200000C inside
    add_block(analysis, kTextAddress + 16);      // Lz11Loop hook
    add_block(analysis, kTextAddress + 20);      // the Lz11Loop exit (verify)

    auto config = profile();
    config.hle_hooks = {
        {0x02000000u, "Yaz0Decode"},
        {0x0200000Cu, "Yaz0Decode"},
        {0x02000010u, "Lz11Loop(src=r4,skip=8,cur=r30,dst=r29,len=r31,exit=02000014)"},
        {0x02100000u, "Yaz0Decode"},  // outside every block: interpreter only
    };

    const auto root = std::filesystem::temp_directory_path() /
                      "nwiiu_project_generator_hook_test";
    std::filesystem::remove_all(root);
    const auto summary = generate_native_project(image, analysis, root, config);

    const auto shard = read_file(root / "block_0000.cpp");
    const auto count = [&](std::string_view needle) {
        size_t n = 0;
        for (size_t at = shard.find(needle); at != std::string::npos;
             at = shard.find(needle, at + 1)) {
            ++n;
        }
        return n;
    };
    test::require(count("is_patched(") == 3,
                  "exactly the three hooked block starts test for a patch");
    require_contains(shard, "is_patched(0x02000000)", "hooked function entry");
    require_contains(shard, "is_patched(0x02000010)", "hooked loop head");
    require_contains(shard, "is_patched(0x02000014)",
                     "companion verify checkpoint at the loop exit");
    test::require(shard.find("is_patched(cpu.pc)") == std::string::npos,
                  "no per-transition patch test in the dispatcher loop");
    test::require(shard.find("is_patched(0x02000004)") == std::string::npos &&
                      shard.find("is_patched(0x02000008)") == std::string::npos,
                  "blocks without a hook carry no patch test");
    // The test sits in the hooked case, before the block runs.
    const auto hooked_case = shard.find("case 0x02000010:");
    const auto hooked_call = shard.find("recomp_02000010(cpu, memory);",
                                        hooked_case);
    const auto hooked_test = shard.find("is_patched(0x02000010)", hooked_case);
    test::require(hooked_case != std::string::npos &&
                      hooked_test < hooked_call,
                  "patch test precedes the block call in its own case");

    test::require(summary.uncovered_hooks ==
                      std::vector<uint32_t>{0x0200000Cu},
                  "a hook inside a block is reported as uncovered");
    const auto registry = read_file(root / "registry.cpp");
    require_contains(registry,
                     "std::array<uint32_t, 4> kPatchCoverage{{0x02000000, "
                     "0x02000010, 0x02000014, 0x02100000, }}",
                     "coverage = hook addresses minus the one inside a block");
    std::filesystem::remove_all(root);
}

void test_branch_override_is_sliced_into_own_block() {
    auto image = make_image({0x48000000, 0x60000000});
    image.relocations.push_back(Relocation{
        0, kTextAddress, nwiiu::analyzer::kRppcRel24, 0, {}, 0,
        0x03000000});
    Analysis analysis;
    add_block(analysis, kTextAddress);
    add_block(analysis, kTextAddress + 4);

    const auto output = std::filesystem::temp_directory_path() /
                        "nwiiu_project_generator_override_test";
    std::filesystem::remove_all(output);
    generate_native_project(image, analysis, output, profile());
    const auto shard = read_file(output / "block_0000.cpp");
    require_contains(
        shard,
        "relocated_branch_target(memory, 0x02000000, 0x48000000, "
        "0x03000000)",
        "branch relocation override reaches its block");
    require_contains(shard, "0x02000004: 0x60000000",
                     "unrelated block translated without override");
    std::filesystem::remove_all(output);
}

void test_strict_diagnostics_preserve_existing_output() {
    const auto output = std::filesystem::temp_directory_path() /
                        "nwiiu_project_generator_failure_test";
    std::filesystem::remove_all(output);
    std::filesystem::create_directories(output);
    {
        std::ofstream sentinel(output / "sentinel.txt", std::ios::binary);
        sentinel << "keep me";
    }

    const auto image = make_image({0x00000000, 0x04000000});
    Analysis analysis;
    add_block(analysis, kTextAddress);
    add_block(analysis, kTextAddress + 4);

    std::string diagnostic;
    try {
        generate_native_project(image, analysis, output, profile());
    } catch (const std::runtime_error& error) {
        diagnostic = error.what();
    }
    test::require(!diagnostic.empty(), "unsupported blocks reject project");
    require_contains(diagnostic, "0x02000000",
                     "diagnostic names first unsupported block");
    require_contains(diagnostic, "0x02000004",
                     "diagnostic aggregates second unsupported block");
    require_contains(diagnostic, "unsupported PowerPC instruction",
                     "diagnostic includes translation reason");
    require_contains(
        diagnostic,
        "instruction 0x02000000 (0x00000000): unsupported PowerPC instruction",
        "diagnostic identifies first guest instruction and raw word");
    require_contains(
        diagnostic,
        "instruction 0x02000004 (0x04000000): unsupported PowerPC instruction",
        "diagnostic identifies second guest instruction and raw word");
    test::require(read_file(output / "sentinel.txt") == "keep me",
                  "failed generation preserves existing directory");
    test::require(std::distance(std::filesystem::directory_iterator(output),
                                std::filesystem::directory_iterator{}) == 1,
                  "failed generation does not partially replace output");
    std::filesystem::remove_all(output);
}

// wwhd2 --interpreter-only: the runner, registry, module and program.cmake
// without any recompiled block, so a new title's renderer runner builds in a
// minute. Blocks are not even translated (an unsupported word does not fail
// the generation) and every hook address stays covered.
void test_interpreter_only_project() {
    auto image = make_image({0x60000000, 0x04000000, 0x4E800020});
    Analysis analysis;
    add_block(analysis, kTextAddress);
    add_block(analysis, kTextAddress + 4, 2);  // holds an unsupported word

    auto config = profile();
    config.hle_hooks = {{0x02000004u, "Yaz0Decode"}};
    nwiiu::recomp::ProjectOptions options;
    options.interpreter_only = true;

    const auto root = std::filesystem::temp_directory_path() /
                      "nwiiu_project_generator_interp_test";
    std::filesystem::remove_all(root);
    const auto summary =
        generate_native_project(image, analysis, root, config, options);

    const std::vector<std::filesystem::path> expected_files{
        "registry.cpp", "main.cpp", "module.cpp", "program.cmake"};
    test::require(summary.emitted_files == expected_files,
                  "interpreter-only emits no shard");
    test::require(summary.block_count == 0 && summary.instruction_count == 0 &&
                      summary.shard_count == 0,
                  "interpreter-only summary counts nothing");
    test::require(summary.uncovered_hooks.empty(),
                  "interpreter-only leaves no hook uncovered");
    for (const auto& entry : std::filesystem::directory_iterator(root)) {
        test::require(entry.path().filename().string().rfind("block_", 0) != 0,
                      "no block_NNNN.cpp on disk");
    }

    const auto cmake = read_file(root / "program.cmake");
    require_contains(cmake, "add_executable(wwhd-native",
                     "the renderer runner target is still emitted");
    test::require(cmake.find("block_") == std::string::npos,
                  "program.cmake lists no shard");
    const auto registry = read_file(root / "registry.cpp");
    require_contains(registry, "std::array<RecompiledBlock, 0> kRecompiledBlocks",
                     "empty block table");
    require_contains(registry, "std::array<uint32_t, 1> kPatchCoverage{{0x02000004, }}",
                     "the hook stays in the patch coverage");
    require_contains(registry, "void register_recompiled_blocks(",
                     "the runner's registration entry point exists");
    require_contains(read_file(root / "main.cpp"), "nwii::runtime::SplashRenderer",
                     "the runner keeps the renderer");

    // Same inputs without the option still translate (and fail on the word).
    bool threw = false;
    try {
        generate_native_project(image, analysis, root / "full", config);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    test::require(threw, "the default generation still translates every block");
    std::filesystem::remove_all(root);
}
// wwhd2 --only-functions: only functions containing a listed address are
// translated (an exec-profile subset); the rest stay with the interpreter.
void test_only_functions_subset() {
    auto image = make_image({0x60000000, 0x4E800020, 0x60000000, 0x4E800020,
                             0x60000000, 0x4E800020});
    Analysis analysis;
    add_block(analysis, kTextAddress, 2);       // function A: 0x02000000-08
    add_block(analysis, kTextAddress + 8, 2);   // function B: 0x02000008-10
    add_block(analysis, kTextAddress + 16, 2);  // function C: 0x02000010-18
    nwiiu::recomp::ProjectOptions options;
    options.only_functions = std::set<uint32_t>{kTextAddress + 12, 0x02100000u};
    const auto root = std::filesystem::temp_directory_path() /
                      "nwiiu_project_generator_only_test";
    std::filesystem::remove_all(root);
    const auto summary =
        generate_native_project(image, analysis, root, profile(), options);
    test::require(summary.block_count == 1 && summary.instruction_count == 2 &&
                      summary.functions_kept == 1 && summary.functions_total == 3,
                  "only the function containing 0x0200000C is translated");
    const auto shard = read_file(root / "block_0000.cpp");
    require_contains(shard, "recomp_02000008", "function B emitted");
    test::require(shard.find("recomp_02000000") == std::string::npos &&
                      shard.find("recomp_02000010") == std::string::npos,
                  "functions A and C stay with the interpreter");
    options.only_functions = std::set<uint32_t>{};
    const auto none = generate_native_project(image, analysis, root / "none", profile(), options);
    test::require(none.block_count == 0 && none.shard_count == 0 && none.functions_kept == 0,
                  "an empty list keeps no function");
    const auto all = generate_native_project(image, analysis, root / "all", profile());
    test::require(all.block_count == 3 && all.functions_kept == 3,
                  "without the option every function is translated");
    std::filesystem::remove_all(root);
}
} // namespace

// tphd-perf --tar: the archive holds the same files as the directory output,
// under "<directory name>/", with valid ustar headers; no directory is made.
struct TarMember {
    std::string name;
    char type{};
    std::string contents;
};
std::vector<TarMember> parse_ustar(const std::string& archive) {
    std::vector<TarMember> members;
    size_t at = 0;
    int zero_blocks = 0;
    while (at + 512 <= archive.size()) {
        const char* h = archive.data() + at;
        if (std::all_of(h, h + 512, [](char c) { return c == 0; })) {
            ++zero_blocks;
            at += 512;
            continue;
        }
        test::require(zero_blocks == 0, "ustar: zero blocks only at the end");
        test::require(std::string_view(h + 257, 5) == "ustar" && h[262] == '\0' &&
                          std::string_view(h + 263, 2) == "00",
                      "ustar magic and version");
        uint32_t sum = 0;
        for (int i = 0; i < 512; ++i)
            sum += (i >= 148 && i < 156) ? ' ' : static_cast<unsigned char>(h[i]);
        test::require(std::stoul(std::string(h + 148, 6), nullptr, 8) == sum,
                      "ustar header checksum");
        const size_t size = std::stoull(std::string(h + 124, 11), nullptr, 8);
        std::string name(h, strnlen(h, 100));
        const std::string prefix(h + 345, strnlen(h + 345, 155));
        if (!prefix.empty()) name = prefix + "/" + name;
        members.push_back({name, h[156], archive.substr(at + 512, size)});
        at += 512 + (size + 511) / 512 * 512;
    }
    test::require(zero_blocks == 2 && at == archive.size(), "ustar ends with two zero blocks");
    return members;
}

void test_tar_output_matches_directory_output() {
    auto image = make_image({0x60000000, 0x4E800020, 0x48000000});
    Analysis analysis;
    add_block(analysis, kTextAddress);
    add_block(analysis, kTextAddress + 4);
    const auto root = std::filesystem::temp_directory_path() / "nwiiu_project_tar_test";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const auto dir = root / "game";
    const auto summary = generate_native_project(image, analysis, dir, profile());
    nwiiu::recomp::ProjectOptions options;
    options.tar_path = (root / "game.tar").string();
    const auto never = root / "tar-only" / "game";
    const auto tar_summary = generate_native_project(image, analysis, never, profile(), options);
    test::require(!std::filesystem::exists(never) && !std::filesystem::exists(root / "tar-only"),
                  "--tar creates no output directory");
    test::require(tar_summary.emitted_files == summary.emitted_files, "same file list");
    const auto members = parse_ustar(read_file(root / "game.tar"));
    test::require(members.size() == summary.emitted_files.size() + 1, "directory + one member per file");
    test::require(members[0].name == "game/" && members[0].type == '5', "directory member first");
    for (size_t i = 0; i < summary.emitted_files.size(); ++i) {
        const auto& m = members[i + 1];
        test::require(m.type == '0', "regular file member");
        test::require(m.name == "game/" + summary.emitted_files[i].generic_string(),
                      "member named <directory>/<file>");
        test::require(m.contents == read_file(dir / summary.emitted_files[i]),
                      "member bytes equal the directory output");
    }
    // a member name that only fits through the ustar prefix field, and one that cannot fit
    std::ostringstream out;
    const std::string long_name = std::string(120, 'a') + "/" + std::string(90, 'b') + ".cpp";
    nwiiu::recomp::write_ustar(out, "d", {{long_name, "x"}}, 0);
    const auto parsed = parse_ustar(out.str());
    test::require(parsed.size() == 2 && parsed[1].name == "d/" + long_name &&
                      parsed[1].contents == "x",
                  "long names use the ustar prefix field");
    bool threw = false;
    try {
        std::ostringstream sink;
        nwiiu::recomp::write_ustar(sink, "d", {{std::string(300, 'c'), ""}}, 0);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    test::require(threw, "a name that cannot fit ustar is refused");
    const auto reject_path = [](std::string_view directory, const std::filesystem::path& member) {
        std::ostringstream sink;
        try {
            nwiiu::recomp::write_ustar(sink, directory, {{member, ""}}, 0);
        } catch (const std::invalid_argument&) {
            return sink.str().empty();
        }
        return false;
    };
    test::require(reject_path("..", "block.cpp"), "archive refuses a parent directory root");
    test::require(reject_path("game", "nested/../../block.cpp"), "archive refuses parent traversal");
    test::require(reject_path("game", "/block.cpp"), "archive refuses absolute file paths");
    std::filesystem::remove_all(root);
}

int main() {
    test_deterministic_project();
    test_profile_names_and_gates_reach_the_generated_project();
    test_patch_test_only_in_hooked_blocks();
    test_branch_override_is_sliced_into_own_block();
    test_strict_diagnostics_preserve_existing_output();
    test_tar_output_matches_directory_output();
    test_interpreter_only_project();
    test_only_functions_subset();
    return 0;
}

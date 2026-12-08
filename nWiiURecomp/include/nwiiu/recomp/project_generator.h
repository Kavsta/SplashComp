#pragma once

#include "nwiiu/analyzer/game_config.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <ostream>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nwiiu::analyzer {
struct Analysis;
struct RpxImage;
} // namespace nwiiu::analyzer

namespace nwiiu::recomp {
struct ProjectSummary {
    uint64_t block_count{};
    uint64_t instruction_count{};
    uint64_t shard_count{};
    std::vector<std::filesystem::path> emitted_files;
    // Profile hook addresses strictly inside a recompiled block. The chained
    // dispatchers cannot stop there, so the runtime refuses these hooks.
    std::vector<uint32_t> uncovered_hooks;
    // With ProjectOptions::only_functions: functions kept / functions analysed.
    uint64_t functions_kept{};
    uint64_t functions_total{};
};

struct ProjectOptions {
    // --chain-blocks (cschain F2): every block also ends in guarded tail calls
    // to its static successors (run only with NWIIU_BLOCK_CHAIN=1), and every
    // block is registered with its own function so NWIIU_NATIVE_CHAIN=2 can
    // enter it without the shard dispatcher. Off = unchanged output.
    bool chain_blocks{false};
    // --batch-accounting (cschain F3): blocks add pc/instruction count once
    // per block instead of per instruction; faults still see the exact pc and
    // count. Off = unchanged output.
    bool batch_accounting{false};
    // --lean-guard (pm19): the chain tails use the one-global lean guard
    // (block_chain.h chain_ok_lean); only with chain_blocks. Off = unchanged.
    bool lean_guard{false};
    // --interpreter-only (wwhd2 bring-up preview): emit the runner, registry,
    // module and program.cmake but no recompiled blocks, so `<prefix>-native`
    // builds in about a minute and runs the whole game through the
    // interpreter with the full renderer (--window). For looking at a new
    // title's menus before the multi-GB shard build exists; not for play.
    bool interpreter_only{false};
    // --only-functions <file> (wwhd2): translate only the functions that
    // contain at least one of these guest addresses (e.g. the PCs of an
    // NWIIU_EXEC_PROFILE run); every other function stays with the
    // interpreter. Unset = every function (unchanged output).
    std::optional<std::set<uint32_t>> only_functions;
    // Blocks per block_NNNN.cpp shard. Tests use small shards to get
    // cross-shard edges from a handful of blocks.
    size_t blocks_per_shard{128};
    // --tar <file|-> (tphd-perf 2026-12-08): write the generated project as
    // one POSIX ustar stream (members "<output-directory name>/<file>", the
    // same bytes) to this file, or to stdout for "-", instead of creating the
    // output directory. Lets a box without disk room for a ~1 GB export
    // stream it straight to the build machine (`... --tar - | zstd | ssh`).
    std::string tar_path;
};

// One generated file: path relative to the project directory, contents.
using GeneratedFile = std::pair<std::filesystem::path, std::string>;
// POSIX ustar archive of `files` under `directory/` (a directory member
// first, then regular files, mode 0644 / 0755 for the directory, the given
// mtime), ended by two zero blocks. Throws std::invalid_argument when a
// member name does not fit the ustar name / prefix fields.
void write_ustar(std::ostream& output, std::string_view directory,
                 const std::vector<GeneratedFile>& files, uint64_t mtime);

// The profile decides what the emitted project is called (`<prefix>-native`,
// `<prefix>-module`), which title id the module reports to the host, and which
// image the generated runner will accept. Everything it contributes is baked
// into the generated sources, so the built program never reads the .toml.
ProjectSummary generate_native_project(
    const analyzer::RpxImage& image, const analyzer::Analysis& analysis,
    const std::filesystem::path& output_directory,
    const analyzer::GameConfig& config);
ProjectSummary generate_native_project(
    const analyzer::RpxImage& image, const analyzer::Analysis& analysis,
    const std::filesystem::path& output_directory,
    const analyzer::GameConfig& config, const ProjectOptions& options);
} // namespace nwiiu::recomp

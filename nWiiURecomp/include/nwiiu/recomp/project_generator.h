#pragma once

#include "nwiiu/analyzer/game_config.h"

#include <cstdint>
#include <filesystem>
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
    // Blocks per block_NNNN.cpp shard. Tests use small shards to get
    // cross-shard edges from a handful of blocks.
    size_t blocks_per_shard{128};
};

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

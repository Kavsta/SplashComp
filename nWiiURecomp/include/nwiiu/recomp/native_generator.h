#pragma once

#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>

namespace nwiiu::recomp {
// A recompiled block another block may enter directly.
struct ChainTarget {
    uint32_t instruction_count{};
    std::string symbol;
};

// Optional block flavour (recompiler option --chain-blocks, cschain F2). The
// default (no options) output is unchanged.
struct NativeBlockOptions {
    // End the block with a guarded tail call into each static successor found
    // in chain_targets (block_chain.h: runtime gate NWIIU_BLOCK_CHAIN, budget,
    // patch, executor tests). Needs clang musttail; elsewhere it compiles out.
    bool chain{false};
    std::map<uint32_t, ChainTarget> chain_targets;
    // Recompiler option --batch-accounting (cschain F3): no per-instruction
    // pc/instruction_count update. The pc is a literal per instruction (dead
    // stores fold away), the count is added once at the block end, and a
    // fault inside the block materialises both exactly (batch_accounting.h).
    bool batch_accounting{false};
    // Recompiler option --lean-guard (pm19): the chain tails test the gate and
    // the patch bracket through one global (g_chain_gate) and chain_ok_lean
    // instead of g_block_chain + chain_ok; the same decisions, about half the
    // host instructions per block edge. Only meaningful with `chain`.
    bool lean_guard{false};
};

std::string generate_native_block(
    std::string_view name, uint32_t start_address,
    std::span<const uint32_t> instructions,
    const std::map<uint32_t, uint32_t>& branch_overrides);
std::string generate_native_block(
    std::string_view name, uint32_t start_address,
    std::span<const uint32_t> instructions,
    const std::map<uint32_t, uint32_t>& branch_overrides,
    const NativeBlockOptions& options);
std::string generate_native_function(
    std::string_view name, uint32_t start_address,
    std::span<const uint32_t> instructions,
    const std::map<uint32_t, uint32_t>& branch_overrides);
} // namespace nwiiu::recomp

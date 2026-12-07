#pragma once

#include "runtime/cpu_context.h"
#include "runtime/patch_guard.h"

#include <cstdint>

// Direct block-to-block edges for recompiled code generated with
// `nwiiu-recompile --chain-blocks` (cschain 2026-12-05). A block whose static
// successor (taken branch target, fall-through, call target) is itself a
// recompiled block ends with a guarded tail call into it instead of returning
// to the shard dispatcher. The guard is exactly the set of tests the
// dispatcher and Executor::run_slice apply before entering a block:
//   - an executor is driving the code (external hosts keep their per-block
//     relocated-word and first-word checks, which only run without one);
//   - the remaining instruction budget holds the whole target block, so the
//     slice ends at the same instruction count as before;
//   - no runtime patch overlaps the target (one flag load when none exist).
// Imports and hookable addresses are never chain targets (the generator leaves
// them out), so HLE calls and profile hooks still go through the executor.
// When any test fails the block simply returns with cpu.pc at the target, and
// the dispatcher or executor makes the same decision it always made.
// The tails are compiled in only with clang's musttail (flat host stack) and
// run only while g_block_chain is set (NWIIU_BLOCK_CHAIN=1, default off).
#if defined(__clang__) && defined(__has_cpp_attribute)
#if __has_cpp_attribute(clang::musttail)
#define NWII_CAN_CHAIN 1
#define NWII_MUSTTAIL [[clang::musttail]]
#endif
#endif
#ifndef NWII_CAN_CHAIN
#define NWII_CAN_CHAIN 0
#define NWII_MUSTTAIL
#endif

namespace nwii::runtime {
// NWIIU_BLOCK_CHAIN=1 (and no per-dispatch diagnostic env such as
// NWIIU_DISPATCH_RING / NWIIU_WATCH_RANGE / NWIIU_OPEN_TRACE /
// NWIIU_OPEN_PROFILE / NWIIU_PC_SAMPLE) turns the generated tails on.
extern bool g_block_chain;
void set_block_chain(bool enabled);  // tests
// True when any per-dispatch diagnostic that has to observe every executor
// dispatch is enabled; chaining and the lean executor loop stay off then.
bool dispatch_diagnostics_enabled();

inline bool chain_ok(const CPUContext& cpu, uint32_t target,
                     uint32_t instructions) {
    const uint64_t count = cpu.instruction_count;
    const uint64_t end = cpu.native_instruction_endpoint;
    return cpu.native_executor != nullptr && count < end &&
           instructions <= end - count &&
           !(g_patch_any && range_has_patch(target, instructions));
}

// --lean-guard variant of chain_ok: the same decision, with the patch test
// reduced to two compares against the effective bracket in g_chain_gate (see
// patch_guard.h) and slow-path calls only for a block range that overlaps it.
inline bool chain_ok_lean(const CPUContext& cpu, uint32_t target,
                          uint32_t instructions) {
    const uint64_t count = cpu.instruction_count;
    const uint64_t end = cpu.native_instruction_endpoint;
    return cpu.native_executor != nullptr && count < end &&
           instructions <= end - count &&
           (static_cast<uint64_t>(target) +
                    static_cast<uint64_t>(instructions) * 4 <=
                g_chain_gate.lo ||
            target > g_chain_gate.hi ||
            !range_has_patch_slow(target, instructions));
}
} // namespace nwii::runtime

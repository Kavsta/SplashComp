#pragma once

#include "runtime/cpu_context.h"

#include <cstdint>

// Batched pc / instruction-count accounting for recompiled blocks generated
// with `nwiiu-recompile --batch-accounting` (cschain F3, 2026-12-05).
//
// A plain block increments cpu.instruction_count and advances cpu.pc on every
// guest instruction. A batched block instead
//   - stores the literal pc of each instruction before it (the compiler drops
//     every store nothing can observe, so in practice one constant store before
//     each call that may throw), and
//   - adds the block's instruction count once, after its last instruction.
// Nothing outside the block can observe the count in between: blocks are
// straight-line code, HLE imports and patches are only entered by the
// executor after a block returned, and the budget tests (dispatcher, chain
// tails, executor) all run at block boundaries.
// The one path that leaves a block in the middle is a thrown exception
// (GuestFault from a memory slow path, an unaligned branch target, tw,
// unsupported SPR, ...). Every helper throws before it moves cpu.pc, so at
// that point cpu.pc is the literal of the throwing instruction; the block's
// handler calls batch_fault, which adds the instructions up to and including
// it - the value the per-instruction count held - and rethrows. So every
// catcher sees exactly the pc and count the unbatched code produced.
namespace nwii::runtime {
[[gnu::cold, gnu::noinline]] inline void batch_fault(CPUContext& cpu,
                                                      uint32_t block_start) {
    cpu.instruction_count += ((cpu.pc - block_start) >> 2) + 1;
}
} // namespace nwii::runtime

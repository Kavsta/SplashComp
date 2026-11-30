#pragma once

#include "runtime/cpu_context.h"

#include <cstdint>

namespace nwii::runtime {
// Lets a native hook hand one dispatch back to the guest code it replaces:
// after request_patch_bypass(cpu, pc), the next time this host thread's
// executor reaches `pc` with the same CPU context it runs the guest
// instructions there (interpreted) instead of calling the patch. Used by
// verify modes, which must run the original code next to the native one, and
// by hooks that decline an input they cannot handle exactly.
//
// Kept out of executor.h on purpose: every generated block includes that
// header, and a change there rebuilds the whole program.
void request_patch_bypass(const CPUContext& cpu, uint32_t pc);
// True (and clears the request) when the pending request matches.
bool consume_patch_bypass(const CPUContext& cpu, uint32_t pc);
} // namespace nwii::runtime

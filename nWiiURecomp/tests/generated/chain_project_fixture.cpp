#include "runtime/executor.h"
#include "runtime/patch_guard.h"

#include "runtime/cpu_context.h"
#include "runtime/memory.h"
#include "runtime/ppc_semantics.h"
#include "runtime/block_chain.h"
#if NWII_CAN_CHAIN
extern "C" void recomp_02000030(nwii::runtime::CPUContext&, nwii::runtime::GuestMemory&);
#endif

extern "C" void recomp_02000000(nwii::runtime::CPUContext& cpu,
                               nwii::runtime::GuestMemory& memory) {
    (void)memory;
    // 0x02000000: 0x38630001
    ++cpu.instruction_count;
    cpu.gpr[3] = cpu.gpr[3] + static_cast<uint32_t>(1);
    cpu.pc += 4;
    // 0x02000004: 0x4800002D
    ++cpu.instruction_count;
    nwii::runtime::ppc::b(cpu, 0x02000030, true);
#if NWII_CAN_CHAIN
    if (nwii::runtime::g_block_chain) {
        if (cpu.pc == 0x02000030 && nwii::runtime::chain_ok(cpu, 0x02000030, 2)) {
            NWII_MUSTTAIL return recomp_02000030(cpu, memory);
        }
    }
#endif
}

#include "runtime/cpu_context.h"
#include "runtime/memory.h"
#include "runtime/ppc_semantics.h"
#include "runtime/block_chain.h"
#if NWII_CAN_CHAIN
extern "C" void recomp_02000000(nwii::runtime::CPUContext&, nwii::runtime::GuestMemory&);
extern "C" void recomp_02000014(nwii::runtime::CPUContext&, nwii::runtime::GuestMemory&);
#endif

extern "C" void recomp_02000008(nwii::runtime::CPUContext& cpu,
                               nwii::runtime::GuestMemory& memory) {
    (void)memory;
    // 0x02000008: 0x38840002
    ++cpu.instruction_count;
    cpu.gpr[4] = cpu.gpr[4] + static_cast<uint32_t>(2);
    cpu.pc += 4;
    // 0x0200000C: 0x2C030006
    ++cpu.instruction_count;
    nwii::runtime::ppc::cmpi(cpu, 0, 3, 6);
    // 0x02000010: 0x4180FFF0
    ++cpu.instruction_count;
    nwii::runtime::ppc::bc(cpu, 0x02000000, 12, 0, false);
#if NWII_CAN_CHAIN
    if (nwii::runtime::g_block_chain) {
        if (cpu.pc == 0x02000000 && nwii::runtime::chain_ok(cpu, 0x02000000, 2)) {
            NWII_MUSTTAIL return recomp_02000000(cpu, memory);
        }
        if (cpu.pc == 0x02000014 && nwii::runtime::chain_ok(cpu, 0x02000014, 1)) {
            NWII_MUSTTAIL return recomp_02000014(cpu, memory);
        }
    }
#endif
}

extern "C" void dispatch_recompiled_blocks_0000(nwii::runtime::CPUContext& cpu, nwii::runtime::GuestMemory& memory) {
    while (cpu.instruction_count < cpu.native_instruction_endpoint) {
        switch (cpu.pc) {
        case 0x02000000:
            if (nwii::runtime::range_has_patch(0x02000000, 2)) return;
            // ponytail: one host read per block; add a code-patch generation callback if profiling warrants it.
            if (cpu.native_executor == nullptr &&
                memory.read32(0x02000000, 0x02000000) != 0x38630001) return;
            if (2 > cpu.native_instruction_endpoint - cpu.instruction_count) return;
            recomp_02000000(cpu, memory);
            break;
        case 0x02000008:
            if (nwii::runtime::range_has_patch(0x02000008, 3)) return;
            // ponytail: one host read per block; add a code-patch generation callback if profiling warrants it.
            if (cpu.native_executor == nullptr &&
                memory.read32(0x02000008, 0x02000008) != 0x38840002) return;
            if (3 > cpu.native_instruction_endpoint - cpu.instruction_count) return;
            recomp_02000008(cpu, memory);
            break;
        default:
            return;
        }
    }
}

void register_recompiled_blocks_0000(nwii::runtime::Executor& executor) {
    executor.register_native(0x02000000, 2, &dispatch_recompiled_blocks_0000, &recomp_02000000);
    executor.register_native(0x02000008, 3, &dispatch_recompiled_blocks_0000, &recomp_02000008);
}
#include "runtime/executor.h"
#include "runtime/patch_guard.h"

#include "runtime/cpu_context.h"
#include "runtime/memory.h"
#include "runtime/ppc_semantics.h"

extern "C" void recomp_02000014(nwii::runtime::CPUContext& cpu,
                               nwii::runtime::GuestMemory& memory) {
    (void)memory;
    // 0x02000014: 0x480000ED
    ++cpu.instruction_count;
    nwii::runtime::ppc::b(cpu, 0x02000100, true);
}

#include "runtime/cpu_context.h"
#include "runtime/memory.h"
#include "runtime/ppc_semantics.h"

extern "C" void recomp_02000018(nwii::runtime::CPUContext& cpu,
                               nwii::runtime::GuestMemory& memory) {
    (void)memory;
    // 0x02000018: 0x38A50005
    ++cpu.instruction_count;
    cpu.gpr[5] = cpu.gpr[5] + static_cast<uint32_t>(5);
    cpu.pc += 4;
    // 0x0200001C: 0x48000008
    ++cpu.instruction_count;
    nwii::runtime::ppc::b(cpu, 0x02000024, false);
}

extern "C" void dispatch_recompiled_blocks_0001(nwii::runtime::CPUContext& cpu, nwii::runtime::GuestMemory& memory) {
    while (cpu.instruction_count < cpu.native_instruction_endpoint) {
        switch (cpu.pc) {
        case 0x02000014:
            if (nwii::runtime::range_has_patch(0x02000014, 1)) return;
            // ponytail: one host read per block; add a code-patch generation callback if profiling warrants it.
            if (cpu.native_executor == nullptr &&
                memory.read32(0x02000014, 0x02000014) != 0x480000ED) return;
            if (1 > cpu.native_instruction_endpoint - cpu.instruction_count) return;
            recomp_02000014(cpu, memory);
            break;
        case 0x02000018:
            if (nwii::runtime::range_has_patch(0x02000018, 2)) return;
            // ponytail: one host read per block; add a code-patch generation callback if profiling warrants it.
            if (cpu.native_executor == nullptr &&
                memory.read32(0x02000018, 0x02000018) != 0x38A50005) return;
            if (2 > cpu.native_instruction_endpoint - cpu.instruction_count) return;
            recomp_02000018(cpu, memory);
            break;
        default:
            return;
        }
    }
}

void register_recompiled_blocks_0001(nwii::runtime::Executor& executor) {
    executor.register_native(0x02000014, 1, &dispatch_recompiled_blocks_0001, &recomp_02000014);
    executor.register_native(0x02000018, 2, &dispatch_recompiled_blocks_0001, &recomp_02000018);
}
#include "runtime/executor.h"
#include "runtime/patch_guard.h"

#include "runtime/cpu_context.h"
#include "runtime/memory.h"
#include "runtime/ppc_semantics.h"

extern "C" void recomp_02000020(nwii::runtime::CPUContext& cpu,
                               nwii::runtime::GuestMemory& memory) {
    (void)memory;
    // 0x02000020: 0x60000000
    ++cpu.instruction_count;
    cpu.gpr[0] = cpu.gpr[0] | 0;
    cpu.pc += 4;
    cpu.pc = 0x02000024;
}

#include "runtime/cpu_context.h"
#include "runtime/memory.h"
#include "runtime/ppc_semantics.h"
#include "runtime/block_chain.h"
#if NWII_CAN_CHAIN
extern "C" void recomp_02000040(nwii::runtime::CPUContext&, nwii::runtime::GuestMemory&);
#endif

extern "C" void recomp_02000024(nwii::runtime::CPUContext& cpu,
                               nwii::runtime::GuestMemory& memory) {
    (void)memory;
    // 0x02000024: 0x80E80000
    ++cpu.instruction_count;
    cpu.gpr[7] = memory.read32(cpu.gpr[8] + static_cast<uint32_t>(0), cpu.pc);
    cpu.pc += 4;
    // 0x02000028: 0x48000018
    ++cpu.instruction_count;
    nwii::runtime::ppc::b(cpu, 0x02000040, false);
#if NWII_CAN_CHAIN
    if (nwii::runtime::g_block_chain) {
        if (cpu.pc == 0x02000040 && nwii::runtime::chain_ok(cpu, 0x02000040, 2)) {
            NWII_MUSTTAIL return recomp_02000040(cpu, memory);
        }
    }
#endif
}

extern "C" void dispatch_recompiled_blocks_0002(nwii::runtime::CPUContext& cpu, nwii::runtime::GuestMemory& memory) {
    while (cpu.instruction_count < cpu.native_instruction_endpoint) {
        switch (cpu.pc) {
        case 0x02000020:
            if (nwii::runtime::range_has_patch(0x02000020, 1)) return;
            // ponytail: one host read per block; add a code-patch generation callback if profiling warrants it.
            if (cpu.native_executor == nullptr &&
                memory.read32(0x02000020, 0x02000020) != 0x60000000) return;
            if (1 > cpu.native_instruction_endpoint - cpu.instruction_count) return;
            recomp_02000020(cpu, memory);
            break;
        case 0x02000024:
            if (nwii::runtime::range_has_patch(0x02000024, 2)) return;
            if (cpu.native_executor != nullptr &&
                cpu.native_executor->is_patched(0x02000024)) return;
            // ponytail: one host read per block; add a code-patch generation callback if profiling warrants it.
            if (cpu.native_executor == nullptr &&
                memory.read32(0x02000024, 0x02000024) != 0x80E80000) return;
            if (2 > cpu.native_instruction_endpoint - cpu.instruction_count) return;
            recomp_02000024(cpu, memory);
            break;
        default:
            return;
        }
    }
}

void register_recompiled_blocks_0002(nwii::runtime::Executor& executor) {
    executor.register_native(0x02000020, 1, &dispatch_recompiled_blocks_0002, &recomp_02000020);
    executor.register_native(0x02000024, 2, &dispatch_recompiled_blocks_0002, &recomp_02000024);
}
#include "runtime/executor.h"
#include "runtime/patch_guard.h"

#include "runtime/cpu_context.h"
#include "runtime/memory.h"
#include "runtime/ppc_semantics.h"
#include "runtime/block_chain.h"
#if NWII_CAN_CHAIN
extern "C" void recomp_02000030(nwii::runtime::CPUContext&, nwii::runtime::GuestMemory&);
#endif

extern "C" void recomp_0200002C(nwii::runtime::CPUContext& cpu,
                               nwii::runtime::GuestMemory& memory) {
    (void)memory;
    // 0x0200002C: 0x60000000
    ++cpu.instruction_count;
    cpu.gpr[0] = cpu.gpr[0] | 0;
    cpu.pc += 4;
    cpu.pc = 0x02000030;
#if NWII_CAN_CHAIN
    if (nwii::runtime::g_block_chain) {
        if (cpu.pc == 0x02000030 && nwii::runtime::chain_ok(cpu, 0x02000030, 2)) {
            NWII_MUSTTAIL return recomp_02000030(cpu, memory);
        }
    }
#endif
}

#include "runtime/cpu_context.h"
#include "runtime/memory.h"
#include "runtime/ppc_semantics.h"

extern "C" void recomp_02000030(nwii::runtime::CPUContext& cpu,
                               nwii::runtime::GuestMemory& memory) {
    (void)memory;
    // 0x02000030: 0x38C60003
    ++cpu.instruction_count;
    cpu.gpr[6] = cpu.gpr[6] + static_cast<uint32_t>(3);
    cpu.pc += 4;
    // 0x02000034: 0x4E800020
    ++cpu.instruction_count;
    nwii::runtime::ppc::bclr(cpu, 0x14, 0, false);
}

extern "C" void dispatch_recompiled_blocks_0003(nwii::runtime::CPUContext& cpu, nwii::runtime::GuestMemory& memory) {
    while (cpu.instruction_count < cpu.native_instruction_endpoint) {
        switch (cpu.pc) {
        case 0x0200002C:
            if (nwii::runtime::range_has_patch(0x0200002C, 1)) return;
            // ponytail: one host read per block; add a code-patch generation callback if profiling warrants it.
            if (cpu.native_executor == nullptr &&
                memory.read32(0x0200002C, 0x0200002C) != 0x60000000) return;
            if (1 > cpu.native_instruction_endpoint - cpu.instruction_count) return;
            recomp_0200002C(cpu, memory);
            break;
        case 0x02000030:
            if (nwii::runtime::range_has_patch(0x02000030, 2)) return;
            // ponytail: one host read per block; add a code-patch generation callback if profiling warrants it.
            if (cpu.native_executor == nullptr &&
                memory.read32(0x02000030, 0x02000030) != 0x38C60003) return;
            if (2 > cpu.native_instruction_endpoint - cpu.instruction_count) return;
            recomp_02000030(cpu, memory);
            break;
        default:
            return;
        }
    }
}

void register_recompiled_blocks_0003(nwii::runtime::Executor& executor) {
    executor.register_native(0x0200002C, 1, &dispatch_recompiled_blocks_0003, &recomp_0200002C);
    executor.register_native(0x02000030, 2, &dispatch_recompiled_blocks_0003, &recomp_02000030);
}
#include "runtime/executor.h"
#include "runtime/patch_guard.h"

#include "runtime/cpu_context.h"
#include "runtime/memory.h"
#include "runtime/ppc_semantics.h"
#include "runtime/block_chain.h"
#if NWII_CAN_CHAIN
extern "C" void recomp_02000040(nwii::runtime::CPUContext&, nwii::runtime::GuestMemory&);
#endif

extern "C" void recomp_02000038(nwii::runtime::CPUContext& cpu,
                               nwii::runtime::GuestMemory& memory) {
    (void)memory;
    // 0x02000038: 0x60000000
    ++cpu.instruction_count;
    cpu.gpr[0] = cpu.gpr[0] | 0;
    cpu.pc += 4;
    // 0x0200003C: 0x60000000
    ++cpu.instruction_count;
    cpu.gpr[0] = cpu.gpr[0] | 0;
    cpu.pc += 4;
    cpu.pc = 0x02000040;
#if NWII_CAN_CHAIN
    if (nwii::runtime::g_block_chain) {
        if (cpu.pc == 0x02000040 && nwii::runtime::chain_ok(cpu, 0x02000040, 2)) {
            NWII_MUSTTAIL return recomp_02000040(cpu, memory);
        }
    }
#endif
}

#include "runtime/cpu_context.h"
#include "runtime/memory.h"
#include "runtime/ppc_semantics.h"

extern "C" void recomp_02000040(nwii::runtime::CPUContext& cpu,
                               nwii::runtime::GuestMemory& memory) {
    (void)memory;
    // 0x02000040: 0x39290002
    ++cpu.instruction_count;
    cpu.gpr[9] = cpu.gpr[9] + static_cast<uint32_t>(2);
    cpu.pc += 4;
    // 0x02000044: 0x480000C1
    ++cpu.instruction_count;
    nwii::runtime::ppc::b(cpu, 0x02000104, true);
}

extern "C" void dispatch_recompiled_blocks_0004(nwii::runtime::CPUContext& cpu, nwii::runtime::GuestMemory& memory) {
    while (cpu.instruction_count < cpu.native_instruction_endpoint) {
        switch (cpu.pc) {
        case 0x02000038:
            if (nwii::runtime::range_has_patch(0x02000038, 2)) return;
            // ponytail: one host read per block; add a code-patch generation callback if profiling warrants it.
            if (cpu.native_executor == nullptr &&
                memory.read32(0x02000038, 0x02000038) != 0x60000000) return;
            if (2 > cpu.native_instruction_endpoint - cpu.instruction_count) return;
            recomp_02000038(cpu, memory);
            break;
        case 0x02000040:
            if (nwii::runtime::range_has_patch(0x02000040, 2)) return;
            if (cpu.native_executor == nullptr &&
                memory.read32(0x02000040, 0x02000040) != 0x39290002) return;
            if (2 > cpu.native_instruction_endpoint - cpu.instruction_count) return;
            recomp_02000040(cpu, memory);
            break;
        default:
            return;
        }
    }
}

void register_recompiled_blocks_0004(nwii::runtime::Executor& executor) {
    executor.register_native(0x02000038, 2, &dispatch_recompiled_blocks_0004, &recomp_02000038);
    executor.register_native(0x02000040, 2, &dispatch_recompiled_blocks_0004, &recomp_02000040);
}

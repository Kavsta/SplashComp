#include "runtime/cpu_context.h"
#include "runtime/memory.h"
#include "runtime/ppc_semantics.h"

extern "C" void batch_fault_plain(nwii::runtime::CPUContext& cpu,
                               nwii::runtime::GuestMemory& memory) {
    (void)memory;
    // 0x02100000: 0x38630001
    ++cpu.instruction_count;
    cpu.gpr[3] = cpu.gpr[3] + static_cast<uint32_t>(1);
    cpu.pc += 4;
    // 0x02100004: 0x80940000
    ++cpu.instruction_count;
    cpu.gpr[4] = memory.read32(cpu.gpr[20] + static_cast<uint32_t>(0), cpu.pc);
    cpu.pc += 4;
    // 0x02100008: 0x38A50001
    ++cpu.instruction_count;
    cpu.gpr[5] = cpu.gpr[5] + static_cast<uint32_t>(1);
    cpu.pc += 4;
    // 0x0210000C: 0x80D50000
    ++cpu.instruction_count;
    cpu.gpr[6] = memory.read32(cpu.gpr[21] + static_cast<uint32_t>(0), cpu.pc);
    cpu.pc += 4;
    // 0x02100010: 0x90760004
    ++cpu.instruction_count;
    memory.write32(cpu.gpr[22] + static_cast<uint32_t>(4), cpu.gpr[3], cpu.pc);
    cpu.pc += 4;
    // 0x02100014: 0x38E70001
    ++cpu.instruction_count;
    cpu.gpr[7] = cpu.gpr[7] + static_cast<uint32_t>(1);
    cpu.pc += 4;
    // 0x02100018: 0x81170000
    ++cpu.instruction_count;
    cpu.gpr[8] = memory.read32(cpu.gpr[23] + static_cast<uint32_t>(0), cpu.pc);
    cpu.pc += 4;
    // 0x0210001C: 0x480000E5
    ++cpu.instruction_count;
    nwii::runtime::ppc::b(cpu, 0x02100100, true);
}

#include "runtime/cpu_context.h"
#include "runtime/memory.h"
#include "runtime/ppc_semantics.h"
#include "runtime/batch_accounting.h"

extern "C" void batch_fault_batched(nwii::runtime::CPUContext& cpu,
                               nwii::runtime::GuestMemory& memory) {
    (void)memory;
    try {
    // 0x02100000: 0x38630001
    cpu.pc = 0x02100000;
    cpu.gpr[3] = cpu.gpr[3] + static_cast<uint32_t>(1);
    cpu.pc += 4;
    // 0x02100004: 0x80940000
    cpu.pc = 0x02100004;
    cpu.gpr[4] = memory.read32(cpu.gpr[20] + static_cast<uint32_t>(0), cpu.pc);
    cpu.pc += 4;
    // 0x02100008: 0x38A50001
    cpu.pc = 0x02100008;
    cpu.gpr[5] = cpu.gpr[5] + static_cast<uint32_t>(1);
    cpu.pc += 4;
    // 0x0210000C: 0x80D50000
    cpu.pc = 0x0210000C;
    cpu.gpr[6] = memory.read32(cpu.gpr[21] + static_cast<uint32_t>(0), cpu.pc);
    cpu.pc += 4;
    // 0x02100010: 0x90760004
    cpu.pc = 0x02100010;
    memory.write32(cpu.gpr[22] + static_cast<uint32_t>(4), cpu.gpr[3], cpu.pc);
    cpu.pc += 4;
    // 0x02100014: 0x38E70001
    cpu.pc = 0x02100014;
    cpu.gpr[7] = cpu.gpr[7] + static_cast<uint32_t>(1);
    cpu.pc += 4;
    // 0x02100018: 0x81170000
    cpu.pc = 0x02100018;
    cpu.gpr[8] = memory.read32(cpu.gpr[23] + static_cast<uint32_t>(0), cpu.pc);
    cpu.pc += 4;
    // 0x0210001C: 0x480000E5
    cpu.pc = 0x0210001C;
    nwii::runtime::ppc::b(cpu, 0x02100100, true);
    } catch (...) {
        nwii::runtime::batch_fault(cpu, 0x02100000);
        throw;
    }
    cpu.instruction_count += 8;
}

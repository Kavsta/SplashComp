// pm19 NWIIU_LEAN_IMPORT: Executor::lean_dispatch handles import calls in its
// own loop. A synthetic program of two native blocks calling two imports
// (leaf, then a scenario handler) is run to completion under every quantum
// 1..14 with the switch off and on (native chain 1); every slice boundary
// (category, pc, lr, instruction count, registers, handler call count, stop
// kind) must be identical, for every action a handler can return and for a
// guest fault, a missing handler and a diagnostic that keeps the full path.
#undef NDEBUG
#include "runtime/executor.h"
#include "runtime/lean_import.h"
#include "test_support.h"

#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace {
using nwii::runtime::CPUContext;
using nwii::runtime::ExecutionImage;
using nwii::runtime::Executor;
using nwii::runtime::GuestFault;
using nwii::runtime::GuestMemory;
using nwii::runtime::HleAction;
using nwii::runtime::SliceCategory;

constexpr uint32_t kA = 0x02000000;  // 2 instructions, calls kLeaf
constexpr uint32_t kB = 0x02000008;  // 3 instructions, loops to A / calls kTail
constexpr uint32_t kLeaf = 0xC0000010;
constexpr uint32_t kTail = 0xC0000020;
constexpr uint32_t kRounds = 6;

void block_a(CPUContext& cpu, GuestMemory&) {
    cpu.gpr[3] += 1;
    cpu.instruction_count += 2;
    cpu.lr = kB;
    cpu.pc = kLeaf;
}
void block_b(CPUContext& cpu, GuestMemory&) {
    cpu.gpr[4] += 1;
    cpu.instruction_count += 3;
    if (cpu.gpr[4] >= kRounds) {
        cpu.lr = 0x02000100;
        cpu.pc = kTail;
    } else {
        cpu.pc = kA;
    }
}

enum class Scenario { leaf, reschedule, exit_action, legacy_exit, fault, missing_tail };

struct Run {
    Scenario scenario;
    uint32_t calls = 0, blocked = 0;
    std::string trace;
};

std::string describe(const CPUContext& cpu, const nwii::runtime::ExecutionSlice& slice,
                     const Run& run) {
    std::ostringstream out;
    out << "cat=" << static_cast<int>(slice.category) << " pc=" << std::hex << cpu.pc
        << " lr=" << cpu.lr << std::dec << " n=" << cpu.instruction_count
        << " r3=" << cpu.gpr[3] << " r4=" << cpu.gpr[4] << " r5=" << cpu.gpr[5]
        << " run=" << cpu.running << " calls=" << run.calls << " blk=" << run.blocked;
    if (slice.terminal) {
        out << " stop=" << static_cast<int>(slice.terminal->category) << " '"
            << slice.terminal->reason << "' " << slice.terminal->module << "::"
            << slice.terminal->symbol << " spc=" << std::hex << slice.terminal->pc
            << " fa=" << slice.terminal->fault_address << std::dec
            << " sn=" << slice.terminal->instruction_count;
    }
    out << "\n";
    return out.str();
}

std::string run_program(Scenario scenario, bool lean, uint64_t quantum) {
    nwii::runtime::set_lean_import_override(lean ? 1 : 0);
    ExecutionImage image;
    image.imports.emplace(kLeaf, nwii::runtime::ImportTarget{"coreinit", "Leaf"});
    image.imports.emplace(kTail, nwii::runtime::ImportTarget{"coreinit", "Tail"});
    Executor executor(image);
    executor.set_native_chain(1);
    executor.register_native(kA, 2, block_a);
    executor.register_native(kB, 3, block_b);
    Run run{scenario};
    executor.register_hle(
        kLeaf, [&run](CPUContext& cpu, GuestMemory&) {
            ++run.calls;
            cpu.gpr[5] += cpu.gpr[3];
            if (run.scenario == Scenario::reschedule && run.calls % 3 == 0 &&
                run.blocked < run.calls / 3) {
                ++run.blocked;
                --run.calls;  // the import runs again after the reschedule
                return HleAction::reschedule;
            }
            return HleAction::return_to_lr;
        });
    if (scenario != Scenario::missing_tail) {
        executor.register_hle(
            kTail, [&run](CPUContext& cpu, GuestMemory&) {
                ++run.calls;
                switch (run.scenario) {
                case Scenario::exit_action: return HleAction::exit;
                case Scenario::legacy_exit: cpu.running = false; return HleAction::return_to_lr;
                case Scenario::fault:
                    throw GuestFault("synthetic", 0x10, 4, cpu.pc,
                                     nwii::runtime::MemoryAccess::read);
                default: cpu.gpr[6] = 77; return HleAction::exit;
                }
            });
    }
    CPUContext cpu;
    cpu.pc = kA;
    for (int slice_index = 0; slice_index < 400; ++slice_index) {
        const auto slice = executor.run_slice(cpu, cpu.instruction_count + quantum);
        run.trace += describe(cpu, slice, run);
        if (slice.category == SliceCategory::terminal) break;
    }
    nwii::runtime::set_lean_import_override(-1);
    return run.trace;
}

void compare(Scenario scenario, const char* name) {
    size_t slices = 0;
    for (uint64_t quantum = 1; quantum <= 14; ++quantum) {
        const std::string off = run_program(scenario, false, quantum);
        const std::string on = run_program(scenario, true, quantum);
        test::require(off == on, std::string(name) + ": quantum " +
                                     std::to_string(quantum) + "\n--- off\n" + off +
                                     "--- on\n" + on);
        for (char c : off) slices += c == '\n';
    }
    test::require(slices > 15, std::string(name) + " ran a real program: " + std::to_string(slices) + "\n" + run_program(scenario, true, 5));
}
} // namespace

// `lean_import_test census` runs under NWIIU_HLE_CENSUS=1 (ctest): a diagnostic
// the full iteration honours keeps imports out of the lean loop, so both arms
// take the same path and still agree.
int main(int argc, char**) {
    if (argc > 1) std::puts("diagnostic env set: lean path stays off");
    compare(Scenario::leaf, "leaf imports");
    compare(Scenario::reschedule, "reschedule action");
    compare(Scenario::exit_action, "exit action");
    compare(Scenario::legacy_exit, "running=false from a handler");
    compare(Scenario::fault, "guest fault in a handler");
    compare(Scenario::missing_tail, "missing handler stops with the same state");
    // The switch really moves imports into the lean loop (and off = none).
    {
        const uint64_t before = nwii::runtime::lean_import_calls();
        run_program(Scenario::leaf, false, 1000);
        test::require(nwii::runtime::lean_import_calls() == before,
                      "off: no import is handled by the lean loop");
        run_program(Scenario::leaf, true, 1000);
        const uint64_t handled = nwii::runtime::lean_import_calls() - before;
        test::require(argc > 1 ? handled == 0 : handled == 7,
                      "on: the 7 imports run in the lean loop (0 under a "
                      "diagnostic env): " + std::to_string(handled));
    }
    // The leaf scenario really finishes: 6 rounds, r5 = 1+2+...+6 = 21.
    {
        const std::string t = run_program(Scenario::leaf, true, 1000);
        test::require(t.find("r5=21") != std::string::npos &&
                          t.find("stop=") != std::string::npos,
                      "program completes through the lean path: " + t);
    }
    std::puts("lean_import_test ok");
    return 0;
}

// pm19 NWIIU_LEAN_IMPORT: Executor::lean_dispatch handles import calls in its
// own loop. A synthetic program of three native blocks (the third is real code
// after the last import) calling two imports (leaf, then a scenario handler)
// is run to completion under quanta 1..16 and 1000 (the last import lands
// at count 12, so quanta that do not divide 12 put it mid-slice) with the
// switch off and on (native chain 1 and 2); every slice boundary (category, pc, lr, instruction count,
// registers, handler call count, HLE gate enters, stop kind) must be
// identical, for every action a handler can return and for a guest fault, a
// missing handler, a diagnostic that keeps the full path and the HLE trace.
// Each scenario also proves, with a counter bumped by the lean loop itself,
// that the last import ran inside the lean loop for at least one quantum, and
// that every handler ran with the HLE gate held.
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

// One instruction per block: a block that does not fit the remaining budget
// would fall to the interpreter (unmapped fetch in this synthetic image), so
// with one-instruction blocks every quantum keeps the program running.
constexpr uint32_t kA = 0x02000000;  // calls kLeaf
constexpr uint32_t kB = 0x02000004;  // loops to A / calls kTail
constexpr uint32_t kEnd = 0x02000100;  // 1 instruction after kTail returns
constexpr uint32_t kLeaf = 0xC0000010;
constexpr uint32_t kTail = 0xC0000020;
constexpr uint32_t kRounds = 6;
constexpr uint64_t kTailCount = kRounds * 2;  // count when kTail is reached

void block_a(CPUContext& cpu, GuestMemory&) {
    cpu.gpr[3] += 1;
    cpu.instruction_count += 1;
    cpu.lr = kB;
    cpu.pc = kLeaf;
}
void block_b(CPUContext& cpu, GuestMemory&) {
    cpu.gpr[4] += 1;
    cpu.instruction_count += 1;
    if (cpu.gpr[4] >= kRounds) {
        cpu.lr = kEnd;
        cpu.pc = kTail;
    } else {
        cpu.pc = kA;
    }
}
void block_end(CPUContext& cpu, GuestMemory&) {
    cpu.gpr[7] += 1;
    cpu.instruction_count += 1;
    cpu.running = false;
}

enum class Scenario {
    leaf, reschedule, exit_action, legacy_exit, fault, missing_tail, tail_return
};

// Counts enter/leave and the deepest nesting; handlers check it is held.
struct CountGate : nwii::runtime::HleGate {
    int depth = 0;
    uint32_t enters = 0, leaves = 0;
    void enter() override { ++depth; ++enters; }
    void leave() override { --depth; ++leaves; }
};

struct Run {
    Scenario scenario;
    CountGate gate;
    uint32_t calls = 0, blocked = 0;
    uint32_t invocations = 0, held = 0;
    uint64_t seen_lean = 0;     // lean_import_calls() at the previous handler entry
    uint32_t lean_handlers = 0;  // handler entries made by the lean loop
    uint32_t tail_entries = 0, tail_lean = 0;
    std::string trace;
};

// Every lean call bumps lean_import_calls() just before its handler runs, so a
// changed counter at handler entry means this very call came from the lean loop.
bool enter_handler(Run& run) {
    ++run.invocations;
    if (run.gate.depth == 1) ++run.held;
    const uint64_t now = nwii::runtime::lean_import_calls();
    const bool lean = now != run.seen_lean;
    run.seen_lean = now;
    if (lean) ++run.lean_handlers;
    return lean;
}

std::string describe(const CPUContext& cpu, const nwii::runtime::ExecutionSlice& slice,
                     const Run& run) {
    std::ostringstream out;
    out << "cat=" << static_cast<int>(slice.category) << " pc=" << std::hex << cpu.pc
        << " lr=" << cpu.lr << std::dec << " n=" << cpu.instruction_count
        << " r3=" << cpu.gpr[3] << " r4=" << cpu.gpr[4] << " r5=" << cpu.gpr[5]
        << " r6=" << cpu.gpr[6] << " r7=" << cpu.gpr[7]
        << " run=" << cpu.running << " calls=" << run.calls << " blk=" << run.blocked
        << " ge=" << run.gate.enters << "/" << run.gate.leaves;
    if (slice.terminal) {
        out << " stop=" << static_cast<int>(slice.terminal->category) << " '"
            << slice.terminal->reason << "' " << slice.terminal->module << "::"
            << slice.terminal->symbol << " spc=" << std::hex << slice.terminal->pc
            << " fa=" << slice.terminal->fault_address << std::dec
            << " sn=" << slice.terminal->instruction_count
            << " hle=" << slice.terminal->hle_call_count;
        for (size_t i = 0; i < slice.terminal->hle_call_count; ++i) {
            const auto& call = slice.terminal->hle_calls[i];
            out << " [" << std::hex << call.address << std::dec << " t" << call.thread_id
                << " " << call.module << "::" << call.symbol << " r" << call.returned << "]";
        }
    }
    out << "\n";
    return out.str();
}

struct Options {
    uint64_t quantum = 5;
    bool lean = false;
    int chain = 1;
    bool trace = false;
};

struct Result {
    std::string trace;
    uint32_t tail_entries = 0, tail_lean = 0, lean_handlers = 0, invocations = 0;
    uint64_t lean_calls = 0;
};

Result run_program(Scenario scenario, const Options& opt) {
    nwii::runtime::set_lean_import_override(opt.lean ? 1 : 0);
    ExecutionImage image;
    image.imports.emplace(kLeaf, nwii::runtime::ImportTarget{"coreinit", "Leaf"});
    image.imports.emplace(kTail, nwii::runtime::ImportTarget{"coreinit", "Tail"});
    Executor executor(image);
    executor.set_native_chain(opt.chain);
    executor.set_trace_enabled(opt.trace);
    executor.register_native(kA, 1, block_a);
    executor.register_native(kB, 1, block_b);
    executor.register_native(kEnd, 1, block_end);
    Run run{scenario};
    executor.set_hle_gate(&run.gate);
    run.seen_lean = nwii::runtime::lean_import_calls();
    const uint64_t lean_before = run.seen_lean;
    executor.register_hle(
        kLeaf, [&run](CPUContext& cpu, GuestMemory&) {
            enter_handler(run);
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
                ++run.tail_entries;
                if (enter_handler(run)) ++run.tail_lean;
                ++run.calls;
                switch (run.scenario) {
                case Scenario::exit_action: return HleAction::exit;
                case Scenario::legacy_exit: cpu.running = false; return HleAction::return_to_lr;
                case Scenario::tail_return: cpu.gpr[6] = 55; return HleAction::return_to_lr;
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
        const auto slice = executor.run_slice(cpu, cpu.instruction_count + opt.quantum);
        run.trace += describe(cpu, slice, run);
        if (slice.category == SliceCategory::terminal) break;
    }
    nwii::runtime::set_lean_import_override(-1);
    // The HLE gate is held for the whole handler, on every path, and released
    // (also when the handler throws).
    test::require(run.held == run.invocations,
                  "every handler ran with the HLE gate held: " +
                      std::to_string(run.held) + "/" + std::to_string(run.invocations));
    test::require(run.gate.enters == run.invocations && run.gate.leaves == run.invocations &&
                      run.gate.depth == 0,
                  "one gate enter + leave per handler call");
    return {run.trace, run.tail_entries, run.tail_lean, run.lean_handlers,
            run.invocations, nwii::runtime::lean_import_calls() - lean_before};
}

bool diag_env = false;  // set from argv: lean path stays off under diagnostic envs

std::vector<uint64_t> quanta() {
    std::vector<uint64_t> q;
    for (uint64_t i = 1; i <= 16; ++i) q.push_back(i);
    q.push_back(1000);
    return q;
}

void compare(Scenario scenario, const char* name, int chain) {
    const std::string label = std::string(name) + " (chain " + std::to_string(chain) + ")";
    size_t slices = 0;
    uint32_t quanta_tail_lean = 0, quanta_mid_slice_lean = 0, quanta_leaf_lean = 0;
    for (const uint64_t quantum : quanta()) {
        const Options off_opt{quantum, false, chain, false};
        const Options on_opt{quantum, true, chain, false};
        const Result off = run_program(scenario, off_opt);
        const Result on = run_program(scenario, on_opt);
        test::require(off.trace == on.trace, label + ": quantum " +
                                                 std::to_string(quantum) + "\n--- off\n" +
                                                 off.trace + "--- on\n" + on.trace);
        test::require(off.lean_calls == 0 && off.lean_handlers == 0 && off.tail_lean == 0,
                      label + ": off never uses the lean loop");
        test::require(on.invocations == off.invocations, label + ": handler calls");
        test::require(on.lean_calls == on.lean_handlers, label + ": counter matches handlers");
        if (diag_env) {
            test::require(on.lean_calls == 0, label + ": diagnostic env keeps the full path");
        }
        if (on.tail_lean != 0) ++quanta_tail_lean;
        if (on.lean_handlers != 0) ++quanta_leaf_lean;
        // A quantum that does not divide kTailCount puts the last import
        // mid-slice (not at a slice start, which the full path handles).
        if (kTailCount % quantum != 0 && on.tail_lean != 0) ++quanta_mid_slice_lean;
        for (char c : off.trace) slices += c == '\n';
    }
    test::require(slices > 40, label + " ran a real program: " + std::to_string(slices));
    if (diag_env) return;
    test::require(quanta_leaf_lean > 0, label + ": lean loop handled imports");
    if (scenario == Scenario::missing_tail) {
        test::require(quanta_tail_lean == 0, label + ": no handler, nothing to run lean");
        return;
    }
    test::require(quanta_tail_lean > 0,
                  label + ": the last import ran inside the lean loop for some quantum");
    test::require(quanta_mid_slice_lean > 0,
                  label + ": ... including quanta that put it mid-slice: " +
                      std::to_string(quanta_mid_slice_lean));
}

// Tracing keeps imports on the full path (zero lean calls) and the HLE trace
// is the same as with the switch off.
void compare_trace(Scenario scenario, const char* name, int chain) {
    for (const uint64_t quantum : {uint64_t{3}, uint64_t{5}, uint64_t{7}, uint64_t{1000}}) {
        const Result off = run_program(scenario, {quantum, false, chain, true});
        const Result on = run_program(scenario, {quantum, true, chain, true});
        test::require(on.lean_calls == 0 && on.lean_handlers == 0,
                      std::string(name) + ": trace enabled keeps imports out of the lean loop");
        test::require(off.trace == on.trace, std::string(name) + ": trace run, quantum " +
                                                 std::to_string(quantum) + "\n--- off\n" +
                                                 off.trace + "--- on\n" + on.trace);
        test::require(on.trace.find(" hle=") != std::string::npos &&
                          on.trace.find("coreinit::Tail") != std::string::npos,
                      std::string(name) + ": the HLE trace is recorded and compared: " + on.trace);
    }
}
} // namespace

// `lean_import_test census` runs under NWIIU_HLE_CENSUS=1 (ctest): a diagnostic
// the full iteration honours keeps imports out of the lean loop, so both arms
// take the same path and still agree.
int main(int argc, char**) {
    diag_env = argc > 1;
    if (diag_env) std::puts("diagnostic env set: lean path stays off");
    for (const int chain : {1, 2}) {
        compare(Scenario::leaf, "leaf imports", chain);
        compare(Scenario::reschedule, "reschedule action", chain);
        compare(Scenario::exit_action, "exit action", chain);
        compare(Scenario::legacy_exit, "running=false from a handler", chain);
        compare(Scenario::fault, "guest fault in a handler", chain);
        compare(Scenario::missing_tail, "missing handler stops with the same state", chain);
        compare(Scenario::tail_return, "handler returns into real code", chain);
        compare_trace(Scenario::leaf, "trace leaf", chain);
        compare_trace(Scenario::exit_action, "trace exit", chain);
        compare_trace(Scenario::tail_return, "trace return", chain);
    }
    // The switch really moves imports into the lean loop (and off = none).
    {
        const Result off = run_program(Scenario::leaf, {1000, false, 1, false});
        test::require(off.lean_calls == 0, "off: no import is handled by the lean loop");
        const Result on = run_program(Scenario::leaf, {1000, true, 1, false});
        test::require(diag_env ? on.lean_calls == 0 : on.lean_calls == 7,
                      "on: the 7 imports run in the lean loop (0 under a "
                      "diagnostic env): " + std::to_string(on.lean_calls));
    }
    // The leaf scenario really finishes: 6 rounds, r5 = 1+2+...+6 = 21.
    {
        const std::string t = run_program(Scenario::leaf, {1000, true, 1, false}).trace;
        test::require(t.find("r5=21") != std::string::npos &&
                          t.find("stop=") != std::string::npos,
                      "program completes through the lean path: " + t);
        // ... and the real code after the last import runs and ends it.
        const std::string r = run_program(Scenario::tail_return, {1000, true, 1, false}).trace;
        test::require(r.find("r7=1") != std::string::npos &&
                          r.find("guest requested exit") != std::string::npos,
                      "tail returns into real code that ends the run: " + r);
    }
    std::puts("lean_import_test ok");
    return 0;
}

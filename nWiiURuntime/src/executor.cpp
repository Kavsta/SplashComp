#include "runtime/executor.h"
#include "runtime/exec_profile.h"
#include "runtime/block_chain.h"
#include "runtime/env_cache.h"
#include "runtime/gx2_lean.h"
#include "runtime/frame_cost.h"
#include "runtime/host_pc_sample.h"
#include "runtime/hle_time_profile.h"
#include "runtime/lean_import.h"
#include "runtime/patch_bypass.h"

#include "nwiiu/analyzer/ppc_instruction.h"
#include "runtime/ppc_semantics.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <csignal>
#include <stdexcept>
#include <string>
#include <utility>
#include <unordered_map>

namespace nwii::runtime {
std::atomic<bool> nwii_ring_dump_req{false};
namespace {
// pm19 NWIIU_LEAN_IMPORT. -1 = follow the environment.
std::atomic<int> g_lean_import_override{-1};
// An import handled inside lean_dispatch that must end the slice leaves its
// action here for run_slice (1 = guest exit, 2 = reschedule); cpu.pc is still
// the import address, as after the full iteration's early returns.
thread_local uint8_t t_lean_import_pending = 0;
thread_local uint64_t t_lean_import_calls = 0;
// Every per-dispatch diagnostic the full run_slice iteration honours before an
// import call keeps the full path (the lean path does none of them).
bool lean_import_diag_clear() {
    static const bool env_clear = [] {
        for (const char* name :
             {"NWIIU_DISPATCH_RING", "NWIIU_WATCH_RANGE", "NWIIU_OPEN_TRACE",
              "NWIIU_OPEN_PROFILE", "NWIIU_IMPORT_TRACE", "NWIIU_STOP_CONTEXT"}) {
            if (std::getenv(name) != nullptr) return false;
        }
        return true;
    }();
    return env_clear && !framecost::hle_census_on() &&
           !framecost::guest_census_on() && !hle_time_profile::enabled();
}
using nwiiu::analyzer::PpcInstruction;

struct HleTimingTotals {
    struct Entry { std::string name; uint64_t calls{}, wait{}, wall{}, held{}, maximum{}; };
    std::map<uint32_t, Entry> entries;
    uint64_t started{hle_time_profile::now()}, report{started};
    uint32_t reports{};
    void add(uint32_t pc, uint32_t thread, const ImportTarget& import,
             uint64_t wait, uint64_t wall, uint64_t held) {
        const uint64_t current = hle_time_profile::now();
        static const uint64_t delay = [] {
            const char* text = NWII_CACHED_GETENV("NWIIU_HLE_TIME_START_MS");
            return text ? std::strtoull(text, nullptr, 10) * 1000000ull : 0ull;
        }();
        if (current - started < delay || reports >= 32) { report = current; return; }
        auto& entry = entries[pc];
        if (entry.name.empty()) entry.name = import.module + "::" + import.symbol;
        ++entry.calls; entry.wait += wait; entry.wall += wall; entry.held += held;
        entry.maximum = std::max(entry.maximum, held);
        if (current - report < 2000000000ull) return;
        std::vector<std::pair<uint64_t, uint32_t>> sorted;
        for (const auto& [address, e] : entries) sorted.emplace_back(e.held, address);
        std::sort(sorted.begin(), sorted.end(), std::greater<>{});
        for (size_t i = 0; i < std::min<size_t>(12, sorted.size()); ++i) {
            const auto address = sorted[i].second;
            const auto& e = entries[address];
            std::fprintf(stderr, "HLE-TIME thread=%08X pc=%08X name=%s window_ms=%.1f calls=%llu wait_ms=%.3f wall_ms=%.3f held_ms=%.3f max_held_ms=%.3f\n",
                thread, address, e.name.c_str(), (current-report)/1e6,
                static_cast<unsigned long long>(e.calls), e.wait/1e6,
                e.wall/1e6, e.held/1e6, e.maximum/1e6);
        }
        entries.clear(); report = current; ++reports;
    }
};

ExecutionStop make_stop(StopCategory category, const char* reason,
                        const CPUContext& cpu) {
    ExecutionStop stop;
    stop.category = category;
    stop.reason = reason;
    stop.pc = cpu.pc;
    stop.lr = cpu.lr;
    stop.instruction_count = cpu.instruction_count;
    stop.history_size = cpu.history_size;
    const size_t oldest =
        (cpu.history_cursor + cpu.pc_history.size() - cpu.history_size) %
        cpu.pc_history.size();
    for (size_t index = 0; index < cpu.history_size; ++index) {
        stop.history[index] =
            cpu.pc_history[(oldest + index) % cpu.pc_history.size()];
    }
    return stop;
}

ExecutionStop make_guest_fault_stop(const GuestFault& fault,
                                    const CPUContext& cpu) {
    if (NWII_CACHED_GETENV("NWIIU_STOP_CONTEXT") != nullptr) {
        std::fprintf(stderr, "FAULT_REGS pc=%08X", cpu.pc);
        for (size_t index = 0; index < cpu.gpr.size(); ++index) {
            std::fprintf(stderr, " r%zu=%08X", index, cpu.gpr[index]);
        }
        std::fputc('\n', stderr);
    }
    auto stop =
        make_stop(StopCategory::guest_fault, fault.what(), cpu);
    stop.pc = fault.pc;
    stop.fault_address = fault.address;
    stop.fault_width = fault.width;
    stop.fault_access = fault.access;
    stop.raw_instruction = cpu.current_instruction;
    return stop;
}
} // namespace

// Recompiled blocks do not record the raw instruction word on the hot path:
// that cost a store on every guest instruction for a field only a fault report
// reads. Recover it from the image at the faulting PC instead.
ExecutionStop Executor::with_faulting_word(ExecutionStop stop) const {
    // A failed fetch has no instruction context by definition: the word could
    // not be read, which is the fault. Only data faults get the word back.
    if (!stop.raw_instruction.has_value() &&
        stop.fault_access != MemoryAccess::execute) {
        try {
            stop.raw_instruction = image_.memory.read32(stop.pc, stop.pc);
        } catch (const GuestFault&) {
            // leave it absent rather than reporting a second fault
        }
    }
    return stop;
}

bool lean_import_enabled() {
    const int forced = g_lean_import_override.load(std::memory_order_relaxed);
    if (forced >= 0) return forced != 0;
    static const bool on = [] {
        const char* value = std::getenv("NWIIU_LEAN_IMPORT");
        return value != nullptr && value[0] != '\0' &&
               !(value[0] == '0' && value[1] == '\0');
    }();
    return on;
}

uint64_t lean_import_calls() { return t_lean_import_calls; }

void set_lean_import_override(int mode) {
    g_lean_import_override.store(mode, std::memory_order_relaxed);
}

Executor::Executor(ExecutionImage& image)
    : image_(image), native_pages_(0x10000) {
    if (const char* mode = std::getenv("NWIIU_NATIVE_CHAIN");
        mode != nullptr && !dispatch_diagnostics_enabled()) {
        const long value = std::strtol(mode, nullptr, 10);
        native_chain_ = value < 0 ? 0 : (value > 2 ? 2 : static_cast<int>(value));
    }
}

void Executor::register_native(uint32_t address, uint64_t instruction_count,
                               NativeThunk thunk, NativeThunk block) {
    if (instruction_count == 0) {
        throw std::invalid_argument(
            "native thunk instruction count must be positive");
    }
    if (image_.imports.contains(address) ||
        patched_addresses_.contains(address)) {
        return;
    }
    if ((address & 3) != 0) {
        unaligned_native_thunks_.insert_or_assign(
            address, RegisteredNative{instruction_count, thunk, nullptr});
        return;
    }
    auto& page = native_pages_[address >> 16];
    if (page == nullptr) {
        page = std::make_unique<NativePage>();
    }
    (*page)[(address & 0xFFFF) >> 2] = {instruction_count, thunk, block};
}

namespace {
struct PatchBypass {
    const CPUContext* cpu = nullptr;
    uint32_t pc = 0;
};
thread_local PatchBypass t_patch_bypass;
} // namespace

void request_patch_bypass(const CPUContext& cpu, uint32_t pc) {
    t_patch_bypass = {&cpu, pc};
}

bool consume_patch_bypass(const CPUContext& cpu, uint32_t pc) {
    if (t_patch_bypass.cpu != &cpu || t_patch_bypass.pc != pc) {
        return false;
    }
    t_patch_bypass = {};
    return true;
}

namespace {
std::string uncovered_patch_message(uint32_t address) {
    char text[64];
    std::snprintf(text, sizeof text, "%08X", address);
    return std::string("native patch at ") + text +
           " is not covered by the recompiled code: the generator emits patch "
           "tests only at the hook addresses of the profile it was given "
           "([hle_hooks]) that start a block. Regenerate with the profile that "
           "names this hook.";
}
} // namespace

void Executor::declare_patch_coverage(std::span<const uint32_t> addresses) {
    std::set<uint32_t> coverage(addresses.begin(), addresses.end());
    for (const uint32_t address : patched_addresses_) {
        if (!coverage.contains(address)) {
            throw std::runtime_error(uncovered_patch_message(address));
        }
    }
    patch_coverage_ = std::move(coverage);
}

void Executor::register_patch(uint32_t address, NativeThunk thunk) {
    if ((address & 3) != 0) {
        throw std::invalid_argument("patch address must be word aligned");
    }
    if (patch_coverage_ && !patch_coverage_->contains(address)) {
        throw std::runtime_error(uncovered_patch_message(address));
    }
    if (!patched_addresses_.insert(address).second) {
        throw std::invalid_argument("patch address already registered");
    }
    auto& page = native_pages_[address >> 16];
    if (page == nullptr) {
        page = std::make_unique<NativePage>();
    }
    (*page)[(address & 0xFFFF) >> 2] = {1, thunk, nullptr};
}

void Executor::register_hle(uint32_t address, HleHandler handler) {
    if (!hle_handlers_.emplace(address, std::move(handler)).second) {
        throw std::invalid_argument("HLE address already registered");
    }
}

// gx2lean NWIIU_GX2_LEAN=import: direct-mapped, per host thread cache of the
// two map lookups. Both maps only grow (entries are never erased, std::map
// nodes never move), so a slot stays valid while both sizes are unchanged;
// any registration invalidates every slot, misses included.
void Executor::lookup_import_cached(uint32_t pc, const ImportTarget*& import,
                                    const HleHandler*& handler) const {
    struct Slot {
        uint64_t owner = 0;  // Executor::import_cache_id_
        uint32_t pc = 1;  // never a guest pc (pcs are word aligned)
        size_t imports = 0, handlers = 0;
        const ImportTarget* import = nullptr;
        const HleHandler* handler = nullptr;
    };
    static thread_local std::array<Slot, 1024> slots;
    Slot& slot = slots[(pc >> 2) & (slots.size() - 1)];
    const size_t imports = image_.imports.size();
    const size_t handlers = hle_handlers_.size();
    if (slot.owner != import_cache_id_ || slot.pc != pc || slot.imports != imports ||
        slot.handlers != handlers) {
        slot = Slot{import_cache_id_, pc, imports, handlers, nullptr, nullptr};
        if (const auto found = image_.imports.find(pc); found != image_.imports.end()) {
            slot.import = &found->second;
            if (const auto h = hle_handlers_.find(pc); h != hle_handlers_.end())
                slot.handler = &h->second;
        }
    }
    import = slot.import;
    handler = slot.handler;
}

size_t Executor::trace_enter(uint32_t address, uint32_t thread_id,
                             const ImportTarget& import) {
    if (!trace_enabled_) {
        return kHleTraceCapacity;
    }
    const size_t slot = hle_trace_cursor_;
    hle_trace_[slot] =
        {address, thread_id, import.module, import.symbol, false};
    hle_trace_cursor_ = (hle_trace_cursor_ + 1) % kHleTraceCapacity;
    if (hle_trace_size_ < kHleTraceCapacity) {
        ++hle_trace_size_;
    } else {
        hle_trace_truncated_ = true;
    }
    return slot;
}

void Executor::snapshot_trace(ExecutionStop& stop,
                              uint32_t active_thread) const {
    stop.active_thread = active_thread;
    if (!trace_enabled_) {
        return;
    }
    stop.hle_call_count = hle_trace_size_;
    stop.hle_trace_truncated = hle_trace_truncated_;
    const size_t oldest =
        (hle_trace_cursor_ + kHleTraceCapacity - hle_trace_size_) %
        kHleTraceCapacity;
    for (size_t index = 0; index < hle_trace_size_; ++index) {
        stop.hle_calls[index] =
            hle_trace_[(oldest + index) % kHleTraceCapacity];
    }
}

[[noreturn]] void Executor::unsupported(uint32_t pc, const char* reason) {
    throw GuestFault(reason, pc, 4, pc, MemoryAccess::execute);
}

void Executor::step(CPUContext& cpu) {
    cpu.current_instruction.reset();
    const uint32_t pc = cpu.pc;
    const uint32_t raw = image_.memory.fetch32(pc);

    ppc::trace_instruction(cpu, raw);
    const PpcInstruction instruction{raw};
    const uint32_t opcode = instruction.opcode();
    const uint32_t xo = instruction.extended_opcode();

    switch (opcode) {
    case 4:
        if (instruction.rc()) {
            unsupported(pc, "reserved paired-single record bit");
        }
        switch (instruction.xo5()) {
        case 12: // ps_muls0
        case 13: // ps_muls1
        case 25: // ps_mul
            if (instruction.rb() != 0) {
                unsupported(pc, "reserved paired-single FRB field");
            }
            break;
        case 18: // ps_div
        case 20: // ps_sub
        case 21: // ps_add
            if (instruction.frc() != 0) {
                unsupported(pc, "reserved paired-single FRC field");
            }
            break;
        case 10: // ps_sum0
        case 11: // ps_sum1
        case 14: // ps_madds0
        case 15: // ps_madds1
        case 23: // ps_sel
        case 28: // ps_msub
        case 29: // ps_madd
            break;
        case 30: // ps_nmsub
        case 31: // ps_nmadd
            break;
        default:
            if ((xo == 26 || xo == 24) && instruction.ra() == 0) {
                break;  // ps_rsqrte / ps_res
            }
            if (xo == 32) { // ps_cmpo0
                if ((instruction.rt() & 3) != 0) {
                    unsupported(pc, "reserved paired-single compare bits");
                }
            } else if (xo == 40) { // ps_neg
                if (instruction.ra() != 0) {
                    unsupported(pc, "reserved paired-single FRA field");
                }
            } else if (xo == 72 || xo == 136 || xo == 264) {
                // ps_mr / ps_nabs / ps_abs: FRA is reserved.
                if (instruction.ra() != 0) {
                    unsupported(pc, "reserved paired-single FRA field");
                }
            } else if (xo != 528 && xo != 560 && xo != 592 && xo != 624) {
                unsupported(pc, "unsupported PowerPC instruction");
            }
        }
        break;
    case 7:
        break;
    case 8:
        break;
    case 10:
    case 11:
        if ((instruction.rt() & 0x3) != 0) {
            unsupported(pc, "reserved compare bits");
        }
        break;
    case 12:
    case 13:
    case 14:
    case 15:
    case 16:
    case 18:
    case 20:
    case 21:
    case 24:
    case 25:
    case 26:
    case 27:
    case 28:
    case 23:
    case 29:
    case 32:
    case 33:
    case 34:
    case 35:
    case 36:
    case 37:
    case 38:
    case 39:
    case 40:
    case 41:
    case 42:
    case 44:
    case 45:
    case 46:
    case 47:
    case 48:
    case 49:
    case 50:
    case 51:
    case 52:
    case 53:
    case 54:
    case 55:
        break;
    case 43:
        if (instruction.ra() == 0 || instruction.ra() == instruction.rt()) {
            unsupported(pc, "reserved update load form");
        }
        break;
    case 57:
        if (instruction.ra() == 0) {
            unsupported(pc, "reserved paired-single update load form");
        }
        break;
    case 56:
    case 60:
        break;  // any GQR: type and scale come from cpu.gqr
    case 61:
        if (instruction.ra() == 0) {
            unsupported(pc, "reserved paired-single update store form");
        }
        break;
    case 19:
        if (xo != 16 && xo != 150 && xo != 193 && xo != 289 && xo != 528) {
            unsupported(pc, "unsupported PowerPC instruction");
        }
        if (xo == 150 &&
            (instruction.bo() != 0 || instruction.bi() != 0 ||
             instruction.rb() != 0 || instruction.link())) {
            unsupported(pc, "reserved isync bits");
        }
        if ((xo == 193 || xo == 289) && instruction.link()) {
            unsupported(pc, "reserved condition-register logic bit");
        }
        if ((xo == 16 || xo == 528) &&
            (instruction.rb() & 0x1C) != 0) {
            unsupported(pc, "reserved branch hint bits");
        }
        if (xo == 528 && (instruction.bo() & 0x04) == 0) {
            unsupported(pc, "bcctr cannot decrement CTR");
        }
        break;
    case 31:
        switch (xo) {
        case 0:
        case 4:
        case 23:
        case 87:
        case 32:
        case 151:
        case 343:
        case 215:
        case 407:
        case 339:
        case 467:
        case 597:
        case 725:
        case 663:
        case 983:
        case 19:
        case 279:
        case 311:
        case 535:
        case 567:
        case 599:
        case 55:
        case 183:
        case 695:
        case 1014:
        case 20:
        case 54:
        case 86:
        case 119:
        case 247:
        case 375:
        case 439:
        case 534:
        case 662:
            if (instruction.rc() ||
                ((xo == 0 || xo == 32) &&
                 (instruction.rt() & 0x3) != 0)) {
                unsupported(pc, "reserved opcode-31 bit");
            }
            break;
        case 24:
        case 26:
            break;
        case 10:
        case 11:
        case 75:
        case 8:
        case 28:
        case 40:
        case 60:
        case 104:
        case 124:
        case 476:
        case 284:
        case 136:
        case 138:
        case 412:
        case 200:
        case 712:
        case 202:
        case 714:
        case 234:
        case 746:
        case 235:
        case 536:
        case 266:
        case 316:
        case 444:
        case 824:
        case 792:
        case 459:
        case 491:
        case 1003:
        case 922:
        case 954:
            break;
        case 150:
            if (!instruction.rc()) {
                unsupported(pc, "stwcx. requires record bit");
            }
            break;
        default:
            unsupported(pc, "unsupported PowerPC instruction");
        }
        if ((xo == 26 || xo == 104 || xo == 922 || xo == 954) &&
            instruction.rb() != 0) {
            unsupported(pc, "reserved opcode-31 RB field");
        }
        if ((xo == 200 || xo == 202 || xo == 712 || xo == 714 ||
             xo == 234 || xo == 746) &&
            instruction.rb() != 0) {
            unsupported(pc, "reserved zero-operand RB field");
        }
        if (xo == 19 &&
            (instruction.ra() != 0 || instruction.rb() != 0)) {
            unsupported(pc, "reserved mfcr field");
        }
        if (xo == 311 &&
            (instruction.ra() == 0 || instruction.ra() == instruction.rt())) {
            unsupported(pc, "reserved update load form");
        }
        if (xo == 567 && instruction.ra() == 0) {
            unsupported(pc, "reserved update load form");
        }
        if (xo == 55 &&
            (instruction.ra() == 0 || instruction.ra() == instruction.rt())) {
            unsupported(pc, "reserved update load form");
        }
        if ((xo == 183 || xo == 695) && instruction.ra() == 0) {
            unsupported(pc, "reserved update store form");
        }
        if ((xo == 119 || xo == 375) &&
            (instruction.ra() == 0 || instruction.ra() == instruction.rt())) {
            unsupported(pc, "reserved update load form");
        }
        if ((xo == 247 || xo == 439) && instruction.ra() == 0) {
            unsupported(pc, "reserved update store form");
        }
        if ((xo == 54 || xo == 86) && instruction.rt() != 0) {
            unsupported(pc, "reserved cache instruction field");
        }
        if (xo == 1014 && instruction.rt() != 0) {
            unsupported(pc, "reserved dcbz field");
        }
        if ((xo == 339 || xo == 467) && instruction.spr() != 8 &&
            instruction.spr() != 9 &&
            !ppc::spr_is_gqr(instruction.spr())) {
            unsupported(pc, "unsupported SPR");
        }
        if (xo == 597 &&
            !ppc::valid_lswi_form(instruction.rt(), instruction.ra(),
                                  instruction.rb())) {
            unsupported(pc, "reserved lswi register overlap");
        }
        break;
    case 59:
        if (((instruction.xo5() != 18 && instruction.xo5() != 20 &&
              instruction.xo5() != 21 && instruction.xo5() != 25 &&
              instruction.xo5() != 28 && instruction.xo5() != 29 &&
              instruction.xo5() != 30) &&
             xo != 24) ||
            instruction.rc()) {
            unsupported(pc, "unsupported PowerPC instruction");
        }
        if ((instruction.xo5() == 18 || instruction.xo5() == 20 ||
             instruction.xo5() == 21) &&
            instruction.frc() != 0) {
            unsupported(pc, "reserved binary floating-point FRC field");
        }
        if (instruction.xo5() == 25 && instruction.rb() != 0) {
            unsupported(pc, "reserved fmuls FRB field");
        }
        if (xo == 24 && instruction.ra() != 0) {
            unsupported(pc, "reserved fres FRA field");
        }
        break;
    case 63:
        if (instruction.rc()) {
            unsupported(pc, "reserved floating-point record bit");
        }
        if (instruction.xo5() == 18 && instruction.frc() == 0) {
            break;
        }
        if (instruction.xo5() == 20) {
            break;
        }
        if (instruction.xo5() == 21 && instruction.frc() == 0) {
            break;
        }
        if (instruction.xo5() == 25 && instruction.rb() == 0) {
            break;
        }
        if (instruction.xo5() == 29) {
            break;
        }
        if (instruction.xo5() == 30) {
            break;
        }
        if (instruction.xo5() == 28) {
            break;
        }
        if (instruction.xo5() == 23) {
            break;
        }
        if (xo == 0) {
            if ((instruction.rt() & 0x3) != 0) {
                unsupported(pc, "reserved floating-point compare bits");
            }
            break;
        }
        if ((xo == 136 || xo == 264) && instruction.ra() == 0) {
            break;
        }
        if (xo == 14 && instruction.ra() == 0) {
            break;
        }
        if (xo == 26 && instruction.ra() == 0) {
            break;
        }
        if ((xo == 12 || xo == 15 || xo == 40 || xo == 72) &&
            instruction.ra() == 0) {
            break;
        }
        unsupported(pc, "unsupported PowerPC instruction");
        break;
    default:
        unsupported(pc, "unsupported PowerPC instruction");
    }

    switch (opcode) {
    case 4:
        if (xo == 528) {
            ppc::ps_merge00(cpu, instruction.rt(), instruction.ra(),
                            instruction.rb());
        } else if (xo == 592) {
            ppc::ps_merge10(cpu, instruction.rt(), instruction.ra(),
                            instruction.rb());
        } else if (xo == 560) {
            ppc::ps_merge01(cpu, instruction.rt(), instruction.ra(),
                            instruction.rb());
        } else if (xo == 624) {
            ppc::ps_merge11(cpu, instruction.rt(), instruction.ra(),
                            instruction.rb());
        } else if (xo == 40) {
            ppc::ps_neg(cpu, instruction.rt(), instruction.rb());
        } else if (xo == 72) {
            ppc::ps_mr(cpu, instruction.rt(), instruction.rb());
        } else if (xo == 136) {
            ppc::ps_nabs(cpu, instruction.rt(), instruction.rb());
        } else if (xo == 264) {
            ppc::ps_abs(cpu, instruction.rt(), instruction.rb());
        } else if (xo == 32) {
            ppc::ps_cmpo0(cpu, instruction.bf(), instruction.ra(),
                          instruction.rb());
        } else if (xo == 26) {
            ppc::ps_rsqrte(cpu, instruction.rt(), instruction.rb());
        } else if (xo == 24) {
            ppc::ps_res(cpu, instruction.rt(), instruction.rb());
        } else if (instruction.xo5() == 25) {
            ppc::ps_mul(cpu, instruction.rt(), instruction.ra(),
                        instruction.frc());
        } else if (instruction.xo5() == 29) {
            ppc::ps_madd(cpu, instruction.rt(), instruction.ra(),
                         instruction.frc(), instruction.rb());
        } else if (instruction.xo5() == 10) {
            ppc::ps_sum0(cpu, instruction.rt(), instruction.ra(),
                         instruction.frc(), instruction.rb());
        } else if (instruction.xo5() == 11) {
            ppc::ps_sum1(cpu, instruction.rt(), instruction.ra(),
                         instruction.frc(), instruction.rb());
        } else if (instruction.xo5() == 14) {
            ppc::ps_madds0(cpu, instruction.rt(), instruction.ra(),
                           instruction.frc(), instruction.rb());
        } else if (instruction.xo5() == 15) {
            ppc::ps_madds1(cpu, instruction.rt(), instruction.ra(),
                           instruction.frc(), instruction.rb());
        } else if (instruction.xo5() == 23) {
            ppc::ps_sel(cpu, instruction.rt(), instruction.ra(),
                        instruction.frc(), instruction.rb());
        } else if (instruction.xo5() == 18) {
            ppc::ps_div(cpu, instruction.rt(), instruction.ra(),
                        instruction.rb());
        } else if (instruction.xo5() == 21) {
            ppc::ps_add(cpu, instruction.rt(), instruction.ra(),
                        instruction.rb());
        } else if (instruction.xo5() == 20) {
            ppc::ps_sub(cpu, instruction.rt(), instruction.ra(),
                        instruction.rb());
        } else if (instruction.xo5() == 28) {
            ppc::ps_msub(cpu, instruction.rt(), instruction.ra(),
                         instruction.frc(), instruction.rb());
        } else if (instruction.xo5() == 13) {
            ppc::ps_muls1(cpu, instruction.rt(), instruction.ra(),
                          instruction.frc());
        } else if (instruction.xo5() == 30) {
            ppc::ps_nmsub(cpu, instruction.rt(), instruction.ra(),
                          instruction.frc(), instruction.rb());
        } else if (instruction.xo5() == 31) {
            ppc::ps_nmadd(cpu, instruction.rt(), instruction.ra(),
                          instruction.frc(), instruction.rb());
        } else {
            ppc::ps_muls0(cpu, instruction.rt(), instruction.ra(),
                          instruction.frc());
        }
        return;
    case 7:
        ppc::mulli(cpu, instruction.rt(), instruction.ra(),
                   instruction.simm());
        return;
    case 8:
        ppc::subfic(cpu, instruction.rt(), instruction.ra(),
                    instruction.simm());
        return;
    case 10:
        ppc::cmpli(cpu, instruction.bf(), instruction.ra(),
                   instruction.uimm());
        return;
    case 11:
        ppc::cmpi(cpu, instruction.bf(), instruction.ra(),
                  instruction.simm());
        return;
    case 12:
    case 13:
        ppc::addic(cpu, instruction.rt(), instruction.ra(),
                   instruction.simm(), opcode == 13);
        return;
    case 14:
        ppc::addi(cpu, instruction.rt(), instruction.ra(), instruction.simm());
        return;
    case 15:
        ppc::addis(cpu, instruction.rt(), instruction.ra(),
                   instruction.simm());
        return;
    case 16: {
        const auto override = image_.branch_overrides.find(pc);
        const uint32_t target = override == image_.branch_overrides.end()
                                    ? instruction.branch_target(pc)
                                    : override->second;
        ppc::bc(cpu, target, instruction.bo(), instruction.bi(),
                instruction.link());
        return;
    }
    case 18: {
        const auto override = image_.branch_overrides.find(pc);
        const uint32_t target = override == image_.branch_overrides.end()
                                    ? instruction.branch_target(pc)
                                    : override->second;
        ppc::b(cpu, target, instruction.link());
        return;
    }
    case 19:
        if (xo == 16) {
            ppc::bclr(cpu, instruction.bo(), instruction.bi(),
                      instruction.link());
        } else if (xo == 528) {
            ppc::bcctr(cpu, instruction.bo(), instruction.bi(),
                       instruction.link());
        } else if (xo == 193) {
            ppc::crxor(cpu, instruction.bo(), instruction.bi(),
                       instruction.rb());
        } else if (xo == 289) {
            ppc::creqv(cpu, instruction.bo(), instruction.bi(),
                       instruction.rb());
        } else {
            ppc::isync(cpu);
        }
        return;
    case 20:
        ppc::rlwimi(cpu, instruction.ra(), instruction.rs(),
                    instruction.sh(), instruction.mb(), instruction.me(),
                    instruction.rc());
        return;
    case 21:
        ppc::rlwinm(cpu, instruction.ra(), instruction.rs(),
                    instruction.sh(), instruction.mb(), instruction.me(),
                    instruction.rc());
        return;
    case 23:
        ppc::rlwnm(cpu, instruction.ra(), instruction.rs(), instruction.rb(),
                   instruction.mb(), instruction.me(), instruction.rc());
        return;
    case 24:
        ppc::ori(cpu, instruction.ra(), instruction.rs(), instruction.uimm());
        return;
    case 25:
        ppc::ori(cpu, instruction.ra(), instruction.rs(),
                 instruction.uimm() << 16);
        return;
    case 26:
        ppc::xori(cpu, instruction.ra(), instruction.rs(),
                  instruction.uimm());
        return;
    case 27:
        ppc::xori(cpu, instruction.ra(), instruction.rs(),
                  instruction.uimm() << 16);
        return;
    case 28:
        ppc::andi_dot(cpu, instruction.ra(), instruction.rs(),
                      instruction.uimm());
        return;
    case 29:
        ppc::andi_dot(cpu, instruction.ra(), instruction.rs(),
                      instruction.uimm() << 16);
        return;
    case 31:
        switch (xo) {
        case 0:
            ppc::cmp(cpu, instruction.bf(), instruction.ra(),
                     instruction.rb());
            return;
        case 4:
            ppc::tw(cpu, instruction.rt(), instruction.ra(), instruction.rb());
            return;
        case 19:
            ppc::mfcr(cpu, instruction.rt());
            return;
        case 23:
            ppc::lwzx(cpu, image_.memory, instruction.rt(), instruction.ra(),
                      instruction.rb());
            return;
        case 87:
            ppc::lbzx(cpu, image_.memory, instruction.rt(), instruction.ra(),
                      instruction.rb());
            return;
        case 343:
            ppc::lhax(cpu, image_.memory, instruction.rt(), instruction.ra(),
                      instruction.rb());
            return;
        case 279:
            ppc::lhzx(cpu, image_.memory, instruction.rt(), instruction.ra(),
                      instruction.rb());
            return;
        case 311:
            ppc::lhzux(cpu, image_.memory, instruction.rt(), instruction.ra(),
                       instruction.rb());
            return;
        case 535:
            ppc::lfsx(cpu, image_.memory, instruction.rt(), instruction.ra(),
                      instruction.rb());
            return;
                case 567:
            ppc::lfsux(cpu, image_.memory, instruction.rt(), instruction.ra(),
                       instruction.rb());
            return;

        case 599:
            ppc::lfdx(cpu, image_.memory, instruction.rt(), instruction.ra(),
                      instruction.rb());
            return;
        case 55:
            ppc::lwzux(cpu, image_.memory, instruction.rt(), instruction.ra(),
                       instruction.rb());
            return;
        case 20:
            ppc::lwarx(cpu, image_.memory, instruction.rt(), instruction.ra(),
                       instruction.rb());
            return;
        case 119:
            ppc::lbzux(cpu, image_.memory, instruction.rt(), instruction.ra(),
                       instruction.rb());
            return;
        case 375:
            ppc::lhaux(cpu, image_.memory, instruction.rt(), instruction.ra(),
                       instruction.rb());
            return;
        case 534:
            ppc::lwbrx(cpu, image_.memory, instruction.rt(), instruction.ra(),
                       instruction.rb());
            return;
        case 183:
            ppc::stwux(cpu, image_.memory, instruction.rs(), instruction.ra(),
                       instruction.rb());
            return;
        case 695:
            ppc::stfsux(cpu, image_.memory, instruction.rs(), instruction.ra(),
                        instruction.rb());
            return;
        case 150:
            ppc::stwcx(cpu, image_.memory, instruction.rs(), instruction.ra(),
                       instruction.rb());
            return;
        case 247:
            ppc::stbux(cpu, image_.memory, instruction.rs(), instruction.ra(),
                       instruction.rb());
            return;
        case 439:
            ppc::sthux(cpu, image_.memory, instruction.rs(), instruction.ra(),
                       instruction.rb());
            return;
        case 662:
            ppc::stwbrx(cpu, image_.memory, instruction.rs(), instruction.ra(),
                        instruction.rb());
            return;
        case 1014:
            ppc::dcbz(cpu, image_.memory, instruction.ra(), instruction.rb());
            return;
        case 54:
            ppc::dcbst(cpu);
            return;
        case 86:
            ppc::dcbf(cpu);
            return;
        case 32:
            ppc::cmpl(cpu, instruction.bf(), instruction.ra(),
                      instruction.rb());
            return;
        case 8:
            ppc::subfc(cpu, instruction.rt(), instruction.ra(),
                       instruction.rb(), instruction.rc());
            return;
        case 24:
            ppc::slw(cpu, instruction.ra(), instruction.rs(),
                     instruction.rb(), instruction.rc());
            return;
        case 26:
            ppc::cntlzw(cpu, instruction.ra(), instruction.rs(),
                        instruction.rc());
            return;
        case 28:
            ppc::and_(cpu, instruction.ra(), instruction.rs(),
                      instruction.rb(), instruction.rc());
            return;
        case 40:
            ppc::subf(cpu, instruction.rt(), instruction.ra(),
                      instruction.rb(), instruction.rc());
            return;
        case 60:
            ppc::andc(cpu, instruction.ra(), instruction.rs(),
                      instruction.rb(), instruction.rc());
            return;
        case 104:
            ppc::neg(cpu, instruction.rt(), instruction.ra(),
                     instruction.rc());
            return;
        case 124:
            ppc::nor_(cpu, instruction.ra(), instruction.rs(),
                      instruction.rb(), instruction.rc());
            return;
        case 476:
            ppc::nand_(cpu, instruction.ra(), instruction.rs(),
                       instruction.rb(), instruction.rc());
            return;

        case 284:
            ppc::eqv(cpu, instruction.ra(), instruction.rs(),
                     instruction.rb(), instruction.rc());
            return;
        case 136:
            ppc::subfe(cpu, instruction.rt(), instruction.ra(),
                       instruction.rb(), instruction.rc());
            return;
        case 151:
            ppc::stwx(cpu, image_.memory, instruction.rs(), instruction.ra(),
                      instruction.rb());
            return;
        case 215:
            ppc::stbx(cpu, image_.memory, instruction.rs(), instruction.ra(),
                      instruction.rb());
            return;
        case 10:
            ppc::addc(cpu, instruction.rt(), instruction.ra(),
                      instruction.rb(), instruction.rc());
            return;
        case 200:
        case 712:
            ppc::subfze(cpu, instruction.rt(), instruction.ra(), xo == 712,
                        instruction.rc());
            return;
        case 202:
        case 714:
            ppc::addze(cpu, instruction.rt(), instruction.ra(), xo == 714,
                       instruction.rc());
            return;
        case 234:
        case 746:
            ppc::addme(cpu, instruction.rt(), instruction.ra(), xo == 746,
                       instruction.rc());
            return;
        case 138:
            ppc::adde(cpu, instruction.rt(), instruction.ra(),
                      instruction.rb(), false, instruction.rc());
            return;
        case 412:
            ppc::orc(cpu, instruction.ra(), instruction.rs(),
                     instruction.rb(), instruction.rc());
            return;
        case 407:
            ppc::sthx(cpu, image_.memory, instruction.rs(), instruction.ra(),
                      instruction.rb());
            return;
        case 11:
            ppc::mulhwu(cpu, instruction.rt(), instruction.ra(),
                        instruction.rb(), instruction.rc());
            return;
        case 75:
            ppc::mulhw(cpu, instruction.rt(), instruction.ra(),
                       instruction.rb(), instruction.rc());
            return;
        case 235:
            ppc::mullw(cpu, instruction.rt(), instruction.ra(),
                       instruction.rb(), instruction.rc());
            return;
        case 266:
            ppc::add(cpu, instruction.rt(), instruction.ra(),
                     instruction.rb(), instruction.rc());
            return;
        case 339:
            ppc::mfspr(cpu, instruction.rt(), instruction.spr());
            return;
        case 316:
            ppc::xor_(cpu, instruction.ra(), instruction.rs(),
                      instruction.rb(), instruction.rc());
            return;
        case 444:
            ppc::or_(cpu, instruction.ra(), instruction.rs(),
                     instruction.rb(), instruction.rc());
            return;
        case 459:
            ppc::divwu(cpu, instruction.rt(), instruction.ra(),
                       instruction.rb(), instruction.rc());
            return;
        case 491:
        case 1003:
            ppc::divw(cpu, instruction.rt(), instruction.ra(),
                      instruction.rb(), xo == 1003, instruction.rc());
            return;
        case 467:
            ppc::mtspr(cpu, instruction.rs(), instruction.spr());
            return;
        case 536:
            ppc::srw(cpu, instruction.ra(), instruction.rs(),
                     instruction.rb(), instruction.rc());
            return;
        case 597:
            ppc::lswi(cpu, image_.memory, instruction.rt(), instruction.ra(),
                      instruction.rb());
            return;
        case 725:
            ppc::stswi(cpu, image_.memory, instruction.rs(), instruction.ra(),
                       instruction.rb());
            return;
        case 824:
            ppc::srawi(cpu, instruction.ra(), instruction.rs(),
                       instruction.sh(), instruction.rc());
            return;
        case 792:
            ppc::sraw(cpu, instruction.ra(), instruction.rs(),
                      instruction.rb(), instruction.rc());
            return;
        case 922:
            ppc::extsh(cpu, instruction.ra(), instruction.rs(),
                       instruction.rc());
            return;
        case 954:
            ppc::extsb(cpu, instruction.ra(), instruction.rs(),
                       instruction.rc());
            return;
        case 983:
            ppc::stfiwx(cpu, image_.memory, instruction.rs(),
                        instruction.ra(), instruction.rb());
            return;
        case 663:
            ppc::stfsx(cpu, image_.memory, instruction.rs(),
                       instruction.ra(), instruction.rb());
            return;
        }
        break;
    case 32:
        ppc::lwz(cpu, image_.memory, instruction.rt(), instruction.ra(),
                 instruction.simm());
        return;
    case 33:
        ppc::lwzu(cpu, image_.memory, instruction.rt(), instruction.ra(),
                  instruction.simm());
        return;
    case 34:
        ppc::lbz(cpu, image_.memory, instruction.rt(), instruction.ra(),
                 instruction.simm());
        return;
    case 35:
        ppc::lbzu(cpu, image_.memory, instruction.rt(), instruction.ra(),
                  instruction.simm());
        return;
    case 36:
        ppc::stw(cpu, image_.memory, instruction.rs(), instruction.ra(),
                 instruction.simm());
        return;
    case 37:
        ppc::stwu(cpu, image_.memory, instruction.rs(), instruction.ra(),
                  instruction.simm());
        return;
    case 38:
        ppc::stb(cpu, image_.memory, instruction.rs(), instruction.ra(),
                 instruction.simm());
        return;
    case 39:
        ppc::stbu(cpu, image_.memory, instruction.rs(), instruction.ra(),
                  instruction.simm());
        return;
    case 40:
        ppc::lhz(cpu, image_.memory, instruction.rt(), instruction.ra(),
                 instruction.simm());
        return;
    case 41:
        ppc::lhzu(cpu, image_.memory, instruction.rt(), instruction.ra(),
                  instruction.simm());
        return;
    case 42:
        ppc::lha(cpu, image_.memory, instruction.rt(), instruction.ra(),
                 instruction.simm());
        return;
    case 43:
        ppc::lhau(cpu, image_.memory, instruction.rt(), instruction.ra(),
                  instruction.simm());
        return;
    case 44:
        ppc::sth(cpu, image_.memory, instruction.rs(), instruction.ra(),
                 instruction.simm());
        return;
    case 45:
        ppc::sthu(cpu, image_.memory, instruction.rs(), instruction.ra(),
                  instruction.simm());
        return;
    case 46:
        ppc::lmw(cpu, image_.memory, instruction.rt(), instruction.ra(),
                 instruction.simm());
        return;
    case 47:
        ppc::stmw(cpu, image_.memory, instruction.rs(), instruction.ra(),
                  instruction.simm());
        return;
    case 48:
        ppc::lfs(cpu, image_.memory, instruction.rt(), instruction.ra(),
                 instruction.simm());
        return;
    case 49:
        ppc::lfsu(cpu, image_.memory, instruction.rt(), instruction.ra(),
                  instruction.simm());
        return;
    case 50:
        ppc::lfd(cpu, image_.memory, instruction.rt(), instruction.ra(),
                 instruction.simm());
        return;
    case 51:
        ppc::lfdu(cpu, image_.memory, instruction.rt(), instruction.ra(),
                  instruction.simm());
        return;
    case 52:
        ppc::stfs(cpu, image_.memory, instruction.rs(), instruction.ra(),
                  instruction.simm());
        return;
    case 53:
        ppc::stfsu(cpu, image_.memory, instruction.rs(), instruction.ra(),
                   instruction.simm());
        return;
    case 54:
        ppc::stfd(cpu, image_.memory, instruction.rs(), instruction.ra(),
                  instruction.simm());
        return;
    case 55:
        ppc::stfdu(cpu, image_.memory, instruction.rs(), instruction.ra(),
                   instruction.simm());
        return;
    case 56:
        ppc::psq_l(cpu, image_.memory, instruction.rt(), instruction.ra(),
                   instruction.ps_w(), instruction.ps_i(),
                   instruction.ps_displacement());
        return;
    case 60:
        ppc::psq_st(cpu, image_.memory, instruction.rs(), instruction.ra(),
                    instruction.ps_w(), instruction.ps_i(),
                    instruction.ps_displacement());
        return;
    case 57:
        ppc::psq_lu(cpu, image_.memory, instruction.rt(), instruction.ra(),
                    instruction.ps_w(), instruction.ps_i(),
                    instruction.ps_displacement());
        return;
    case 61:
        ppc::psq_stu(cpu, image_.memory, instruction.rs(), instruction.ra(),
                     instruction.ps_w(), instruction.ps_i(),
                     instruction.ps_displacement());
        return;
    case 59:
        if (xo == 24) {
            ppc::fres(cpu, instruction.rt(), instruction.rb());
        } else if (instruction.xo5() == 18) {
            ppc::fdivs(cpu, instruction.rt(), instruction.ra(),
                       instruction.rb());
        } else if (instruction.xo5() == 25) {
            ppc::fmuls(cpu, instruction.rt(), instruction.ra(),
                       instruction.frc());
        } else if (instruction.xo5() == 29) {
            ppc::fmadds(cpu, instruction.rt(), instruction.ra(),
                        instruction.rb(), instruction.frc());
        } else if (instruction.xo5() == 30) {
            ppc::fnmsubs(cpu, instruction.rt(), instruction.ra(),
                         instruction.rb(), instruction.frc());
        } else if (instruction.xo5() == 28) {
            ppc::fmsubs(cpu, instruction.rt(), instruction.ra(),
                        instruction.rb(), instruction.frc());
        } else if (instruction.xo5() == 21) {
            ppc::fadds(cpu, instruction.rt(), instruction.ra(),
                       instruction.rb());
        } else {
            ppc::fsubs(cpu, instruction.rt(), instruction.ra(),
                       instruction.rb());
        }
        return;
    case 63:
        if (instruction.xo5() == 18) {
            ppc::fdiv(cpu, instruction.rt(), instruction.ra(),
                      instruction.rb());
        } else if (instruction.xo5() == 20) {
            ppc::fsub(cpu, instruction.rt(), instruction.ra(),
                      instruction.rb());
        } else if (instruction.xo5() == 21) {
            ppc::fadd(cpu, instruction.rt(), instruction.ra(),
                      instruction.rb());
        } else if (instruction.xo5() == 25) {
            ppc::fmul(cpu, instruction.rt(), instruction.ra(),
                      instruction.frc());
        } else if (instruction.xo5() == 28) {
            ppc::fmsub(cpu, instruction.rt(), instruction.ra(),
                       instruction.rb(), instruction.frc());
        } else if (instruction.xo5() == 29) {
            ppc::fmadd(cpu, instruction.rt(), instruction.ra(),
                       instruction.rb(), instruction.frc());
        } else if (instruction.xo5() == 30) {
            ppc::fnmsub(cpu, instruction.rt(), instruction.ra(),
                        instruction.rb(), instruction.frc());
        } else if (instruction.xo5() == 23) {
            ppc::fsel(cpu, instruction.rt(), instruction.ra(),
                      instruction.frc(), instruction.rb());
        } else if (xo == 0) {
            ppc::fcmpu(cpu, instruction.bf(), instruction.ra(),
                       instruction.rb());
        } else if (xo == 12) {
            ppc::frsp(cpu, instruction.rt(), instruction.rb());
        } else if (xo == 14) {
            ppc::fctiw(cpu, instruction.rt(), instruction.rb());
        } else if (xo == 15) {
            ppc::fctiwz(cpu, instruction.rt(), instruction.rb());
        } else if (xo == 40) {
            ppc::fneg(cpu, instruction.rt(), instruction.rb());
        } else if (xo == 264) {
            ppc::fabs(cpu, instruction.rt(), instruction.rb());
        } else if (xo == 136) {
            ppc::fnabs(cpu, instruction.rt(), instruction.rb());
        } else if (xo == 26) {
            ppc::frsqrte(cpu, instruction.rt(), instruction.rb());
        } else {
            ppc::fmr(cpu, instruction.rt(), instruction.rb());
        }
        return;
    }
}

ExecutionStop Executor::run(CPUContext& cpu, uint64_t max_instructions) {
    const auto slice = run_slice(cpu, max_instructions);
    if (slice.terminal) {
        return *slice.terminal;
    }
    auto stop = make_stop(
        StopCategory::instruction_budget,
        slice.category == SliceCategory::quantum
            ? "instruction budget exhausted"
            : "execution rescheduled without scheduler",
        cpu);
    snapshot_trace(stop, 0);
    return stop;
}

// cschain F1 (NWIIU_NATIVE_CHAIN): the next transfer after a native dispatch,
// without the diagnostic preamble of a full run_slice iteration. Every test the
// full iteration makes before a native dispatch is made here in the same order
// (running, budget, registered native, patch bypass, block fits); anything
// else (import, interpreter fallback, unaligned pc, pending bypass, a dispatch
// that made no progress) returns to run_slice, which decides exactly as before.
// So instruction_count at every block boundary and every slice end is
// unchanged. Callers hold the GuestFault try region.
void Executor::lean_dispatch(CPUContext& cpu, uint64_t endpoint,
                             uint64_t& dispatches) {
    const PatchBypass& bypass = t_patch_bypass;
    const bool direct = native_chain_ >= 2;
    GuestMemory& memory = image_.memory;
    // pm19 NWIIU_LEAN_IMPORT: an import call is handled in this loop with the
    // same steps, in the same order, as the full run_slice iteration makes for
    // it when every per-dispatch diagnostic is off (running, budget, lookup,
    // gate, handler, action, return through lr). Anything else (no handler,
    // unaligned pc, the interpreter) still returns to run_slice.
    // One import call. True = handled and returned through lr (keep going);
    // false = not handled here (nothing was touched) or the action ends the
    // slice (t_lean_import_pending set, cpu.pc still the import).
    const auto lean_import_call = [this](CPUContext& cpu) -> bool {
        const ImportTarget* import_target = nullptr;
        const HleHandler* import_handler = nullptr;
        if (gx2lean::on(gx2lean::kImport)) {
            lookup_import_cached(cpu.pc, import_target, import_handler);
        } else if (const auto import = image_.imports.find(cpu.pc);
                   import != image_.imports.end()) {
            import_target = &import->second;
            if (const auto handler = hle_handlers_.find(cpu.pc);
                handler != hle_handlers_.end()) {
                import_handler = &handler->second;
            }
        }
        if (import_target == nullptr || import_handler == nullptr) {
            return false;
        }
        cpu.current_instruction.reset();
        ++t_lean_import_calls;
        HleAction action;
        {
            struct Gate {
                HleGate* gate;
                explicit Gate(HleGate* g) : gate(g) {
                    if (gate != nullptr) gate->enter();
                }
                ~Gate() {
                    if (gate != nullptr) gate->leave();
                }
            } gate{hle_gate_};
            framecost::census_hit(cpu.lr);
            action = (*import_handler)(cpu, image_.memory);
        }
        if (!cpu.running || action == HleAction::exit) {
            cpu.running = false;
            t_lean_import_pending = 1;
            return false;
        }
        if (action == HleAction::reschedule) {
            t_lean_import_pending = 2;
            return false;
        }
        cpu.pc = cpu.lr;
        return true;
    };
    const bool imports = lean_import_enabled() && !trace_enabled_ &&
                         lean_import_diag_clear();
    while (cpu.running) {
        const uint64_t count = cpu.instruction_count;
        const uint32_t pc = cpu.pc;
        if (count >= endpoint || (pc & 3) != 0) {
            return;
        }
        const NativePage* page = native_pages_[pc >> 16].get();
        if (page == nullptr) {
            if (imports && lean_import_call(cpu)) continue;
            return;
        }
        const RegisteredNative& next = (*page)[(pc & 0xFFFF) >> 2];
        if (next.instruction_count == 0) {
            if (imports && lean_import_call(cpu)) continue;
            return;
        }
        if (next.instruction_count > endpoint - count ||
            bypass.cpu != nullptr) {
            return;
        }
        ++dispatches;
        cpu.current_instruction.reset();
        // The shard dispatcher's own entry tests for this block: a runtime
        // patch in its range sends it back (the dispatcher returns), a hook
        // address is a patch entry without `block`, and the relocated-word
        // checks only apply without an executor.
        if (direct && next.block != nullptr &&
            !(g_patch_any &&
              range_has_patch(pc, static_cast<uint32_t>(next.instruction_count)))) {
            next.block(cpu, memory);
        } else {
            next.thunk(cpu, memory);
        }
        if (cpu.pc == pc && cpu.instruction_count == count) {
            return;
        }
    }
}

ExecutionSlice Executor::run_slice(
    CPUContext& cpu, uint64_t absolute_instruction_endpoint) {
    return run_slice(cpu, absolute_instruction_endpoint, 0);
}

ExecutionSlice Executor::run_slice(
    CPUContext& cpu, uint64_t absolute_instruction_endpoint,
    uint32_t active_thread) {
    static std::unordered_map<uint32_t, uint64_t> opening_profile;
    const bool profile_opening =
        NWII_CACHED_GETENV("NWIIU_OPEN_PROFILE") != nullptr;
    const auto terminal = [this, active_thread,
                           profile_opening](ExecutionStop stop) {
        snapshot_trace(stop, active_thread);
        if (profile_opening) {
            std::vector<std::pair<uint64_t, uint32_t>> profile;
            profile.reserve(opening_profile.size());
            for (const auto& [pc, count] : opening_profile) {
                profile.emplace_back(count, pc);
            }
            std::ranges::sort(profile, std::greater{});
            std::fprintf(stderr, "OPEN PROFILE\n");
            for (size_t i = 0; i < std::min<size_t>(64, profile.size()); ++i) {
                std::fprintf(stderr, " %08X %llu\n", profile[i].second,
                             static_cast<unsigned long long>(profile[i].first));
            }
        }
        return ExecutionSlice{SliceCategory::terminal, std::move(stop)};
    };
    // Counted locally and published once per slice: a shared counter bumped
    // per block would bounce a cache line between host core threads.
    struct CountFlush {
        Executor& self;
        const CPUContext& cpu;
        uint32_t thread;
        uint64_t start_instructions;
        uint64_t dispatches{};
        uint64_t fallbacks{};
        uint64_t hle_calls{};   // cshotspot NWIIU_GUEST_CENSUS
        uint64_t interp_steps{};
        uint64_t gx2_ns{};
        uint64_t hle_other_ns{};
        ~CountFlush() {
            self.native_dispatch_count_.fetch_add(dispatches,
                                                  std::memory_order_relaxed);
            self.native_fallback_count_.fetch_add(fallbacks,
                                                  std::memory_order_relaxed);
            if (framecost::guest_census_on()) {
                framecost::guest_census().add(
                    thread, {cpu.instruction_count - start_instructions,
                             dispatches, fallbacks, hle_calls, interp_steps,
                             1, gx2_ns, hle_other_ns});
            }
        }
    } counts{*this, cpu, active_thread, cpu.instruction_count};
    framecost::PcSampleScope sample_scope;
    struct HostPcThread {  // cshotspot NWIIU_HOSTPC_SAMPLE: tag samples with the guest thread
        bool on;
        HostPcThread(uint32_t thread) : on(hostpc::configured()) {
            if (on) hostpc::current_guest_thread().store(thread, std::memory_order_relaxed);
        }
        ~HostPcThread() {
            if (on) hostpc::current_guest_thread().store(0, std::memory_order_relaxed);
        }
    } host_pc_thread{active_thread};
    // wwhd2 NWIIU_EXEC_PROFILE: per-PC dispatch counts (runtime/exec_profile.h).
    static execprofile::ExecProfile* const exec_profile = execprofile::global();
    // cschain F1: per-slice, so a test can flip the mode between slices.
    const bool lean = native_chain_ != 0 && !sample_scope.enabled &&
                      !profile_opening && exec_profile == nullptr;
    while (true) {
        // Enablement is process-cached; avoid the helper call and argument
        // loads on every dispatched block when PC sampling is disabled.
        if (sample_scope.enabled) {
            framecost::pc_sample_target(cpu.pc, cpu.lr, active_thread);
        }
        if (exec_profile != nullptr) [[unlikely]] {
            exec_profile->hit(cpu.pc);
            exec_profile->maybe_write(execprofile::global_path());
        }
        if (!cpu.running) {
            return terminal(make_stop(StopCategory::guest_exit,
                                      "guest requested exit", cpu));
        }
        if (cpu.instruction_count >= absolute_instruction_endpoint) {
            return {SliceCategory::quantum, std::nullopt};
        }
        // NWIIU_DISPATCH_RING=1 keeps the last 6000 dispatches
        // and prints them when a guest fault stops execution.
        {
            static const bool ring_on =
                NWII_CACHED_GETENV("NWIIU_DISPATCH_RING") != nullptr;
            if (ring_on) {
                struct Entry {
                    uint32_t pc, r1, lr, r3, r23, r24, r25, thread;
                    uint32_t r9, r28, r29, r31;
                };
                static const bool signal_installed = [] {
                    return std::signal(SIGUSR1, [](int) {
                               nwii_ring_dump_req.store(
                                   true, std::memory_order_relaxed);
                           }) != SIG_ERR;
                }();
                static_cast<void>(signal_installed);
                static thread_local Entry ring[6000];
                static thread_local uint32_t head = 0;
                static thread_local bool dumped = false;
                ring[head++ % 6000] = {cpu.pc,      cpu.gpr[1],  cpu.lr,
                                       cpu.gpr[3],  cpu.gpr[23], cpu.gpr[24],
                                       cpu.gpr[25], active_thread,
                                       cpu.gpr[9],  cpu.gpr[28], cpu.gpr[29],
                                       cpu.gpr[31]};
                if (nwii_ring_dump_req.exchange(false,
                                                std::memory_order_relaxed)) {
                    std::fprintf(stderr, "SIGDUMP pc=%08X lr=%08X th=%u\n", cpu.pc, cpu.lr, active_thread);
                    if (const char* dr = std::getenv("NWIIU_DUMP_RANGE")) {
                        unsigned lo = 0, hi = 0;
                        if (std::sscanf(dr, "%x-%x", &lo, &hi) == 2 && hi >= lo)
                            for (uint64_t a = lo; a < hi; a += 16) {
                                std::fprintf(stderr, "DUMP %08X:",
                                             static_cast<uint32_t>(a));
                                for (uint32_t k = 0; k < 16 && a + k < hi; ++k) std::fprintf(stderr, " %02X", image_.memory.read8(static_cast<uint32_t>(a + k), 0));
                                std::fputc(10, stderr);
                            }
                    }
                    uint32_t n = cpu.gpr[29] ? image_.memory.read32(cpu.gpr[29], cpu.pc) : 0;
                    for (int k = 0; k < 40 && n; ++k) { std::fprintf(stderr, "LIST node=%08X next=%08X ent=%08X\n", n, image_.memory.read32(n + 4, cpu.pc), image_.memory.read32(n + 8, cpu.pc)); n = image_.memory.read32(n + 4, cpu.pc); }
                    for (uint32_t i = 0; i < 6000; ++i) {
                        const Entry& entry = ring[(head + i) % 6000];
                        std::fprintf(stderr,
                                     "SRING pc=%08X r1=%08X lr=%08X "
                                     "r3=%08X r9=%08X r28=%08X r29=%08X "
                                     "r31=%08X th=%u\n",
                                     entry.pc, entry.r1, entry.lr, entry.r3,
                                     entry.r9, entry.r28, entry.r29,
                                     entry.r31, entry.thread);
                    }
                }
                if (cpu.pc == 0 && !dumped) {
                    dumped = true;
                    if (const char* dr = std::getenv("NWIIU_DUMP_RANGE")) {
                        unsigned lo = 0, hi = 0;
                        if (std::sscanf(dr, "%x-%x", &lo, &hi) == 2 && hi >= lo) {
                            for (uint64_t a = lo; a < hi; a += 16) {
                                std::fprintf(stderr, "DUMP %08X:",
                                             static_cast<uint32_t>(a));
                                for (uint32_t k = 0; k < 16 && a + k < hi; ++k)
                                    std::fprintf(stderr, " %02X", image_.memory.read8(static_cast<uint32_t>(a + k), 0));
                                std::fputc('\n', stderr);
                            }
                        }
                    }
                    for (uint32_t i = 0; i < 6000; ++i) {
                        const Entry& entry = ring[(head + i) % 6000];
                        std::fprintf(stderr,
                                     "RING pc=%08X r1=%08X lr=%08X "
                                     "r3=%08X r23=%08X r24=%08X r25=%08X "
                                     "th=%u\n",
                                     entry.pc, entry.r1, entry.lr, entry.r3,
                                     entry.r23, entry.r24, entry.r25,
                                     entry.thread);
                    }
                }
            }
        }
        // NWIIU_WATCH_RANGE=lo-hi (hex) reports every change to the
        // words in the range with the PC of the dispatch that caused it.
        {
            static thread_local uint32_t w_lo = 0, w_hi = 0;
            static thread_local bool w_init = false;
            static thread_local uint32_t w_prev[256];
            static thread_local uint32_t w_prev_pc = 0, w_count = 0;
            if (!w_init) {
                w_init = true;
                if (const char* e = std::getenv("NWIIU_WATCH_RANGE")) {
                    unsigned lo = 0, hi = 0;
                    if (std::sscanf(e, "%x-%x", &lo, &hi) == 2 && hi > lo &&
                        (hi - lo) / 4 <= 256) {
                        w_lo = lo; w_hi = hi;
                        for (uint32_t a = lo; a < hi; a += 4)
                            w_prev[(a - lo) / 4] = image_.memory.read32(a, 0);
                    }
                }
            }
            if (w_hi != 0) {
                for (uint32_t a = w_lo; a < w_hi; a += 4) {
                    const uint32_t v = image_.memory.read32(a, cpu.pc);
                    if (v != w_prev[(a - w_lo) / 4]) {
                        if (w_count++ < 4000) {
                            std::fprintf(stderr,
                                "WATCH addr=%08X %08X->%08X prev_entry_pc=%08X pc=%08X lr=%08X r1=%08X insn=%llu\n",
                                a, w_prev[(a - w_lo) / 4], v, w_prev_pc, cpu.pc, cpu.lr, cpu.gpr[1],
                                static_cast<unsigned long long>(cpu.instruction_count));
                        }
                        w_prev[(a - w_lo) / 4] = v;
                    }
                }
                w_prev_pc = cpu.pc;
            }
        }
        static thread_local std::unordered_map<uint32_t, uint64_t>
            logo_phase_calls;
        if (NWII_CACHED_GETENV("NWIIU_OPEN_TRACE") != nullptr &&
            (cpu.pc == 0x025AC1D4 || cpu.pc == 0x025AC3B8 ||
             cpu.pc == 0x025AC494 || cpu.pc == 0x025AC5E0)) {
            const uint64_t calls = ++logo_phase_calls[cpu.pc];
            if (calls == 1 || calls % 64 == 0) {
                std::fprintf(stderr,
                             "LOGO-PHASE pc=%08X call=%llu object=%08X"
                             " phase=%08X\n",
                             cpu.pc, static_cast<unsigned long long>(calls),
                             cpu.gpr[3],
                             image_.memory.read32(cpu.gpr[3] + 0x1C8,
                                                  cpu.pc));
            }
        }
        static thread_local uint64_t logo_phase_returns = 0;
        if (NWII_CACHED_GETENV("NWIIU_OPEN_TRACE") != nullptr &&
            cpu.pc == 0x02019FAC) {
            const uint64_t calls = logo_phase_returns++;
            if (calls < 10 || calls % 4096 == 0) {
                std::fprintf(stderr,
                             "LOGO-RETURN n=%llu value=%u request=%08X"
                             " table=%08X index=%u\n",
                             static_cast<unsigned long long>(calls),
                             cpu.gpr[3], cpu.gpr[31],
                             image_.memory.read32(cpu.gpr[31], cpu.pc),
                             image_.memory.read32(cpu.gpr[31] + 4, cpu.pc));
            }
        }

        if (profile_opening && cpu.current_instruction &&
            (*cpu.current_instruction & 0xFC0007FEu) == 0x4C000420u &&
            cpu.pc >= 0x02000000 && cpu.pc < 0x02900000) {
            if (++opening_profile[cpu.pc] == 64) {
                const size_t previous =
                    (cpu.history_cursor + cpu.pc_history.size() - 1) %
                    cpu.pc_history.size();
                std::fprintf(stderr, "INDIRECT %08X from=%08X\n", cpu.pc,
                             cpu.pc_history[previous]);
            }
        }
        RegisteredNative* native = nullptr;
        if ((cpu.pc & 3) == 0) {
            const auto& page = native_pages_[cpu.pc >> 16];
            if (page != nullptr) {
                auto& candidate = (*page)[(cpu.pc & 0xFFFF) >> 2];
                if (candidate.instruction_count != 0) {
                    native = &candidate;
                }
            }
        } else if (const auto found = unaligned_native_thunks_.find(cpu.pc);
                   found != unaligned_native_thunks_.end()) {
            native = &found->second;
        }
        if (native != nullptr && consume_patch_bypass(cpu, cpu.pc)) {
            native = nullptr;  // a hook handed this dispatch to the guest code
        }
        if (native != nullptr &&
            native->instruction_count <=
                absolute_instruction_endpoint - cpu.instruction_count) {
            ++counts.dispatches;
            cpu.current_instruction.reset();
            cpu.native_instruction_endpoint = absolute_instruction_endpoint;
            cpu.native_executor = this;
            try {
                native->thunk(cpu, image_.memory);
                if (lean) {
                    lean_dispatch(cpu, absolute_instruction_endpoint,
                                  counts.dispatches);
                    if (t_lean_import_pending != 0) {
                        const uint8_t pending = t_lean_import_pending;
                        t_lean_import_pending = 0;
                        if (pending == 1) {
                            return terminal(make_stop(
                                StopCategory::guest_exit,
                                "guest requested exit", cpu));
                        }
                        return {SliceCategory::reschedule, std::nullopt};
                    }
                }
            } catch (const GuestFault& fault) {
                if (NWII_CACHED_GETENV("NWIIU_STOP_CONTEXT") != nullptr) {
                    for (const uint32_t base : {cpu.gpr[10], cpu.gpr[12]}) {
                        std::fprintf(stderr, "FAULT_MEMORY base=%08X", base);
                        const uint32_t start = base & ~uint32_t{0x1F};
                        for (uint32_t offset = 0; offset < 0x60; offset += 4) {
                            uint32_t value = 0;
                            try {
                                value = image_.memory.read32(start + offset,
                                                             cpu.pc);
                            } catch (const GuestFault&) {
                                break;
                            }
                            std::fprintf(stderr, " %08X:%08X", start + offset,
                                         value);
                        }
                        std::fputc('\n', stderr);
                    }
                    uint32_t frame = cpu.gpr[1];
                    for (uint32_t depth = 0; depth < 12; ++depth) {
                        try {
                            const uint32_t caller =
                                image_.memory.read32(frame, cpu.pc);
                            if (caller <= frame || caller - frame > 0x100000) {
                                break;
                            }
                            const uint32_t return_address =
                                image_.memory.read32(caller + 4, cpu.pc);
                            std::fprintf(stderr,
                                         "FAULT_STACK depth=%u frame=%08X "
                                         "caller=%08X return=%08X\n",
                                         depth, frame, caller, return_address);
                            if (depth == 0) {
                                std::fprintf(stderr,
                                             "FAULT_CALLER_WORDS base=%08X",
                                             caller);
                                for (uint32_t offset = 0; offset < 0x50;
                                     offset += 4) {
                                    const uint32_t value =
                                        image_.memory.read32(caller + offset,
                                                             cpu.pc);
                                    std::fprintf(stderr, " %08X:%08X",
                                                 caller + offset, value);
                                }
                                std::fputc('\n', stderr);
                            }
                            frame = caller;
                        } catch (const GuestFault&) {
                            break;
                        }
                    }
                }
                return terminal(with_faulting_word(
                    make_guest_fault_stop(fault, cpu)));
            }
            continue;
        }
        if (native != nullptr) {
            ++counts.fallbacks;
        }

        const ImportTarget* import_target = nullptr;
        const HleHandler* import_handler = nullptr;
        if (gx2lean::on(gx2lean::kImport)) {
            lookup_import_cached(cpu.pc, import_target, import_handler);
        } else if (const auto import = image_.imports.find(cpu.pc);
                   import != image_.imports.end()) {
            import_target = &import->second;
            if (const auto handler = hle_handlers_.find(cpu.pc);
                handler != hle_handlers_.end()) {
                import_handler = &handler->second;
            }
        }
        if (import_target != nullptr) {
            if (import_handler == nullptr) {
                auto stop = make_stop(StopCategory::missing_hle,
                                      "unimplemented Cafe import", cpu);
                stop.module = (*import_target).module;
                stop.symbol = (*import_target).symbol;
                std::copy_n(cpu.gpr.begin() + 3, stop.argument_gprs.size(),
                            stop.argument_gprs.begin());
                return terminal(std::move(stop));
            }
            cpu.current_instruction.reset();
            struct GateScope {
                HleGate* gate;
                uint32_t pc, thread;
                const ImportTarget& import;
                bool profile;
                uint64_t start{}, acquired{}, ownership{};
                GateScope(HleGate* g, uint32_t address, uint32_t tid,
                          const ImportTarget& target)
                    : gate(g), pc(address), thread(tid), import(target),
                      profile(g != nullptr && hle_time_profile::enabled()) {
                    if (profile) start = hle_time_profile::now();
                    if (gate != nullptr) gate->enter();
                    if (profile) {
                        acquired = hle_time_profile::now();
                        ownership = hle_time_profile::ownership_time();
                    }
                }
                ~GateScope() {
                    uint64_t wall = 0, held = 0;
                    if (profile) {
                        wall = hle_time_profile::now() - acquired;
                        held = hle_time_profile::ownership_time() - ownership;
                    }
                    if (gate != nullptr) gate->leave();
                    if (profile) {
                        static thread_local HleTimingTotals totals;
                        totals.add(pc, thread, import, acquired-start, wall, held);
                    }
                }
            } gate_scope{hle_gate_, cpu.pc, active_thread, (*import_target)};
            ++counts.hle_calls;
            framecost::census_hit(cpu.lr);  // NWIIU_IMPORT_CENSUS (off: one compare)
            // NWIIU_IMPORT_TRACE=1 logs the first call of every import
            // (thread, lr) and a per-import call count table at exit.
            {
                static const bool import_trace =
                    NWII_CACHED_GETENV("NWIIU_IMPORT_TRACE") != nullptr;
                if (import_trace) {
                    struct Counts {
                        std::unordered_map<std::string, uint64_t> map;
                        ~Counts() {
                            for (const auto& e : map)
                                std::fprintf(stderr, "IMPCOUNT %s %llu\n",
                                             e.first.c_str(),
                                             static_cast<unsigned long long>(e.second));
                        }
                    };
                    static Counts counts;
                    const std::string key =
                        (*import_target).module + "::" + (*import_target).symbol;
                    if (counts.map[key]++ == 0) {
                        std::fprintf(stderr, "IMPFIRST %s thread=%u lr=%08X insn=%llu\n",
                                     key.c_str(), active_thread, cpu.lr,
                                     static_cast<unsigned long long>(cpu.instruction_count));
                    }
                }
            }
            const size_t trace_slot =
                trace_enter(cpu.pc, active_thread, (*import_target));
            HleAction action;
            // cshotspot NWIIU_GUEST_CENSUS: wall time inside the handler
            struct HleTime {
                uint64_t* total;
                uint64_t t0;
                ~HleTime() {
                    if (total != nullptr) *total += framecost::now_ns() - t0;
                }
            } hle_time{nullptr, 0};
            // gx2lean NWIIU_HLE_CENSUS: per-import wall + draw time inside
            struct HleCensusScope {
                uint32_t thread = 0, pc = 0;
                const char* name = nullptr;
                uint64_t t0 = 0, d0 = 0;
                ~HleCensusScope() {
                    if (name != nullptr)
                        framecost::hle_census().add(thread, pc, name,
                                                    framecost::now_ns() - t0,
                                                    framecost::draw_ns_now() - d0);
                }
            } hle_census_scope;
            if (framecost::hle_census_on()) {
                hle_census_scope.thread = active_thread;
                hle_census_scope.pc = cpu.pc;
                hle_census_scope.name = (*import_target).symbol.c_str();
                hle_census_scope.d0 = framecost::draw_ns_now();
                hle_census_scope.t0 = framecost::now_ns();
            }
            if (framecost::guest_census_on()) {
                hle_time.total = (*import_target).module == "gx2"
                                     ? &counts.gx2_ns
                                     : &counts.hle_other_ns;
                hle_time.t0 = framecost::now_ns();
            }
            try {
                action = (*import_handler)(cpu, image_.memory);
            } catch (const GuestFault& fault) {
                return terminal(with_faulting_word(
                    make_guest_fault_stop(fault, cpu)));
            }
            if (!cpu.running || action == HleAction::exit) {
                cpu.running = false;
                return terminal(make_stop(StopCategory::guest_exit,
                                          "guest requested exit", cpu));
            }
            if (action == HleAction::reschedule) {
                return {SliceCategory::reschedule, std::nullopt};
            }
            if (trace_slot < kHleTraceCapacity) {
                hle_trace_[trace_slot].returned = true;
            }
            cpu.pc = cpu.lr;
            continue;
        }


        ++counts.interp_steps;
        try {
            step(cpu);
        } catch (const GuestFault& fault) {
            return terminal(with_faulting_word(
                make_guest_fault_stop(fault, cpu)));
        }
    }
}
} // namespace nwii::runtime

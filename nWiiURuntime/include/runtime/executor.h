#pragma once

#include "runtime/execution_image.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace nwii::runtime {
enum class StopCategory {
    input_error,
    guest_fault,
    missing_hle,
    instruction_budget,
    guest_exit,
    deadlock,
};

inline constexpr size_t kHleTraceCapacity = 32;

struct HleCallTrace {
    uint32_t address{};
    uint32_t thread_id{};
    std::string_view module;
    std::string_view symbol;
    bool returned{};
};

struct ExecutionStop {
    StopCategory category{};
    std::string reason;
    uint32_t pc{};
    uint32_t lr{};
    uint64_t instruction_count{};
    std::array<uint32_t, 32> history{};
    size_t history_size{};
    uint32_t fault_address{};
    uint32_t fault_width{};
    MemoryAccess fault_access{};
    std::optional<uint32_t> raw_instruction;
    std::string module;
    std::string symbol;
    std::array<uint32_t, 8> argument_gprs{};
    uint32_t active_thread{};
    std::array<HleCallTrace, kHleTraceCapacity> hle_calls{};
    size_t hle_call_count{};
    bool hle_trace_truncated{};
};

enum class HleAction { return_to_lr, reschedule, exit };
enum class SliceCategory { quantum, reschedule, terminal };

struct ExecutionSlice {
    SliceCategory category{};
    std::optional<ExecutionStop> terminal;
};

using NativeThunk = void (*)(CPUContext&, GuestMemory&);

// Host-thread mode (NWIIU_HOST_THREADS): every HLE call runs inside this gate
// so Cafe OS state (scheduler, sync objects, heaps, FS, GX2) is only touched
// by one host thread at a time while recompiled guest code runs in parallel.
class HleGate {
public:
    virtual ~HleGate() = default;
    virtual void enter() = 0;
    virtual void leave() = 0;
};
using HleHandler = std::function<HleAction(CPUContext&, GuestMemory&)>;

class Executor {
public:
    explicit Executor(ExecutionImage& image);
    // `block`, when given, is the recompiled block function itself (no shard
    // dispatcher around it); NWIIU_NATIVE_CHAIN=2 enters it directly.
    void register_native(uint32_t address, uint64_t instruction_count,
                         NativeThunk thunk, NativeThunk block = nullptr);
    void register_patch(uint32_t address, NativeThunk thunk);
    bool is_patched(uint32_t address) const {
        return patched_addresses_.contains(address);
    }
    // Generated dispatchers chain blocks through a switch without returning
    // to the executor, so a patch is only honoured where the generator emitted
    // an is_patched test: at the start of each block whose address the profile
    // could hook ([hle_hooks], see native_hook_addresses). A generated module
    // declares that set here. From then on (and for patches registered
    // earlier) a patch outside the set is refused with std::runtime_error,
    // because recompiled code would run straight through it. Without a
    // declaration (hand-written dispatchers, tests, older modules that tested
    // every transition) any address is accepted.
    void declare_patch_coverage(std::span<const uint32_t> addresses);
    uint64_t native_dispatch_count() const {
        return native_dispatch_count_.load(std::memory_order_relaxed);
    }
    uint64_t native_fallback_count() const {
        return native_fallback_count_.load(std::memory_order_relaxed);
    }
    void set_hle_gate(HleGate* gate) { hle_gate_ = gate; }
    // NWIIU_NATIVE_CHAIN (cschain, default 0): after a native dispatch returns,
    // 1 = re-dispatch the next recompiled pc in a lean loop (same tests as the
    // full run_slice iteration, without its diagnostic preamble);
    // 2 = as 1, and enter the registered block function directly instead of
    // its shard dispatcher. Any per-dispatch diagnostic env keeps 0.
    int native_chain() const { return native_chain_; }
    void set_native_chain(int mode) { native_chain_ = mode; }  // tests
    void register_hle(uint32_t address, HleHandler handler);
    void set_trace_enabled(bool enabled) { trace_enabled_ = enabled; }
    void snapshot_trace(ExecutionStop& stop, uint32_t active_thread) const;
    void step(CPUContext& cpu);
    ExecutionStop run(CPUContext& cpu, uint64_t max_instructions);
    ExecutionSlice run_slice(CPUContext& cpu,
                             uint64_t absolute_instruction_endpoint);
    ExecutionSlice run_slice(CPUContext& cpu,
                             uint64_t absolute_instruction_endpoint,
                             uint32_t active_thread);

private:
    ExecutionStop with_faulting_word(ExecutionStop stop) const;
    [[noreturn]] void unsupported(uint32_t pc, const char* reason);
    struct RegisteredNative {
        uint64_t instruction_count{};
        NativeThunk thunk{};
        NativeThunk block{};
    };
    void lean_dispatch(CPUContext& cpu, uint64_t endpoint,
                       uint64_t& dispatches);
    using NativePage = std::array<RegisteredNative, 0x4000>;
    size_t trace_enter(uint32_t address, uint32_t thread_id,
                       const ImportTarget& import);
    void lookup_import_cached(uint32_t pc, const ImportTarget*& import,
                              const HleHandler*& handler) const;

    ExecutionImage& image_;
    std::vector<std::unique_ptr<NativePage>> native_pages_;
    std::map<uint32_t, RegisteredNative> unaligned_native_thunks_;
    std::set<uint32_t> patched_addresses_;
    std::optional<std::set<uint32_t>> patch_coverage_;
    std::atomic<uint64_t> native_dispatch_count_{};
    std::atomic<uint64_t> native_fallback_count_{};
    HleGate* hle_gate_{};
    // gx2lean import cache owner tag: unique per executor for the process
    // lifetime (an address can be reused by a later executor).
    uint64_t import_cache_id_{next_import_cache_id()};
    static uint64_t next_import_cache_id() {
        static std::atomic<uint64_t> next{1};
        return next.fetch_add(1, std::memory_order_relaxed);
    }
    std::map<uint32_t, HleHandler> hle_handlers_;
    std::array<HleCallTrace, kHleTraceCapacity> hle_trace_{};
    size_t hle_trace_size_{};
    size_t hle_trace_cursor_{};
    bool hle_trace_truncated_{};
    bool trace_enabled_{};
    int native_chain_{};
};
} // namespace nwii::runtime

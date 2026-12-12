#pragma once

#include "runtime/cafe_coreinit.h"
#include "runtime/cafe_olv.h"
#include "runtime/cafe_nfp.h"
#include "runtime/cafe_zlib.h"
#include "runtime/cafe_misc.h"
#include "runtime/cafe_filesystem.h"
#include "runtime/cafe_runtime.h"
#include "runtime/executor.h"
#include "runtime/native_hooks.h"

#include <array>
#include <cstdint>
#include "runtime/swap_pacer.h"
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace nwii::runtime {
inline constexpr uint64_t kSchedulerQuantum = 10000;

class Machine {
public:
    // `hle_hooks` maps a guest address to the name of a native replacement
    // (see native_hooks.h). It defaults to the WWHD set so that call sites
    // predating game profiles behave unchanged; an unknown name throws here
    // rather than quietly never firing.
    explicit Machine(
        ExecutionImage& image, std::filesystem::path title_root = {},
        std::optional<std::filesystem::path> save_root = std::nullopt,
        std::optional<std::filesystem::path> shared_font = std::nullopt,
        const std::map<uint32_t, std::string>& hle_hooks =
            default_hle_hooks());
    ~Machine();
    Machine(const Machine&) = delete;
    Machine& operator=(const Machine&) = delete;
    Machine(Machine&&) = delete;
    Machine& operator=(Machine&&) = delete;

    CPUContext& main_context();
    uint32_t main_thread_address() const;
    uint32_t add_thread(CPUContext context, int32_t priority);
    void add_suspended_thread(uint32_t address, CPUContext context,
                              int32_t priority, uint8_t affinity);
    bool has_thread(uint32_t address) const;
    void set_thread_affinity(uint32_t thread_address, uint8_t affinity);
    void resume_thread(uint32_t thread_address);
    // tphd-hle: OSSuspendThread / OSSetThreadPriority / OSCancelThread /
    // OSCheckActiveThreads support. suspend_thread takes a ready or running
    // thread out of dispatch (resume_thread brings it back) and returns true;
    // a waiting or moribund thread is left alone (false).
    bool suspend_thread(uint32_t thread_address);
    void set_thread_priority(uint32_t thread_address, int32_t priority);
    // Ends any non-current thread now (state moribund); no-op if already so.
    void terminate_thread(uint32_t thread_address);
    uint32_t active_thread_count() const;
    CPUContext& context(uint32_t thread_address);
    const CPUContext& context(uint32_t thread_address) const;

    ExecutionStop run(uint64_t global_instruction_budget,
                      uint64_t quantum);

    const CafeNfp& nfp() const { return nfp_; }
    const CafeMisc& misc() const { return misc_; }
    size_t zlib_open_streams() const { return zlib_.open_streams(); }
    CafeCoreinit& coreinit() { return coreinit_; }
    const CafeCoreinit& coreinit() const { return coreinit_; }
    CafeRuntime& cafe_runtime() { return cafe_runtime_; }
    const CafeRuntime& cafe_runtime() const { return cafe_runtime_; }
    Executor& executor() { return executor_; }

    uint32_t current_thread_address() const;
    uint32_t current_core_id() const;
    void pin_current_core();
    void unpin_current_core();
    int32_t current_thread_priority() const;
    uint64_t current_time_ticks() const;
    // NWIIU_SWAP_PACE: tie guest time to host wall time (see GuestClockTie).
    void set_clock_tie(GuestClockTie* tie) { clock_tie_ = tie; }
    GuestClockTie* clock_tie() { return clock_tie_; }
    // Raise guest time to the wall target (no-op without a started tie).
    void clamp_clock_to_wall();
    // Idle jump of virtual time to `target`, capped by wall time when tied.
    void advance_idle_to(uint64_t target);
    void queue_callback(uint32_t function, uint32_t argument,
                        bool external = false);
    void queue_audio_callback(uint32_t function,
                              std::array<uint32_t, 3> arguments,
                              CafeRuntime::AudioCallbackStage stage);
    uint64_t cancel_pending_callbacks(uint32_t function);
    // Suspend the HLE return while callbacks run on its calling guest thread.
    bool call_guest_callbacks(CPUContext& cpu,
                             std::vector<std::pair<uint32_t, uint32_t>> calls);
    // Run a two-argument guest lifecycle callback and report its result to
    // the suspended HLE before returning to the caller.
    void call_module_entry(CPUContext& cpu, uint32_t function,
                           uint32_t handle, uint32_t reason,
                           std::function<void(CPUContext&, uint32_t)> complete);
    void watch_movie_thread();
    bool return_from_callback();
    void clear_active_callback() {
        pending_callbacks_.clear();
        scheduled_threads_.fill(0);
        scheduler_slot_ = 0;
        callback_saved_context_.reset();
        active_callback_.reset();
        callback_thread_address_ = 0;
        synchronous_callbacks_.clear();
    }
    void block_current(uint32_t wait_object);
    void sleep_current_on(uint32_t wait_object, uint64_t delta_ticks);
    bool is_waiting_on(uint32_t thread_address, uint32_t wait_object) const;
    void exit_current(int32_t value);
    void block_thread(uint32_t thread_address, uint32_t wait_object);
    void wake_thread(uint32_t thread_address);
    void wake_waiters(uint32_t wait_object);
    void sleep_current(uint64_t delta_ticks);
    void dump_threads(std::ostream& output) const;
    // Host threads running Cafe cores (NWIIU_HOST_THREADS); 0 = cooperative.
    uint32_t host_thread_count() const { return host_thread_count_; }
    // Called from HLE with its gate held. Other Cafe cores may run while asleep.
    void sleep_host_until(int64_t deadline_ns);
    // Host-thread mode: would OSYieldThread hand this core to another thread?
    bool yield_would_switch() const;
    // NWIIU_STARVE_GUARD_MS: quanta handed to a starved lower-priority thread.
    uint64_t starve_guard_grants() const { return starve_guard_grants_; }

private:
    enum class ThreadState { suspended, ready, running, waiting, moribund };

    struct Thread {
        CPUContext cpu;
        uint32_t address;
        int32_t priority;
        ThreadState state;
        uint8_t affinity;
        uint32_t wait_object{};
        uint64_t enqueue_sequence{};
        uint64_t wake_tick{};
        bool sleeping{};
        uint8_t pinned_core{0xFF};
        // NWIIU_STARVE_GUARD_MS: guest time at which the thread last became
        // ready (set by enqueue).
        uint64_t ready_tick{};
    };
    struct PendingCallback {
        uint32_t function;
        uint32_t argument;
        uint32_t owner_thread;
        uint64_t queued_ns{};
        std::array<uint32_t, 2> extra_arguments{};
        CafeRuntime::AudioCallbackStage audio_stage{CafeRuntime::AudioCallbackStage::none};
        uint64_t audio_generation{};
        bool audio_callback_valid{true};
        uint64_t profile_start_instruction{};
        uint64_t profile_start_ns{};
    };
    struct CallbackCost {
        uint64_t calls{}, instructions{}, wall_ns{};
    };
    std::map<uint32_t, CallbackCost> callback_costs_;
    uint64_t callback_cost_report_ns_{};
    uint32_t callback_cost_reports_{};
    bool callback_cost_enabled_{};
    struct SynchronousCallbacks {
        CPUContext saved;
        std::deque<std::pair<uint32_t, uint32_t>> calls;
        std::optional<uint32_t> second_argument;
        std::function<void(CPUContext&, uint32_t)> complete;
    };


    Thread& thread(uint32_t address);
    const Thread& thread(uint32_t address) const;
    Thread* select_ready(uint32_t excluded_thread = 0);
    void enqueue(Thread& thread);
    void begin_callback(Thread& thread);
    void ensure_callback_return_address();
    void trace_movie_thread(const Thread& thread, const char* event);
    void begin_synchronous_callback(CPUContext& cpu,
                                    const SynchronousCallbacks& batch);
    void wake_elapsed_sleepers();
    void fire_due_alarms();  // NWIIU_ALARM_FIRE
    bool wake_earliest_sleeper();
    ExecutionStop scheduler_stop(StopCategory category, const char* reason,
                                 uint64_t instruction_count) const;

    // Host-thread mode (machine_host_threads.cpp).
    struct HostThreads;
    struct HostThreadsDeleter {
        void operator()(HostThreads* host) const;
    };
    ExecutionStop run_host_threads(uint64_t global_instruction_budget,
                                   uint64_t quantum);
    void host_worker(uint32_t worker);
    Thread* select_for_core(uint32_t core);
    void notify_host_threads();
    // cooperative scheduler on a dedicated guest host thread while
    // the main thread renders (only when the renderer enabled async mode).
    struct CoopAsync;
    struct CoopAsyncDeleter {
        void operator()(CoopAsync* coop) const;
    };
    ExecutionStop run_coop_async(uint64_t global_instruction_budget,
                                 uint64_t quantum);
    static thread_local bool coop_guest_thread_;

    ExecutionImage& image_;
    CafeCoreinit coreinit_;
    CafeFilesystem filesystem_;
    CafeOlv olv_;
    CafeNfp nfp_;
    CafeZlib zlib_;
    CafeMisc misc_;
    GuestClockTie* clock_tie_{};
    CafeRuntime cafe_runtime_;
    Executor executor_;
    NativeHookSession native_hooks_;
    std::deque<Thread> threads_;
    // Per host thread: in host-thread mode each host core thread runs its
    // own current Cafe thread. Cooperative mode only uses the main thread's.
    static thread_local Thread* current_;
    static thread_local uint64_t slice_start_instruction_count_;
    static thread_local uint32_t current_core_;
    static thread_local bool requeue_self_;
    uint32_t last_active_thread_{};
    uint32_t cross_core_wake_{};
    std::array<uint32_t, 3> scheduled_threads_{};
    std::array<uint32_t, 3> pinned_threads_{};
    uint8_t scheduler_slot_{};
    uint64_t enqueue_sequence_{};
    std::deque<PendingCallback> pending_callbacks_;
    std::optional<CPUContext> callback_saved_context_;
    std::optional<PendingCallback> active_callback_;
    uint32_t callback_thread_address_{};
    uint32_t callback_return_address_{};
    std::map<uint32_t, std::vector<SynchronousCallbacks>> synchronous_callbacks_;
    size_t borrowed_sync_depth_{};
    std::set<uint32_t> watched_movie_threads_;
    uint32_t movie_thread_trace_count_{};
    uint32_t host_thread_count_{};
    // NWIIU_STARVE_GUARD_MS (0 = off): see select_ready.
    uint64_t starve_guard_ticks_{};
    uint64_t starve_guard_grants_{};
    std::unique_ptr<HostThreads, HostThreadsDeleter> host_;
    std::unique_ptr<CoopAsync, CoopAsyncDeleter> coop_async_;
};
} // namespace nwii::runtime

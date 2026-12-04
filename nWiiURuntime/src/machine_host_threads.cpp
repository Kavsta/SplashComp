// Host-thread execution mode for the Cafe scheduler (NWIIU_HOST_THREADS).
//
// The Wii U has three PowerPC cores. The cooperative scheduler in machine.cpp
// interleaves every guest OSThread on the calling host thread; this mode runs
// the three Cafe cores on host threads instead, so guest threads on different
// cores execute recompiled code in parallel.
//
// Model (see the PR description):
// - One host worker per Cafe core (or per group of cores when fewer host
//   threads are requested). A worker picks the best ready guest thread whose
//   affinity includes its core, runs one quantum without any lock, then
//   requeues it, exactly like one iteration of the cooperative loop.
// - One "big lock" guards the scheduler and every HLE handler (Executor's
//   HleGate). Guest code runs unlocked; Cafe OS state (sync objects, heaps,
//   FS, GX2) is touched by one host thread at a time, so the HLE layer needs
//   no per-object locking. Blocking HLE calls keep their cooperative shape:
//   the handler marks the thread waiting and returns reschedule.
// - Guest atomics: stwcx. is a host CAS on the big-endian word
//   (GuestMemory::compare_exchange32); isync is an acquire fence.
// - The host main thread runs no guest code. It services renderer events
//   (SDL must stay on the main thread): GX2 notify() funnels each event to it
//   and waits. Machine::run() returns at the instruction budget after pausing
//   all workers at a slice boundary, so outside run() no guest code executes,
//   as in cooperative mode.
// - Time: ticks still advance by retired guest instructions (summed over
//   cores, as in cooperative mode). When no core has work, time jumps to the
//   earliest sleeper; nothing runnable and no sleeper is a deadlock stop.

#if defined(__APPLE__)
#include <pthread.h>
#include <pthread/qos.h>
#endif
#include "runtime/machine.h"
#include "runtime/env_cache.h"
#include "runtime/hle_time_profile.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <exception>
#include <functional>
#include <iostream>
#include <limits>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace nwii::runtime {

namespace {
bool hle_wait_parking_enabled() {
    static const bool enabled =
        NWII_CACHED_GETENV("NWIIU_HLE_PARK") != nullptr;
    return enabled;
}

// Short critical sections (scheduler pick, one HLE call) handed between three
// busy host threads: spin briefly, then either yield (default) or park on the
// atomic while an HLE owner is active. Satisfies Lockable for
// condition_variable_any.
class SpinThenBlockMutex {
public:
    void lock() {
        for (int spin = 0; spin < 2000; ++spin) {
            if (!locked_.load(std::memory_order_relaxed) &&
                !locked_.exchange(true, std::memory_order_acquire)) {
                hle_time_profile::acquired();
                return;
            }
#if defined(__aarch64__)
            asm volatile("yield");
#endif
        }
        while (locked_.exchange(true, std::memory_order_acquire)) {
            if (hle_wait_parking_enabled()) {
                locked_.wait(true, std::memory_order_relaxed);
            } else {
                std::this_thread::yield();
            }
        }
        hle_time_profile::acquired();
    }
    bool try_lock() {
        const bool acquired = !locked_.load(std::memory_order_relaxed) &&
               !locked_.exchange(true, std::memory_order_acquire);
        if (acquired) hle_time_profile::acquired();
        return acquired;
    }
    void unlock() {
        hle_time_profile::released();
        locked_.store(false, std::memory_order_release);
        if (hle_wait_parking_enabled()) locked_.notify_one();
    }

private:
    std::atomic<bool> locked_{};
};
} // namespace

struct Machine::HostThreads final : HleGate {
    explicit HostThreads(Machine& owner) : machine(owner) {}

    void enter() override { big.lock(); }
    void leave() override { big.unlock(); }

    // Runs `work` on the host main thread and waits for it.
    void run_on_main(const std::function<void()>& work) {
        if (std::this_thread::get_id() == main_id) {
            work();
            return;
        }
        // The event runs on behalf of the requesting guest thread (which
        // holds the big lock and waits), so it sees that thread as current.
        Request request{&work, Machine::current_, Machine::current_core_,
                        Machine::slice_start_instruction_count_};
        std::unique_lock control(ctl);
        requests.push_back(&request);
        notify_main();
        done_cv.wait(control, [&] { return request.done; });
    }

    // wake the main thread, which waits either on ctl_cv or (async
    // render) inside the renderer's ring service.
    void notify_main() {
        ctl_cv.notify_all();
        machine.cafe_runtime_.gx2().main_wake();
    }
    // Main-thread wait. Async render: keep consuming the render ring while
    // waiting (with `control` released), re-checking the predicate between
    // render commands.
    template <class Pred>
    void wait_main(std::unique_lock<std::mutex>& control, Pred pred) {
        auto& gx2 = machine.cafe_runtime_.gx2();
        if (!gx2.async_render()) {
            ctl_cv.wait(control, [&] {
                service(control);
                return pred();
            });
            return;
        }
        for (;;) {
            service(control);
            if (pred()) {
                return;
            }
            control.unlock();
            gx2.main_service(2000);
            control.lock();
        }
    }

    // Main thread: run queued renderer work. Called with `control` held.
    void service(std::unique_lock<std::mutex>& control) {
        while (!requests.empty()) {
            Request* request = requests.front();
            requests.pop_front();
            control.unlock();
            Machine::current_ = request->thread;
            Machine::current_core_ = request->core;
            Machine::slice_start_instruction_count_ = request->slice_start;
            (*request->work)();
            Machine::current_ = nullptr;
            control.lock();
            request->done = true;
            done_cv.notify_all();
        }
    }

    struct Request {
        const std::function<void()>* work;
        Machine::Thread* thread;
        uint32_t core;
        uint64_t slice_start;
        bool done{};
    };

    Machine& machine;
    // Scheduler + all HLE state.
    SpinThenBlockMutex big;
    std::condition_variable_any sched_cv;
    uint32_t idle{}; // workers waiting in sched_cv (guarded by big)
    std::vector<std::thread> workers;
    std::thread::id main_id;
    uint32_t busy{}; // workers inside an unlocked slice (guarded by big)

    // Run control, renderer funnel (guarded by ctl).
    std::mutex ctl;
    std::condition_variable ctl_cv;  // to main: request/budget/terminal/park
    std::condition_variable park_cv; // to workers: resume/shutdown
    std::condition_variable done_cv; // to requesters: work done
    std::deque<Request*> requests;
    bool paused{true};
    bool shutdown{};
    uint32_t parked{};
    uint64_t run_start{};
    uint64_t budget{};
    bool budget_reached{};
    std::optional<ExecutionStop> terminal;

    std::atomic<uint64_t> executed{};
    uint64_t quantum{kSchedulerQuantum};
};

void Machine::HostThreadsDeleter::operator()(HostThreads* host) const {
    delete host;
}

void Machine::sleep_host_until(int64_t deadline_ns) {
    const auto deadline = std::chrono::steady_clock::time_point(
        std::chrono::nanoseconds(deadline_ns));
    if (host_ == nullptr || current_ == nullptr) {
        std::this_thread::sleep_until(deadline);
        return;
    }
    // Keep this guest context running on its core; release only the global HLE
    // gate. Reacquire it before the handler touches any shared runtime state.
    struct Relock {
        SpinThenBlockMutex& mutex;
        ~Relock() { mutex.lock(); }
    } relock{host_->big};
    host_->big.unlock();
    std::this_thread::sleep_until(deadline);
}

// ---- cooperative scheduler off the main thread ------------------
thread_local bool Machine::coop_guest_thread_ = false;

struct Machine::CoopAsync {
    std::thread thread;
    std::mutex m;
    std::condition_variable cv;
    bool job{};
    bool done{};
    bool shutdown{};
    uint64_t budget{};
    uint64_t quantum{};
    ExecutionStop result;
    std::exception_ptr error;
};

void Machine::CoopAsyncDeleter::operator()(CoopAsync* coop) const {
    delete coop;
}

// The cooperative scheduler (Machine::run, unchanged and deterministic) runs
// on one dedicated guest host thread; the calling (SDL main) thread consumes
// the render ring until that budget slice is done. Between run() calls the
// guest thread is idle, so pump_events()/VPAD stay race-free as before.
ExecutionStop Machine::run_coop_async(uint64_t global_instruction_budget,
                                      uint64_t quantum) {
    auto& gx2 = cafe_runtime_.gx2();
    if (coop_async_ == nullptr) {
        coop_async_.reset(new CoopAsync);
        auto* coop = coop_async_.get();
        coop->thread = std::thread([this, coop] {
            coop_guest_thread_ = true;
#if defined(__APPLE__)
            // csrender: with a live-read render thread the guest thread is
            // the frame's critical path; keep it on the performance cores.
            if (cafe_runtime_.gx2().render_live()) {
                pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
            }
#endif
            std::unique_lock lock(coop->m);
            for (;;) {
                coop->cv.wait(lock,
                              [&] { return coop->job || coop->shutdown; });
                if (coop->shutdown) {
                    return;
                }
                coop->job = false;
                const uint64_t budget = coop->budget;
                const uint64_t slice = coop->quantum;
                lock.unlock();
                ExecutionStop result;
                std::exception_ptr error;
                try {
                    result = run(budget, slice);
                } catch (...) {
                    error = std::current_exception();
                }
                lock.lock();
                coop->result = std::move(result);
                coop->error = error;
                coop->done = true;
                cafe_runtime_.gx2().main_wake();
            }
        });
        std::fprintf(stderr, "ASYNC-RENDER: cooperative scheduler on a "
                             "guest host thread, main thread renders\n");
    }
    auto& coop = *coop_async_;
    {
        std::lock_guard lock(coop.m);
        coop.budget = global_instruction_budget;
        coop.quantum = quantum;
        coop.done = false;
        coop.job = true;
    }
    coop.cv.notify_all();
    for (;;) {
        {
            std::lock_guard lock(coop.m);
            if (coop.done) {
                break;
            }
        }
        gx2.main_service(2000);
    }
    std::lock_guard lock(coop.m);
    if (coop.error) {
        std::rethrow_exception(coop.error);
    }
    return coop.result;
}

Machine::~Machine() {
    if (coop_async_ != nullptr) {
        {
            std::lock_guard lock(coop_async_->m);
            coop_async_->shutdown = true;
        }
        coop_async_->cv.notify_all();
        coop_async_->thread.join();
    }
    if (host_ == nullptr) {
        return;
    }
    {
        std::lock_guard control(host_->ctl);
        host_->shutdown = true;
    }
    host_->park_cv.notify_all();
    host_->sched_cv.notify_all();
    for (auto& worker : host_->workers) {
        worker.join();
    }
    executor_.set_hle_gate(nullptr);
    cafe_runtime_.gx2().set_event_dispatch({});
}

void Machine::notify_host_threads() {
    // Only wake idle workers; requeueing the thread a worker just ran needs
    // no wake-up (that worker picks again itself).
    if (host_->idle != 0 && !requeue_self_) {
        host_->sched_cv.notify_all();
    }
}

bool Machine::yield_would_switch() const {
    if (current_ == nullptr) {
        return true;
    }
    const uint32_t core = current_core_;
    return std::any_of(threads_.begin(), threads_.end(),
                       [&](const Thread& candidate) {
                           return candidate.state == ThreadState::ready &&
                                  (candidate.affinity & (1u << core)) != 0 &&
                                  candidate.priority <= current_->priority;
                       }) ||
           !pending_callbacks_.empty();
}

Machine::Thread* Machine::select_for_core(uint32_t core) {
    const auto core_available = [this](const Thread& candidate,
                                       uint32_t slot) {
        const uint32_t pinned_address = pinned_threads_[slot];
        if (pinned_address == 0 || pinned_address == candidate.address) {
            return true;
        }
        const auto& pinned = thread(pinned_address);
        return pinned.state == ThreadState::waiting ||
               pinned.state == ThreadState::suspended ||
               pinned.state == ThreadState::moribund;
    };
    const auto best = [&](uint32_t excluded) {
        Thread* selected = nullptr;
        for (auto& candidate : threads_) {
            if (candidate.state != ThreadState::ready ||
                (candidate.affinity & (1u << core)) == 0 ||
                (candidate.pinned_core < 3 && candidate.pinned_core != core) ||
                candidate.address == excluded ||
                !core_available(candidate, core)) {
                continue;
            }
            if (selected == nullptr ||
                candidate.priority < selected->priority ||
                (candidate.priority == selected->priority &&
                 candidate.enqueue_sequence < selected->enqueue_sequence)) {
                selected = &candidate;
            }
        }
        return selected;
    };
    // Diagnostic control: a borrowed audio/decoder callback otherwise inherits
    // an arbitrary app thread's priority. Test callback starvation without
    // changing the priorities or fairness of ordinary guest threads.
    if (NWII_CACHED_GETENV("NWIIU_CALLBACK_RUN_TO_RETURN") != nullptr &&
        callback_saved_context_) {
        auto& callback_thread = thread(callback_thread_address_);
        if (callback_thread.state == ThreadState::ready &&
            (callback_thread.affinity & (1u << core)) != 0 &&
            (callback_thread.pinned_core >= 3 ||
             callback_thread.pinned_core == core) &&
            core_available(callback_thread, core)) {
            return &callback_thread;
        }
    }
    // Same callback rule as the cooperative loop: a queued guest callback
    // borrows a ready thread once its owner cannot run.
    if (!pending_callbacks_.empty() && !callback_saved_context_) {
        const uint32_t owner = pending_callbacks_.front().owner_thread;
        const bool owner_blocked =
            owner == 0 || !has_thread(owner) ||
            (thread(owner).state != ThreadState::ready &&
             thread(owner).state != ThreadState::running);
        if (owner_blocked) {
            if (Thread* borrowed = best(owner)) {
                begin_callback(*borrowed);
                return borrowed;
            }
        }
    }
    return best(0);
}

void Machine::host_worker(uint32_t worker) {
    auto& host = *host_;
    const uint32_t workers = host_thread_count_;
    std::vector<uint32_t> cores;
    // Core 1 first: it hosts the main thread and is the one most often busy.
    for (const uint32_t core : {1u, 0u, 2u}) {
        if (core % workers == worker % workers) {
            cores.push_back(core);
        }
    }
    size_t next_core = 0;
    const bool trace = NWII_CACHED_GETENV("NWIIU_HOST_THREADS_TRACE") != nullptr;
    const bool profile = NWII_CACHED_GETENV("NWIIU_THREAD_SLICE_PROFILE") != nullptr;
    std::map<std::pair<uint32_t, uint32_t>, uint64_t> slice_profile;
    std::map<std::pair<uint32_t, uint32_t>, uint64_t> slice_elapsed;
    auto profile_time = std::chrono::steady_clock::now();

    std::unique_lock lock(host.big);
    while (true) {
        bool pause = false;
        {
            std::lock_guard control(host.ctl);
            if (host.shutdown) {
                return;
            }
            // No new slice once the budget is spent or the run has stopped:
            // run() is about to pause, and cooperative mode stops exactly here.
            pause = host.paused || host.budget_reached ||
                    host.terminal.has_value();
        }
        if (pause) {
            lock.unlock();
            {
                std::unique_lock control(host.ctl);
                ++host.parked;
                host.notify_main();
                host.park_cv.wait(control, [&] {
                    return (!host.paused && !host.budget_reached &&
                            !host.terminal.has_value()) ||
                           host.shutdown;
                });
                --host.parked;
            }
            lock.lock();
            continue;
        }

        wake_elapsed_sleepers();
        Thread* selected = nullptr;
        for (size_t tried = 0; tried < cores.size() && selected == nullptr;
             ++tried) {
            const uint32_t core = cores[(next_core + tried) % cores.size()];
            selected = select_for_core(core);
            if (selected != nullptr) {
                current_core_ = core;
            }
        }
        next_core = (next_core + 1) % cores.size();

        if (selected == nullptr) {
            if (host.busy == 0) {
                const bool any_ready = std::any_of(
                    threads_.begin(), threads_.end(), [](const Thread& t) {
                        return t.state == ThreadState::ready;
                    });
                if (!any_ready && pending_callbacks_.empty()) {
                    if (wake_earliest_sleeper()) {
                        continue;
                    }
                    auto stop = scheduler_stop(
                        StopCategory::deadlock, "Cafe scheduler deadlock",
                        host.executed.load() - host.run_start);
                    std::lock_guard control(host.ctl);
                    if (!host.terminal) {
                        host.terminal = std::move(stop);
                    }
                    host.paused = true;
                    host.notify_main();
                    continue;
                }
            }
            ++host.idle;
            host.sched_cv.wait_for(lock, std::chrono::milliseconds(2));
            --host.idle;
            continue;
        }

        current_ = selected;
        selected->state = ThreadState::running;
        coreinit_.set_thread_state(selected->address, abi::kThreadRunning);
        last_active_thread_ = selected->address;
        const uint64_t before = selected->cpu.instruction_count;
        slice_start_instruction_count_ = before;
        const uint64_t endpoint =
            before > std::numeric_limits<uint64_t>::max() - host.quantum
                ? std::numeric_limits<uint64_t>::max()
                : before + host.quantum;
        if (trace) {
            static uint64_t traced = 0;
            if (traced++ < 200) {
                std::fprintf(stderr,
                             "HOSTSCHED worker=%u core=%u thread=%08X pc=%08X "
                             "priority=%d\n",
                             worker, current_core_, selected->address,
                             selected->cpu.pc, selected->priority);
            }
        }
        ++host.busy;
        const uint32_t entry_pc = selected->cpu.pc;
        const auto slice_start = profile ? std::chrono::steady_clock::now()
                                         : std::chrono::steady_clock::time_point{};
        lock.unlock();
        auto slice = executor_.run_slice(selected->cpu, endpoint,
                                         selected->address);
        const auto slice_end = profile ? std::chrono::steady_clock::now()
                                       : std::chrono::steady_clock::time_point{};
        lock.lock();
        --host.busy;

        const uint64_t delta = selected->cpu.instruction_count - before;
        if (profile) {
            slice_profile[{selected->address, entry_pc}] += delta;
            slice_elapsed[{selected->address, entry_pc}] +=
                std::chrono::duration_cast<std::chrono::microseconds>(
                    slice_end - slice_start).count();
            const auto now = std::chrono::steady_clock::now();
            if (now - profile_time >= std::chrono::seconds(2)) {
                std::vector<std::pair<uint64_t, std::pair<uint32_t, uint32_t>>> hot;
                for (const auto& [entry, instructions] : slice_profile) {
                    hot.push_back({instructions, entry});
                }
                std::sort(hot.begin(), hot.end(), std::greater<>{});
                const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    now.time_since_epoch()).count();
                std::fprintf(stderr, "THREAD-SLICE worker=%u wall_ms=%llu",
                             worker, static_cast<unsigned long long>(ms));
                for (size_t i = 0; i < std::min<size_t>(6, hot.size()); ++i) {
                    std::fprintf(stderr, " thread=%08X pc=%08X insns=%llu",
                                 hot[i].second.first, hot[i].second.second,
                                 static_cast<unsigned long long>(hot[i].first));
                }
                std::fprintf(stderr, "\n");
                hot.clear();
                for (const auto& [entry, elapsed] : slice_elapsed) {
                    hot.push_back({elapsed, entry});
                }
                std::sort(hot.begin(), hot.end(), std::greater<>{});
                std::fprintf(stderr, "THREAD-SLICE-TIME worker=%u wall_ms=%llu",
                             worker, static_cast<unsigned long long>(ms));
                for (size_t i = 0; i < std::min<size_t>(6, hot.size()); ++i) {
                    std::fprintf(stderr, " thread=%08X pc=%08X elapsed_us=%llu",
                                 hot[i].second.first, hot[i].second.second,
                                 static_cast<unsigned long long>(hot[i].first));
                }
                std::fprintf(stderr, "\n");
                slice_profile.clear();
                slice_elapsed.clear();
                profile_time = now;
            }
        }
        coreinit_.advance_ticks(delta);
        const uint64_t total = host.executed.fetch_add(delta) + delta;

        if (NWII_CACHED_GETENV("NWIIU_GAMEPLAY_THREAD_TRACE") != nullptr) {
            static auto last_snapshot = std::chrono::steady_clock::now();
            static uint32_t snapshots{};
            const auto now = std::chrono::steady_clock::now();
            if (now - last_snapshot >= std::chrono::seconds(2) && snapshots < 240) {
                last_snapshot = now;
                ++snapshots;
                std::cerr << "GAMEPLAY-THREADS swap="
                          << cafe_runtime_.gx2().state().swap_count
                          << " current=0x" << std::hex << selected->address
                          << std::dec << " wall_ms="
                          << std::chrono::duration_cast<std::chrono::milliseconds>(
                                 now.time_since_epoch()).count() << '\n';
                dump_threads(std::cerr);
            }
        }

        if (slice.category == SliceCategory::terminal) {
            if (slice.terminal->category == StopCategory::guest_exit) {
                selected->state = ThreadState::moribund;
                coreinit_.set_thread_state(selected->address,
                                           abi::kThreadMoribund);
            } else if (selected->state == ThreadState::running) {
                // Keep the faulting thread off the cores; the run is over.
                selected->state = ThreadState::suspended;
            }
            current_ = nullptr;
            std::lock_guard control(host.ctl);
            if (!host.terminal) {
                slice.terminal->instruction_count = total - host.run_start;
                host.terminal = std::move(*slice.terminal);
            }
            host.paused = true;
            host.notify_main();
            continue;
        }
        if (selected->state == ThreadState::running) {
            requeue_self_ = true;
            enqueue(*selected);
            requeue_self_ = false;
        }
        current_ = nullptr;

        std::lock_guard control(host.ctl);
        if (!host.budget_reached && total - host.run_start >= host.budget) {
            host.budget_reached = true;
            host.notify_main();
        }
    }
}

ExecutionStop Machine::run_host_threads(uint64_t global_instruction_budget,
                                        uint64_t quantum) {
    if (global_instruction_budget == 0) {
        return scheduler_stop(StopCategory::instruction_budget,
                              "global instruction budget exhausted", 0);
    }
    if (host_ == nullptr) {
        host_.reset(new HostThreads(*this));
        host_->main_id = std::this_thread::get_id();
        executor_.set_hle_gate(host_.get());
        cafe_runtime_.gx2().set_event_dispatch(
            [host = host_.get()](const std::function<void()>& work) {
                host->run_on_main(work);
            });
        host_->workers.reserve(host_thread_count_);
        for (uint32_t worker = 0; worker < host_thread_count_; ++worker) {
            host_->workers.emplace_back([this, worker] {
                host_worker(worker);
            });
        }
        std::fprintf(stderr,
                     "HOSTTHREADS on: %u host threads for 3 Cafe cores\n",
                     host_thread_count_);
    }
    auto& host = *host_;

    std::unique_lock control(host.ctl);
    // Workers are parked (initially, and after every run() return).
    host.wait_main(control,
                   [&] { return host.parked == host.workers.size(); });
    host.quantum = quantum;
    host.run_start = host.executed.load();
    host.budget = global_instruction_budget;
    host.budget_reached = false;
    host.terminal.reset();
    host.paused = false;
    host.park_cv.notify_all();

    host.wait_main(control, [&] {
        return host.budget_reached || host.terminal.has_value();
    });
    host.paused = true;
    control.unlock();
    host.sched_cv.notify_all();
    control.lock();
    host.wait_main(control,
                   [&] { return host.parked == host.workers.size(); });
    const uint64_t executed = host.executed.load() - host.run_start;
    if (host.terminal) {
        auto stop = std::move(*host.terminal);
        host.terminal.reset();
        return stop;
    }
    control.unlock();
    std::lock_guard<SpinThenBlockMutex> lock(host.big);
    return scheduler_stop(StopCategory::instruction_budget,
                          "global instruction budget exhausted", executed);
}

} // namespace nwii::runtime

#include "runtime/machine.h"
#include "runtime/frame_cost.h"
#include "runtime/idle_census.h"
#include "runtime/env_cache.h"
#include "runtime/startup_trace.h"
#include <map>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <csignal>
#include <atomic>
#include <cstring>
#include <chrono>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <utility>

namespace nwii::runtime {

thread_local Machine::Thread* Machine::current_ = nullptr;
thread_local uint64_t Machine::slice_start_instruction_count_ = 0;
thread_local uint32_t Machine::current_core_ = 0;
thread_local bool Machine::requeue_self_ = false;

namespace {

bool callback_trace_enabled(uint32_t function) {
    static const char* const filter =
        NWII_CACHED_GETENV("NWIIU_CALLBACK_TRACE");
    if (filter == nullptr) {
        return false;
    }
    if ((filter[0] == '1' && filter[1] == '\0') ||
        std::strcmp(filter, "all") == 0) {
        return true;
    }
    char* end = nullptr;
    const unsigned long address = std::strtoul(filter, &end, 16);
    return end != filter && *end == '\0' && address == function;
}

}  // namespace

Machine::Machine(ExecutionImage& image, std::filesystem::path title_root,
                 std::optional<std::filesystem::path> save_root,
                 std::optional<std::filesystem::path> shared_font,
                 const std::map<uint32_t, std::string>& hle_hooks)
    : image_(image), coreinit_(image, std::move(shared_font)),
      filesystem_(image, std::move(title_root), std::move(save_root)),
      olv_(image), nfp_(image), zlib_(image), cafe_runtime_(image), executor_(image), native_hooks_(image.memory) {
    if (const auto& root = filesystem_.save_root()) {
        // The renderer reads the resume room from the save the game boots (tiered prewarm, `auto`).
        setenv("NWIIU_SAVE_ROOT", root->c_str(), 1);
    }
    current_ = nullptr;
    slice_start_instruction_count_ = 0;
    current_core_ = 0;
    if (const char* host_threads = NWII_CACHED_GETENV("NWIIU_HOST_THREADS");
        host_threads != nullptr) {
        // 1 = on with one host thread per Cafe core (3); 2/3 = that many host
        // threads sharing the 3 cores; 0/unset = cooperative (reference).
        const unsigned long value = std::strtoul(host_threads, nullptr, 10);
        host_thread_count_ =
            value == 0 ? 0 : (value == 1 || value > 3 ? 3 : static_cast<uint32_t>(value));
    }
    // NWIIU_STARVE_GUARD_MS=<ms> (default off): see select_ready. Read per
    // Machine (not cached) so tests can construct machines with and without.
    if (const char* guard = std::getenv("NWIIU_STARVE_GUARD_MS"); guard != nullptr) {
        const unsigned long ms = std::strtoul(guard, nullptr, 10);
        starve_guard_ticks_ = static_cast<uint64_t>(ms) * (abi::kBusClockSpeed / 4) / 1000;
    }
    coreinit_.attach_machine(*this);
    cafe_runtime_.attach_machine(*this);
    if (const char* cafe_libs = std::getenv("NWIIU_CAFE_LIBS");
        cafe_libs != nullptr && *cafe_libs != '\0') {
        coreinit_.mount_cafe_libs(cafe_libs);
    }
    coreinit_.register_handlers(cafe_runtime_);
    filesystem_.register_handlers(cafe_runtime_);
    olv_.register_handlers(cafe_runtime_);
    nfp_.register_handlers(cafe_runtime_);
    zlib_.register_handlers(cafe_runtime_);
    misc_.register_handlers(cafe_runtime_);
    filesystem_.set_async_post(
        [this](uint32_t queue, uint32_t message, uint32_t pc) {
            return coreinit_.post_message(queue, message, pc);
        });
    cafe_runtime_.register_imports(executor_);
    for (const auto& [address, name] : hle_hooks) {
        // Throws "unknown HLE hook" for a name the runtime does not know; an
        // opt-in hook whose gate is off installs nothing.
        for (const auto& [at, thunk] : native_hooks_.patches(address, name)) {
            executor_.register_patch(at, thunk);
        }
    }

    CPUContext main;
    initialize_cpu(image_, main);
    threads_.push_back(
        // Cafe starts the RPX entry point on core 1. Letting the main thread
        // migrate to core 0 or 2 breaks core-mask rendezvous: guest code uses
        // the logical core ID as its rendezvous slot.
        {main, coreinit_.main_thread_address(), 16, ThreadState::ready, 2, 0,
         enqueue_sequence_++});
    coreinit_.initialize_thread(coreinit_.main_thread_address(), 1, 16,
                                image_.stack_top, image_.stack_base);
    abi::write_u8(image_.memory, coreinit_.main_thread_address(),
                  abi::kOsThreadAttrOffset, 2, 0);

    const auto add_default_thread = [&](uint32_t address, uint8_t core,
                                        uint32_t stack_bottom,
                                        uint32_t stack_top) {
        for (uint32_t offset = 0; offset < abi::kOsThreadSize; ++offset) {
            image_.memory.write8(address + offset, 0, 0);
        }
        coreinit_.initialize_thread(address, 0x8000, 16, stack_top,
                                    stack_bottom);
        coreinit_.set_thread_state(address, 0);
        CPUContext context;
        initialize_cpu(image_, context);
        context.pc = 0;
        context.lr = 0;
        context.gpr[1] = (stack_top & ~uint32_t{7}) - 8;
        context.gpr[2] = main.gpr[2];
        context.gpr[13] = main.gpr[13];
        add_suspended_thread(address, std::move(context), 16,
                             static_cast<uint8_t>(1u << core));
    };
    add_default_thread(abi::kDefaultThreadCore0, 0,
                       abi::kDefaultThreadCore0StackBottom,
                       abi::kDefaultThreadCore0StackTop);
    add_default_thread(abi::kDefaultThreadCore2, 2,
                       abi::kDefaultThreadCore2StackBottom,
                       abi::kDefaultThreadCore2StackTop);
}

CPUContext& Machine::main_context() { return threads_.front().cpu; }

uint32_t Machine::main_thread_address() const {
    return coreinit_.main_thread_address();
}

uint32_t Machine::add_thread(CPUContext context, int32_t priority) {
    if (priority < 0 || priority > 31) {
        throw std::invalid_argument("thread priority must be 0..31");
    }
    // One extra thread slot (kSecondThread). The two suspended default threads
    // added by the constructor no longer count against it.
    if (has_thread(abi::kSecondThread)) {
        throw std::runtime_error("Cafe runtime thread metadata exhausted");
    }
    const uint32_t address = abi::kSecondThread;
    threads_.push_back({std::move(context), address, priority,
                        ThreadState::ready, 7, 0, enqueue_sequence_++});
    coreinit_.initialize_thread(address, 2, priority,
                                threads_.back().cpu.gpr[1], 0);
    return address;
}
void Machine::add_suspended_thread(uint32_t address, CPUContext context,
                                   int32_t priority, uint8_t affinity) {
    if (priority < 0 || priority > 31) {
        throw std::invalid_argument("thread priority must be 0..31");
    }
    if (affinity == 0 || (affinity & ~uint8_t{7}) != 0) {
        throw std::invalid_argument("thread affinity must select a Cafe core");
    }
    if (has_thread(address)) {
        throw std::invalid_argument("duplicate Cafe thread");
    }
    threads_.push_back({std::move(context), address, priority,
                        ThreadState::suspended, affinity, 0, 0});
}

bool Machine::has_thread(uint32_t address) const {
    return std::any_of(
        threads_.begin(), threads_.end(),
        [address](const Thread& candidate) { return candidate.address == address; });
}
void Machine::set_thread_affinity(uint32_t thread_address, uint8_t affinity) {
    thread(thread_address).affinity = affinity & 7;
}
void Machine::resume_thread(uint32_t thread_address) {
    auto& resumed = thread(thread_address);
    if (resumed.state == ThreadState::suspended) {
        enqueue(resumed);
    }
}

bool Machine::suspend_thread(uint32_t thread_address) {
    auto& target = thread(thread_address);
    if (target.state != ThreadState::ready &&
        target.state != ThreadState::running) {
        return false;
    }
    target.state = ThreadState::suspended;
    return true;
}

void Machine::set_thread_priority(uint32_t thread_address, int32_t priority) {
    thread(thread_address).priority = priority;
}

void Machine::terminate_thread(uint32_t thread_address) {
    auto& target = thread(thread_address);
    if (target.state == ThreadState::moribund) {
        return;
    }
    target.state = ThreadState::moribund;
    target.sleeping = false;
    target.wait_object = 0;
    coreinit_.set_thread_state(target.address, abi::kThreadMoribund);
}

uint32_t Machine::active_thread_count() const {
    return static_cast<uint32_t>(std::count_if(
        threads_.begin(), threads_.end(), [](const Thread& candidate) {
            return candidate.state != ThreadState::moribund;
        }));
}




extern std::atomic<bool> nwii_ring_dump_req;
static std::atomic<bool> g_dump_threads_req{false};
void Machine::dump_threads(std::ostream& output) const {
    for (const auto& item : threads_) {
        // Other host cores may be updating a running CPU context. Scheduler
        // fields are gated; report registers only for stopped/current contexts.
        const bool registers_safe = item.state != ThreadState::running ||
                                    &item == current_;
        const auto reg = [&](uint32_t index) {
            return registers_safe ? item.cpu.gpr[index] : 0;
        };
        output << "THREAD address=0x" << std::hex << item.address
               << " pc=0x" << (registers_safe ? item.cpu.pc : 0)
               << " lr=0x" << (registers_safe ? item.cpu.lr : 0)
               << " registers_safe=" << registers_safe
               << " entry=0x"
               << image_.memory.read32(item.address + abi::kOsThreadEntryOffset,
                                       0)
               << " priority=" << std::dec << item.priority
               << " affinity=" << unsigned(item.affinity)
               << " state=" << static_cast<int>(item.state)
               << " wait=0x" << std::hex << item.wait_object
               << " sleeping=" << item.sleeping
               << " r3=0x" << reg(3) << " r29=0x" << reg(29)
               << " r30=0x" << reg(30) << " r31=0x" << reg(31) << '\n';
    }
    std::map<uint32_t, size_t> callbacks;
    for (const auto& callback : pending_callbacks_) ++callbacks[callback.function];
    output << "THREAD-CALLBACKS pending=" << std::dec << pending_callbacks_.size()
           << " active=0x" << std::hex
           << (active_callback_ ? active_callback_->function : 0)
           << " borrowed_thread=0x" << callback_thread_address_;
    for (const auto& [function, count] : callbacks)
        output << " function=0x" << std::hex << function << " count=" << std::dec << count;
    output << std::dec << '\n';
}

Machine::Thread& Machine::thread(uint32_t address) {
    const auto found = std::find_if(
        threads_.begin(), threads_.end(),
        [address](const Thread& candidate) { return candidate.address == address; });
    if (found == threads_.end()) {
        throw std::invalid_argument("unknown Cafe thread");
    }
    return *found;
}

const Machine::Thread& Machine::thread(uint32_t address) const {
    const auto found = std::find_if(
        threads_.begin(), threads_.end(),
        [address](const Thread& candidate) { return candidate.address == address; });
    if (found == threads_.end()) {
        throw std::invalid_argument("unknown Cafe thread");
    }
    return *found;
}

CPUContext& Machine::context(uint32_t thread_address) {
    return thread(thread_address).cpu;
}

const CPUContext& Machine::context(uint32_t thread_address) const {
    return thread(thread_address).cpu;
}

Machine::Thread* Machine::select_ready(uint32_t excluded_thread) {
    const auto schedule = [this](Thread& thread, uint32_t core) {
        if (NWII_CACHED_GETENV("NWIIU_SCHED_TRACE") != nullptr) {
            static uint64_t selection_count = 0;
            const uint64_t sequence = selection_count++;
            if (sequence < 120 || sequence % 2048 == 0) {
                std::fprintf(stderr,
                             "SCHED sequence=%llu thread=%08X pc=%08X "
                             "priority=%d affinity=%02X core=%u "
                             "pinned=%u\n",
                             static_cast<unsigned long long>(sequence),
                             thread.address, thread.cpu.pc, thread.priority,
                             thread.affinity, core, thread.pinned_core);
            }
        }
        current_core_ = core;
        scheduled_threads_[scheduler_slot_++] = thread.address;
        if (scheduler_slot_ == scheduled_threads_.size()) {
            scheduler_slot_ = 0;
            scheduled_threads_.fill(0);
        }
        return &thread;
    };

    const auto core_available = [this](const Thread& thread, uint32_t core) {
        const uint32_t pinned_address = pinned_threads_[core];
        if (pinned_address == 0 || pinned_address == thread.address) {
            return true;
        }
        const auto& pinned = this->thread(pinned_address);
        // A blocked pin owner cannot make progress until another thread gets
        // the core; the owner remains restricted to this core when awakened.
        return pinned.state == ThreadState::waiting ||
               pinned.state == ThreadState::suspended ||
               pinned.state == ThreadState::moribund;
    };
    if (cross_core_wake_ != 0 && cross_core_wake_ != excluded_thread) {
        auto& woken = thread(cross_core_wake_);
        if (woken.state == ThreadState::ready && woken.affinity != 0) {
            cross_core_wake_ = 0;
            if (woken.pinned_core < 3 &&
                core_available(woken, woken.pinned_core)) {
                return schedule(woken, woken.pinned_core);
            }
            for (uint32_t core = 0; core < 3; ++core) {
                if ((woken.affinity & (1u << core)) != 0 &&
                    core != current_core_ && core_available(woken, core)) {
                    return schedule(woken, core);
                }
            }
            if (core_available(woken, current_core_)) {
                return schedule(woken, current_core_);
            }
        }
        cross_core_wake_ = 0;
    }

    constexpr std::array<uint32_t, 3> core_order{1, 0, 2};
    for (uint32_t tried = 0; tried < 6; ++tried) {
        const uint32_t core = core_order[scheduler_slot_ % core_order.size()];
        const auto eligible = [&](const Thread& candidate) {
            return candidate.state == ThreadState::ready &&
                   (candidate.affinity & (1u << core)) != 0 &&
                   !(candidate.pinned_core < 3 && candidate.pinned_core != core) &&
                   core_available(candidate, core) &&
                   candidate.address != excluded_thread &&
                   std::find(scheduled_threads_.begin(), scheduled_threads_.end(),
                             candidate.address) == scheduled_threads_.end();
        };
        Thread* selected = nullptr;
        for (auto& candidate : threads_) {
            if (!eligible(candidate)) {
                continue;
            }
            if (selected == nullptr ||
                candidate.priority < selected->priority ||
                (candidate.priority == selected->priority &&
                 candidate.enqueue_sequence < selected->enqueue_sequence)) {
                selected = &candidate;
            }
        }
        // zelda-int NWIIU_STARVE_GUARD_MS=<ms> (default off): a lower-priority
        // thread that has been ready on this core for <ms> of guest time while
        // higher-priority work kept the core gets one quantum (the oldest such
        // thread first), then queues again. Cafe OS is strictly priority-
        // preemptive per core like this scheduler; a title's priority-16 render
        // loop gives its core away only while it waits for the next retrace,
        // which never happens when the host renders a frame slower than the
        // 30/60 Hz grid (interpreter preview, slow host): Twilight Princess HD
        // then starved its priority-17 save thread on core 1 forever and stalled
        // after the Controller Selection. Hardware-speed runs are unaffected
        // as long as the render loop blocks within <ms>.
        if (selected != nullptr && starve_guard_ticks_ != 0) {
            const uint64_t now = current_time_ticks();
            Thread* starved = nullptr;
            for (auto& candidate : threads_) {
                if (!eligible(candidate) || candidate.priority <= selected->priority ||
                    now < candidate.ready_tick ||
                    now - candidate.ready_tick < starve_guard_ticks_) {
                    continue;
                }
                if (starved == nullptr || candidate.ready_tick < starved->ready_tick) {
                    starved = &candidate;
                }
            }
            if (starved != nullptr) {
                if (starve_guard_grants_++ < 8) {
                    std::fprintf(stderr,
                                 "STARVE-GUARD thread=%08X priority=%d core=%u "
                                 "ready_ms=%.1f over=%08X priority=%d\n",
                                 starved->address, starved->priority, core,
                                 static_cast<double>(now - starved->ready_tick) * 1000.0 /
                                     (abi::kBusClockSpeed / 4),
                                 selected->address, selected->priority);
                }
                selected = starved;
            }
        }
        if (selected != nullptr) {
            return schedule(*selected, core);
        }
        scheduled_threads_[scheduler_slot_++] = 0;
        if (scheduler_slot_ == scheduled_threads_.size()) {
            scheduler_slot_ = 0;
            scheduled_threads_.fill(0);
        }
    }
    return nullptr;
}

void Machine::enqueue(Thread& candidate) {
    if (candidate.state == ThreadState::waiting) {
        trace_movie_thread(candidate, "wake");
    }
    candidate.state = ThreadState::ready;
    candidate.wait_object = 0;
    candidate.sleeping = false;
    candidate.enqueue_sequence = enqueue_sequence_++;
    if (starve_guard_ticks_ != 0) {
        candidate.ready_tick = current_time_ticks();
    }
    coreinit_.set_thread_state(candidate.address, abi::kThreadReady);
    if (host_ != nullptr) {
        notify_host_threads();
    }
}

void Machine::watch_movie_thread() {
    if (NWII_CACHED_GETENV("NWIIU_MOVIE_THREAD_TRACE") == nullptr ||
        current_ == nullptr || !watched_movie_threads_.insert(current_->address).second) {
        return;
    }
    std::string name;
    try {
        const uint32_t pointer = image_.memory.read32(
            current_->address + abi::kOsThreadNameOffset, current_->cpu.pc);
        if (pointer != 0) {
            for (uint32_t i = 0; i < 64; ++i) {
                const char c = static_cast<char>(image_.memory.read8(pointer + i, 0));
                if (c == 0) break;
                name.push_back(c);
            }
        }
    } catch (const GuestFault&) {
        name = "unreadable";
    }
    std::fprintf(stderr, "MOVIE-THREAD watch thread=%08X name=%s priority=%d affinity=%u\n",
                 current_->address, name.c_str(), current_->priority,
                 static_cast<unsigned>(current_->affinity));
    trace_movie_thread(*current_, "submit");
}

void Machine::trace_movie_thread(const Thread& candidate, const char* event) {
    if (!watched_movie_threads_.contains(candidate.address)) {
        return;
    }
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    // Color Splash-specific probes, derived from the guest audio wait loops.
    // Keep snapshots independent of the high-frequency sleep/wake trace limit.
    if (NWII_CACHED_GETENV("NWIIU_MOVIE_AUDIO_WAIT_TRACE") != nullptr &&
        &candidate == current_ && std::string_view(event) == "sleep" &&
        (candidate.cpu.lr == 0x02434984 || candidate.cpu.lr == 0x0243493C ||
         candidate.cpu.lr == 0x02434C78 || candidate.cpu.lr == 0x02434CC8)) {
        static std::map<uint32_t, int64_t> last_snapshot;
        static uint32_t snapshots{};
        auto& last = last_snapshot[candidate.address];
        if (now - last >= 100 && snapshots < 1000) {
            last = now;
            ++snapshots;
            try {
                const uint32_t object = candidate.cpu.gpr[31];
                const uint32_t pcm = image_.memory.read32(object + 0xB0, 0);
                const uint32_t write = image_.memory.read16(pcm + 0x54, 0);
                const uint32_t read = image_.memory.read16(pcm + 0x56, 0);
                uint32_t full = 0;
                for (uint32_t i = 0; i < 64; ++i)
                    full += image_.memory.read8(pcm + 0x5C + i * 8, 0) != 0;
                const uint32_t voice = image_.memory.read32(pcm + 0x2C, 0);
                std::fprintf(stderr,
                    "MOVIE-AUDIO-WAIT wall_ms=%llu thread=%08X lr=%08X "
                    "object=%08X flags=%02X,%02X,%02X,%02X,%02X,%02X "
                    "pcm=%08X write=%u read=%u full=%u sample=%u voice=%08X "
                    "offset=%u playing=%u\n",
                    static_cast<unsigned long long>(now), candidate.address,
                    candidate.cpu.lr, object,
                    image_.memory.read8(object + 0xB4, 0),
                    image_.memory.read8(object + 0xB5, 0),
                    image_.memory.read8(object + 0xB6, 0),
                    image_.memory.read8(object + 0xB7, 0),
                    image_.memory.read8(object + 0xB8, 0),
                    image_.memory.read8(object + 0xB9, 0), pcm, write, read, full,
                    image_.memory.read32(pcm + 0x50, 0), voice,
                    voice == 0 ? 0 : image_.memory.read32(voice + 0x40, 0),
                    voice == 0 ? 0 : image_.memory.read32(voice + 4, 0));
            } catch (const GuestFault&) {
                std::fprintf(stderr, "MOVIE-AUDIO-WAIT unreadable thread=%08X\n",
                             candidate.address);
            }
        }
    }
    if (movie_thread_trace_count_++ >= 10000) return;
    const uint32_t pc = &candidate == current_ || candidate.state != ThreadState::running
        ? candidate.cpu.pc : 0;
    std::fprintf(stderr,
                 "MOVIE-THREAD event=%s wall_ms=%llu thread=%08X pc=%08X lr=%08X "
                 "state=%u wait=%08X sleeping=%u wake_tick=%llu ticks=%llu\n",
                 event, static_cast<unsigned long long>(now), candidate.address,
                 pc, pc == 0 ? 0 : candidate.cpu.lr,
                 static_cast<unsigned>(candidate.state), candidate.wait_object,
                 candidate.sleeping ? 1u : 0u,
                 static_cast<unsigned long long>(candidate.wake_tick),
                 static_cast<unsigned long long>(coreinit_.ticks()));
}
void Machine::ensure_callback_return_address() {
    if (callback_return_address_ == 0) {
        const auto found = std::find_if(
            image_.imports.begin(), image_.imports.end(),
            [](const auto& item) {
                return item.second.module == "coreinit" &&
                       item.second.symbol == "OSExitThread";
            });
        if (found == image_.imports.end()) {
            throw std::logic_error("guest callback requires OSExitThread");
        }
        callback_return_address_ = found->first;
    }
}

void Machine::queue_callback(uint32_t function, uint32_t argument,
                             bool external) {
    if (function == 0) {
        return;
    }
    ensure_callback_return_address();
    const bool stats = NWII_CACHED_GETENV("NWIIU_CALLBACK_STATS") != nullptr;
    const uint64_t now = stats ? static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count()) : 0;
    pending_callbacks_.push_back(
        {function, argument,
         external || current_ == nullptr ? 0 : current_->address, now});
    if (callback_trace_enabled(function)) {
        std::fprintf(stderr,
                     "CALLBACK-TRACE queued function=%08X argument=%08X "
                     "depth=%zu owner=%08X external=%d\n",
                     function, argument, pending_callbacks_.size(),
                     external || current_ == nullptr ? 0 : current_->address,
                     external ? 1 : 0);
    }
    if (NWII_CACHED_GETENV("NWIIU_CALLBACK_QUEUE_TRACE") != nullptr) {
        static size_t peak_depth = 0;
        const size_t depth = pending_callbacks_.size();
        if (depth > peak_depth) {
            peak_depth = depth;
            if (depth >= 4) {
                std::fprintf(stderr,
                             "CALLBACK-QUEUE peak=%zu function=%08X "
                             "owner=%08X external=%d\n",
                             depth, function,
                             external || current_ == nullptr
                                 ? 0
                                 : current_->address,
                             external ? 1 : 0);
            }
        }
    }
    if (stats) {
        static uint64_t last_report{};
        if (now - last_report >= 2'000'000'000ULL) {
            last_report = now;
            std::map<uint32_t, std::pair<size_t, uint64_t>> groups;
            for (const auto& pending : pending_callbacks_) {
                auto& group = groups[pending.function];
                ++group.first;
                group.second = std::max(group.second, now - pending.queued_ns);
            }
            std::fprintf(stderr,
                         "CALLBACK_STATS swap=%llu pending=%zu active=%08X",
                         static_cast<unsigned long long>(
                             cafe_runtime_.gx2().state().swap_count),
                         pending_callbacks_.size(),
                         active_callback_ ? active_callback_->function : 0);
            if (active_callback_ && has_thread(callback_thread_address_)) {
                const auto& borrowed = thread(callback_thread_address_);
                std::fprintf(stderr,
                             " thread=%08X state=%u priority=%d wait=%08X",
                             borrowed.address, static_cast<unsigned>(borrowed.state),
                             borrowed.priority, borrowed.wait_object);
            }
            for (const auto& [target, group] : groups) {
                std::fprintf(stderr,
                             " function=%08X count=%zu oldest_ms=%llu",
                             target, group.first,
                             static_cast<unsigned long long>(group.second / 1'000'000));
            }
            std::fprintf(stderr, "\n");
        }
    }
}

void Machine::queue_audio_callback(uint32_t function,
                                    std::array<uint32_t, 3> arguments,
                                    CafeRuntime::AudioCallbackStage stage) {
    ensure_callback_return_address();
    // The return thunk also supplies a scheduler boundary when no guest callback
    // is registered. Preparation/capture still have to run for that frame.
    queue_callback(function != 0 ? function : callback_return_address_,
                   arguments[0], true);
    auto& callback = pending_callbacks_.back();
    callback.extra_arguments = {arguments[1], arguments[2]};
    callback.audio_stage = stage;
    callback.audio_generation = cafe_runtime_.audio_generation();
}

void Machine::begin_synchronous_callback(CPUContext& cpu,
                                        const SynchronousCallbacks& batch) {
    const uint64_t instructions = cpu.instruction_count;
    cpu = batch.saved;
    cpu.instruction_count = instructions;
    cpu.gpr[1] = (cpu.gpr[1] - 0x400u) & ~0xFu;
    image_.memory.write32(cpu.gpr[1], 0, cpu.pc);
    cpu.pc = batch.calls.front().first;
    cpu.lr = callback_return_address_;
    cpu.gpr[3] = batch.calls.front().second;
    if (batch.second_argument.has_value()) {
        cpu.gpr[4] = *batch.second_argument;
    }
}

bool Machine::call_guest_callbacks(
    CPUContext& cpu, std::vector<std::pair<uint32_t, uint32_t>> calls) {
    if (calls.empty()) {
        return false;
    }
    if (current_ == nullptr || &current_->cpu != &cpu) {
        throw std::logic_error(
            "synchronous callback requires the calling guest thread");
    }
    ensure_callback_return_address();
    for (const auto& [function, argument] : calls) {
        (void)argument;
        image_.memory.validate(function, 4, cpu.pc, MemoryAccess::execute);
    }
    SynchronousCallbacks batch{cpu, {calls.begin(), calls.end()}, {}, {}};
    batch.saved.pc = cpu.lr;
    synchronous_callbacks_[current_->address].push_back(std::move(batch));
    begin_synchronous_callback(
        cpu, synchronous_callbacks_.at(current_->address).back());
    return true;
}

void Machine::call_module_entry(
    CPUContext& cpu, uint32_t function, uint32_t handle, uint32_t reason,
    std::function<void(CPUContext&, uint32_t)> complete) {
    if (current_ == nullptr || &current_->cpu != &cpu) {
        throw std::logic_error("module entry requires the calling guest thread");
    }
    ensure_callback_return_address();
    image_.memory.validate(function, 4, cpu.pc, MemoryAccess::execute);
    SynchronousCallbacks batch{cpu, {{function, handle}}, reason, std::move(complete)};
    batch.saved.pc = cpu.lr;
    auto& callbacks = synchronous_callbacks_[current_->address];
    callbacks.push_back(std::move(batch));
    begin_synchronous_callback(cpu, callbacks.back());
}

uint64_t Machine::cancel_pending_callbacks(uint32_t function) {
    if (function == 0) {
        return 0;
    }
    const size_t removed = std::erase_if(
        pending_callbacks_, [function](const PendingCallback& callback) {
            return callback.function == function;
        });
    if (NWII_CACHED_GETENV("NWIIU_CALLBACK_CANCEL_TRACE") != nullptr) {
        const bool active = active_callback_.has_value() &&
                            active_callback_->function == function;
        std::fprintf(stderr,
                     "CALLBACK cancel function=%08X removed=%zu remaining=%zu "
                     "active=%u\n",
                     function, removed, pending_callbacks_.size(),
                     active ? 1u : 0u);
    }
    return static_cast<uint64_t>(removed);
}

void Machine::begin_callback(Thread& candidate) {
    auto callback = pending_callbacks_.front();
    pending_callbacks_.pop_front();
    if (callback.audio_stage != CafeRuntime::AudioCallbackStage::none) {
        if (callback.audio_generation != cafe_runtime_.audio_generation()) {
            return;
        }
        if (!cafe_runtime_.audio_callback_current(
                callback.audio_stage, callback.argument, callback.function,
                callback.extra_arguments[0])) {
            callback.function = callback_return_address_;
            callback.audio_callback_valid = false;
        }
        cafe_runtime_.begin_audio_callback(callback.audio_stage, callback.argument);
    } else {
        cafe_runtime_.prepare_audio_frame(callback.argument);
    }
    if (callback_trace_enabled(callback.function)) {
        std::fprintf(stderr,
                     "CALLBACK begin function=%08X thread=%08X saved_pc=%08X "
                     "sp=%08X r3=%08X argument=%08X queue_depth=%zu\n",
                     callback.function, candidate.address, candidate.cpu.pc,
                     candidate.cpu.gpr[1], candidate.cpu.gpr[3],
                     callback.argument, pending_callbacks_.size());
    }
    callback_saved_context_ = candidate.cpu;
    const auto synchronous = synchronous_callbacks_.find(candidate.address);
    borrowed_sync_depth_ = synchronous == synchronous_callbacks_.end()
        ? 0 : synchronous->second.size();
    active_callback_ = callback;
    const bool profile = cafe_runtime_.audio_profile();
    if (profile && !callback_cost_enabled_) {
        callback_costs_.clear();
        callback_cost_reports_ = 0;
        callback_cost_report_ns_ = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    callback_cost_enabled_ = profile;
    // Bound both reporting and collection if an experiment is left enabled.
    // The elapsed interval includes guest scheduling; it is callback latency,
    // not exclusive CPU time.
    if (profile && callback_cost_reports_ < 32 &&
        callback.function < 0xC0000000 &&
        (callback_costs_.size() < 64 || callback_costs_.contains(callback.function))) {
        active_callback_->profile_start_instruction = candidate.cpu.instruction_count;
        active_callback_->profile_start_ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    callback_thread_address_ = candidate.address;
    // a callback borrows a guest thread at an arbitrary instruction,
    // possibly inside a function prologue (LR already stored in the caller
    // frame slot 4(r1), stwu not yet run). The callback prologue would
    // overwrite that slot, so the interrupted function later returned into the
    // exit stub (thread died, main hung waiting for it). Real hardware runs
    // callbacks on a separate context; give it a fresh frame below the
    // interrupted stack (gap), restored by return_from_callback.
    if (NWII_CACHED_GETENV("NWIIU_CALLBACK_SHARED_STACK") == nullptr) {
        const uint32_t sp = (candidate.cpu.gpr[1] - 0x400u) & ~0xFu;
        image_.memory.write32(sp, 0, candidate.cpu.pc);
        candidate.cpu.gpr[1] = sp;
    }
    candidate.cpu.pc = callback.function;
    candidate.cpu.lr = callback_return_address_;
    candidate.cpu.gpr[3] = callback.argument;
    if (callback.audio_stage != CafeRuntime::AudioCallbackStage::none) {
        candidate.cpu.gpr[4] = callback.extra_arguments[0];
        candidate.cpu.gpr[5] = callback.extra_arguments[1];
    }
}

bool Machine::return_from_callback() {
    if (current_ == nullptr) {
        return false;
    }
    const auto synchronous = synchronous_callbacks_.find(current_->address);
    const bool borrowed = callback_saved_context_ &&
                          current_->address == callback_thread_address_;
    if (synchronous != synchronous_callbacks_.end() &&
        (!borrowed || synchronous->second.size() > borrowed_sync_depth_)) {
        auto& batch = synchronous->second.back();
        batch.calls.pop_front();
        if (!batch.calls.empty()) {
            begin_synchronous_callback(current_->cpu, batch);
        } else {
            const uint64_t instructions = current_->cpu.instruction_count;
            const uint32_t result = current_->cpu.gpr[3];
            auto complete = std::move(batch.complete);
            current_->cpu = std::move(batch.saved);
            current_->cpu.instruction_count = instructions;
            synchronous->second.pop_back();
            if (synchronous->second.empty()) {
                synchronous_callbacks_.erase(synchronous);
            }
            if (complete) {
                complete(current_->cpu, result);
            }
        }
        enqueue(*current_);
        return true;
    }
    if (current_ == nullptr || !callback_saved_context_ ||
        current_->address != callback_thread_address_) {
        return false;
    }
    if (callback_trace_enabled(active_callback_->function)) {
        std::fprintf(stderr,
                     "CALLBACK return function=%08X thread=%08X argument=%08X "
                     "callback_pc=%08X restore_pc=%08X sp=%08X r3=%08X\n",
                     active_callback_->function, current_->address,
                     active_callback_->argument, current_->cpu.pc,
                     callback_saved_context_->pc,
                     callback_saved_context_->gpr[1],
                     callback_saved_context_->gpr[3]);
    }
    if (active_callback_->profile_start_ns != 0) {
        const uint64_t now = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
        auto& cost = callback_costs_[active_callback_->function];
        ++cost.calls;
        cost.instructions += current_->cpu.instruction_count - active_callback_->profile_start_instruction;
        cost.wall_ns += now - active_callback_->profile_start_ns;
        if (callback_cost_reports_ < 32 && now - callback_cost_report_ns_ >= 2'000'000'000) {
            for (const auto& [function, totals] : callback_costs_) {
                std::fprintf(stderr,
                    "AUDIO-CALL-COST function=%08X calls=%llu guest_insns=%llu wall_ms=%.3f\n",
                    function, static_cast<unsigned long long>(totals.calls),
                    static_cast<unsigned long long>(totals.instructions), totals.wall_ns / 1e6);
            }
            ++callback_cost_reports_;
            callback_cost_report_ns_ = now;
        }
    }
    if (active_callback_->audio_stage != CafeRuntime::AudioCallbackStage::none) {
        if (active_callback_->audio_generation == cafe_runtime_.audio_generation() &&
            (active_callback_->audio_stage != CafeRuntime::AudioCallbackStage::aux ||
             active_callback_->audio_callback_valid)) {
            cafe_runtime_.end_audio_callback(active_callback_->audio_stage,
                                              active_callback_->argument);
        }
    } else {
        cafe_runtime_.capture_audio_frame(active_callback_->argument);
    }
    const uint64_t instruction_count = current_->cpu.instruction_count;
    current_->cpu = std::move(*callback_saved_context_);
    current_->cpu.instruction_count = instruction_count;
    callback_saved_context_.reset();
    active_callback_.reset();
    callback_thread_address_ = 0;
    enqueue(*current_);
    return true;
}


ExecutionStop Machine::scheduler_stop(StopCategory category, const char* reason,
                                      uint64_t instruction_count) const {
    ExecutionStop stop;
    stop.category = category;
    stop.reason = reason;
    stop.instruction_count = instruction_count;
    if (!threads_.empty()) {
        const auto& cpu = last_active_thread_ == 0
                              ? threads_.front().cpu
                              : thread(last_active_thread_).cpu;
        if (NWII_CACHED_GETENV("NWIIU_STOP_CONTEXT") != nullptr) {
            static uint64_t next_report = 250'000'000;
            if (cpu.instruction_count >= next_report) {
                uint32_t ready_threads = 0;
                uint32_t waiting_threads = 0;
                for (const auto& candidate : threads_) {
                    ready_threads += candidate.state == ThreadState::ready;
                    waiting_threads +=
                        candidate.state == ThreadState::waiting;
                }
                const uint32_t wait_object = cpu.gpr[31];
                uint32_t nested_object = 0;
                uint8_t wait_flag = 0xFF;
                uint8_t nested_wait_flag = 0xFF;
                try {
                    wait_flag = image_.memory.read8(wait_object + 0x77,
                                                    cpu.pc);
                    nested_object = image_.memory.read32(wait_object,
                                                         cpu.pc);
                    if (nested_object != 0) {
                        nested_wait_flag = image_.memory.read8(
                            nested_object + 0x77, cpu.pc);
                    }
                } catch (const GuestFault&) {
                }
                std::fprintf(stderr,
                             "GUEST_PROGRESS thread=%08X pc=%08X lr=%08X "
                             "r3=%08X r4=%08X r5=%08X r6=%08X r7=%08X "
                             "r8=%08X r9=%08X r10=%08X "
                             "priority=%d ready=%u waiting=%u "
                             "wait_object=%08X flag=%02X nested=%08X "
                             "nested_flag=%02X instructions=%llu\n",
                             last_active_thread_, cpu.pc, cpu.lr, cpu.gpr[3],
                             cpu.gpr[4], cpu.gpr[5], cpu.gpr[6], cpu.gpr[7],
                             cpu.gpr[8], cpu.gpr[9], cpu.gpr[10],
                             thread(last_active_thread_).priority,
                             ready_threads, waiting_threads, wait_object,
                             wait_flag, nested_object, nested_wait_flag,
                             static_cast<unsigned long long>(
                                 cpu.instruction_count));
                const auto& gpu = cafe_runtime_.gx2().state();
                std::fprintf(
                    stderr,
                    "GUEST_GPU draws=%llu swaps=%u flips=%u vsync=%llu\n",
                    static_cast<unsigned long long>(gpu.draw_count),
                    gpu.swap_count, gpu.flip_count,
                    static_cast<unsigned long long>(gpu.vsync_wait_count));
                const auto& color = gpu.color_buffers[0];
                const auto& attribute = gpu.attribute_buffers[0];
                std::fprintf(
                    stderr,
                    "GUEST_GPU_STATE color=%u/%08X+%08X attribute=%u/"
                    "%08X+%08X/%u shaders=%08X,%08X,%08X "
                    "draw=%u/%u/%u scan_copy=%llu/%u/%08X\n",
                    color.valid, color.args[0], color.args[1],
                    attribute.valid, attribute.address, attribute.size,
                    attribute.stride, gpu.vertex_shader_address,
                    gpu.pixel_shader_address, gpu.fetch_shader_address,
                    gpu.last_draw.valid, gpu.last_draw.mode,
                    gpu.last_draw.count,
                    static_cast<unsigned long long>(gpu.scan_copy_count),
                    gpu.last_scan_copy.valid, gpu.last_scan_copy.args[0]);
                for (const auto& candidate : threads_) {
                    const uint32_t event_address =
                        candidate.wait_object != 0
                            ? candidate.wait_object
                            : candidate.cpu.gpr[3];
                    uint32_t event_value = 0xFFFFFFFF;
                    uint32_t event_mode = 0xFFFFFFFF;
                    if (event_address != 0 &&
                        (candidate.wait_object != 0 ||
                         candidate.cpu.pc == 0xC00047C0)) {
                        try {
                            event_value = image_.memory.read32(
                                event_address + 0x0C, candidate.cpu.pc);
                            event_mode = image_.memory.read32(
                                event_address + 0x20, candidate.cpu.pc);
                        } catch (const GuestFault&) {
                        }
                    }
                    std::fprintf(
                        stderr,
                        "GUEST_THREAD address=%08X priority=%d state=%u "
                        "pc=%08X lr=%08X r3=%08X r29=%08X r30=%08X "
                        "r31=%08X entry=%08X wait=%08X "
                        "event=%08X value=%08X mode=%08X affinity=%02X\n",
                        candidate.address, candidate.priority,
                        static_cast<unsigned>(candidate.state),
                        candidate.cpu.pc, candidate.cpu.lr,
                        candidate.cpu.gpr[3], candidate.cpu.gpr[29],
                        candidate.cpu.gpr[30], candidate.cpu.gpr[31],
                        image_.memory.read32(
                            candidate.address + abi::kOsThreadEntryOffset,
                            candidate.cpu.pc),
                        candidate.wait_object,
                        event_address, event_value, event_mode,
                        candidate.affinity);
                    if (candidate.cpu.pc >= 0x025E1F04 &&
                        candidate.cpu.pc <= 0x025E2130) {
                        uint32_t queue_head = 0;
                        uint8_t queue_flag = 0xFF;
                        try {
                            queue_head = image_.memory.read32(
                                candidate.cpu.gpr[31], candidate.cpu.pc);
                            if (queue_head != 0) {
                                queue_flag = image_.memory.read8(
                                    queue_head + 0x77, candidate.cpu.pc);
                            }
                        } catch (const GuestFault&) {
                        }
                        std::fprintf(
                            stderr,
                            "GUEST_SPIN_QUEUE thread=%08X object=%08X "
                            "head=%08X flag=%02X\n",
                            candidate.address, candidate.cpu.gpr[31],
                            queue_head, queue_flag);
                    }
                    if (candidate.cpu.lr == 0x02379AC0) {
                        uint32_t condition_object = 0;
                        uint8_t condition_ready = 0xFF;
                        uint8_t condition_pending = 0xFF;
                        uint32_t phase_a = 0xFFFFFFFF;
                        uint32_t phase_b = 0xFFFFFFFF;
                        try {
                            condition_object = image_.memory.read32(
                                candidate.cpu.gpr[29], candidate.cpu.pc);
                            if (condition_object != 0) {
                                condition_ready = image_.memory.read8(
                                    condition_object, candidate.cpu.pc);
                                condition_pending = image_.memory.read8(
                                    condition_object + 1, candidate.cpu.pc);
                            }
                            phase_a = image_.memory.read32(
                                candidate.cpu.gpr[30] + 0x80,
                                candidate.cpu.pc);
                            phase_b = image_.memory.read32(
                                candidate.cpu.gpr[30] + 0x84,
                                candidate.cpu.pc);
                        } catch (const GuestFault&) {
                        }
                        std::fprintf(
                            stderr,
                            "GUEST_WAIT_CONTEXT thread=%08X obj=%08X "
                            "flags=%02X/%02X phase=%08X/%08X\n",
                            candidate.address, condition_object,
                            condition_ready, condition_pending, phase_a,
                            phase_b);
                        std::fprintf(stderr,
                                     "GUEST_WAIT_WORDS thread=%08X",
                                     candidate.address);
                        for (uint32_t offset = 0; offset < 0x80;
                             offset += 4) {
                            uint32_t word = 0xFFFFFFFF;
                            try {
                                word = image_.memory.read32(
                                    condition_object + offset,
                                    candidate.cpu.pc);
                            } catch (const GuestFault&) {
                            }
                            std::fprintf(stderr, " %08X", word);
                        }
                        std::fprintf(stderr, "\n");
                    }
                }
                next_report += 250'000'000;
            }
        }
        stop.pc = cpu.pc;
        stop.lr = cpu.lr;
        stop.history_size = cpu.history_size;
        const size_t oldest =
            (cpu.history_cursor + cpu.pc_history.size() - cpu.history_size) %
            cpu.pc_history.size();
        for (size_t index = 0; index < cpu.history_size; ++index) {
            stop.history[index] =
                cpu.pc_history[(oldest + index) % cpu.pc_history.size()];
        }
    }
    executor_.snapshot_trace(stop, last_active_thread_);
    return stop;
}

ExecutionStop Machine::run(uint64_t global_instruction_budget,
                           uint64_t quantum) {
    if (quantum == 0) {
        throw std::invalid_argument("scheduler quantum must be positive");
    }
    if (host_thread_count_ != 0) {
        return run_host_threads(global_instruction_budget, quantum);
    }
    if (!coop_guest_thread_ && cafe_runtime_.gx2().async_render()) {
        return run_coop_async(global_instruction_budget, quantum);
    }
    uint64_t executed = 0;
    const bool sync_trace = NWII_CACHED_GETENV("NWIIU_CS_SYNC_TRACE") != nullptr;
    constexpr std::array<uint32_t, 12> sync_watch_addresses{
        0x2C5A23C3u, 0x4DEA63E8u, 0x4DEA63E9u,
        0x4DEA6424u, 0x4DEA6448u, 0x4DEA6498u,
        0x1054CA5Cu, 0x1054CA80u, 0x1054CA84u, 0x1054CA88u,
        0x1054CA8Cu, 0x10130744u};
    constexpr std::array<uint8_t, 12> sync_watch_widths{
        1, 1, 1, 4, 4, 4, 4, 4, 4, 4, 4, 4};
    std::array<uint32_t, sync_watch_addresses.size()> previous_sync_values{};
    previous_sync_values.fill(std::numeric_limits<uint32_t>::max());
    if (global_instruction_budget == 0) {
        return scheduler_stop(StopCategory::instruction_budget,
                              "global instruction budget exhausted", 0);
    }

    static const bool sig_dump_on = [] {
        if (NWII_CACHED_GETENV("NWIIU_DISPATCH_RING") != nullptr)
            std::signal(SIGUSR2, [](int) { g_dump_threads_req.store(true); });
        return true; }();
    (void)sig_dump_on;
    while (executed < global_instruction_budget) {
        if (g_dump_threads_req.exchange(false)) { std::cerr << "THREADDUMP\n"; dump_threads(std::cerr); std::cerr << std::dec; }
        wake_elapsed_sleepers();
        fire_due_alarms();
        current_ = select_ready();
        if (current_ == nullptr) {
            if (wake_earliest_sleeper()) {
                continue;
            }
            return scheduler_stop(StopCategory::deadlock,
                                  "Cafe scheduler deadlock", executed);
        }
        if (!pending_callbacks_.empty() && !callback_saved_context_) {
            const uint32_t owner = pending_callbacks_.front().owner_thread;
            const bool owner_blocked =
                owner == 0 || !has_thread(owner) ||
                (thread(owner).state != ThreadState::ready &&
                 thread(owner).state != ThreadState::running);
            if (owner_blocked) {
                if (auto* callback_thread = select_ready(owner)) {
                    current_ = callback_thread;
                    begin_callback(*current_);
                }
            }
        }
        current_->state = ThreadState::running;
        coreinit_.set_thread_state(current_->address, abi::kThreadRunning);
        last_active_thread_ = current_->address;

        const uint64_t remaining = global_instruction_budget - executed;
        const uint64_t allowance = std::min(quantum, remaining);
        const uint64_t before = current_->cpu.instruction_count;
        slice_start_instruction_count_ = before;
        const uint64_t endpoint =
            before > std::numeric_limits<uint64_t>::max() - allowance
                ? std::numeric_limits<uint64_t>::max()
                : before + allowance;
        const auto profile_start = startup_trace::enabled()
            ? startup_trace::Clock::now() : startup_trace::Clock::time_point{};
        const uint32_t profile_pc = current_->cpu.pc;
        const uint64_t cost_t0 = framecost::on() ? framecost::now_ns() : 0;
        auto slice = executor_.run_slice(current_->cpu, endpoint,
                                         current_->address);
        if (cost_t0 != 0) {  // pmspike NWIIU_FRAME_COST: per-core / per-thread slice time
            framecost::add_slice(current_core_, current_->address,
                                 framecost::now_ns() - cost_t0);
        }
        if (startup_trace::enabled()) {
            static thread_local std::map<std::pair<uint32_t, uint32_t>, double> costs;
            static thread_local double last_report = 0;
            const double ms = std::chrono::duration<double, std::milli>(
                startup_trace::Clock::now() - profile_start).count();
            costs[{current_->address, profile_pc}] += ms;
            const double now = startup_trace::elapsed_ms();
            if (now - last_report >= 1000) {
                std::vector<std::pair<std::pair<uint32_t, uint32_t>, double>> ranked(costs.begin(), costs.end());
                std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
                std::fprintf(stderr, "STARTUP-SLICES t_ms=%.3f window_ms=%.3f", now, now - last_report);
                for (size_t i = 0; i < std::min<size_t>(8, ranked.size()); ++i) {
                    std::fprintf(stderr, " thread=%08X pc=%08X ms=%.3f", ranked[i].first.first, ranked[i].first.second, ranked[i].second);
                }
                std::fputc('\n', stderr);
                dump_threads(std::cerr);
                costs.clear(); last_report = now;
            }
        }
        const uint64_t delta = current_->cpu.instruction_count - before;
        executed += delta;
        coreinit_.advance_ticks(delta);

        if (sync_trace) {
            static uint32_t last_sync_method_sample =
                std::numeric_limits<uint32_t>::max();
            const uint32_t sync_vtable_entry =
                image_.memory.read32(0x10130744u, current_->cpu.pc);
            if (sync_vtable_entry != 0) {
                const uint32_t dispatch_object = image_.memory.read32(
                    sync_vtable_entry + 4, current_->cpu.pc);
                if (dispatch_object != 0) {
                    const uint32_t method = image_.memory.read32(
                        dispatch_object + 20, current_->cpu.pc);
                    if (method != 0 && method != last_sync_method_sample) {
                        std::fprintf(stderr,
                                     "CS_SYNC_METHOD_SAMPLE thread=%08X pc=%08X "
                                     "vtable=%08X dispatch=%08X "
                                     "method=%08X\n",
                                     current_->address, current_->cpu.pc,
                                     sync_vtable_entry, dispatch_object,
                                     method);
                        last_sync_method_sample = method;
                    }
                }
            }
            for (size_t index = 0; index < sync_watch_addresses.size();
                 ++index) {
                const uint32_t address = sync_watch_addresses[index];
                uint32_t value = 0;
                try {
                    value = sync_watch_widths[index] == 1
                                ? image_.memory.read8(address, current_->cpu.pc)
                                : image_.memory.read32(address,
                                                       current_->cpu.pc);
                } catch (const GuestFault&) {
                    continue;
                }
                if (value != previous_sync_values[index]) {
                    std::fprintf(stderr,
                                 "CS_SYNC_STATE thread=%08X pc=%08X "
                                 "address=%08X width=%u value=%08X\n",
                                 current_->address, current_->cpu.pc, address,
                                 sync_watch_widths[index], value);
                    previous_sync_values[index] = value;
                }
            }
        }

        if (slice.category == SliceCategory::terminal) {
            if (slice.terminal->category == StopCategory::guest_exit) {
                current_->state = ThreadState::moribund;
                coreinit_.set_thread_state(current_->address,
                                           abi::kThreadMoribund);
            }
            current_ = nullptr;
            slice.terminal->instruction_count = executed;
            return *slice.terminal;
        }
        if (current_->state == ThreadState::running) {
            enqueue(*current_);
        }
        // NWIIU_IDLE_SKIP=1 (default off). Guest worker threads that
        // poll a flag with OSYieldThread never block, so virtual time (one
        // tick per executed instruction) only advances by burning host CPU on
        // their spin loops while the game sleeps in GX2WaitForVsync / OSSleep.
        // When every runnable thread keeps ending tiny slices, nothing makes
        // progress: jump virtual time to the earliest sleeper instead.
        {
            static const bool idle_skip =
                NWII_CACHED_GETENV("NWIIU_IDLE_SKIP") != nullptr;
            if (idle_skip) {
                static uint32_t spin_streak = 0;
                if (slice.category == SliceCategory::reschedule && delta < 600) {
                    uint32_t live = 0;
                    for (const auto& t : threads_) {
                        if (t.state != ThreadState::waiting &&
                            t.state != ThreadState::moribund) {
                            ++live;
                        }
                    }
                    if (++spin_streak >= 4 * (live == 0 ? 1 : live)) {
                        spin_streak = 0;
                        Thread* earliest = nullptr;
                        for (auto& t : threads_) {
                            if (t.state == ThreadState::waiting && t.sleeping &&
                                (earliest == nullptr ||
                                 t.wake_tick < earliest->wake_tick)) {
                                earliest = &t;
                            }
                        }
                        const uint64_t now =
                            clock_tie_ != nullptr && clock_tie_->started()
                                ? clock_tie_->target_ticks()
                                : coreinit_.ticks();
                        uint64_t target = earliest != nullptr
                                              ? earliest->wake_tick
                                              : 0;
                        if (const auto alarm = coreinit_.next_alarm_tick();
                            alarm && (target == 0 || *alarm < target)) {
                            target = *alarm;  // NWIIU_ALARM_FIRE spin-waits
                        }
                        if (target > now) {
                            advance_idle_to(target);
                        }
                    }
                } else {
                    spin_streak = 0;
                }
            }
        }
        current_ = nullptr;
    }

    return scheduler_stop(StopCategory::instruction_budget,
                          "global instruction budget exhausted", executed);
}

uint32_t Machine::current_thread_address() const {
    if (current_ == nullptr) {
        throw std::logic_error("no current Cafe thread");
    }
    return current_->address;
}

uint32_t Machine::current_core_id() const {
    if (current_ == nullptr) {
        throw std::logic_error("no current Cafe thread");
    }
    return current_core_;
}

void Machine::pin_current_core() {
    if (current_ == nullptr) {
        throw std::logic_error("no current Cafe thread");
    }
    if ((current_->pinned_core < 3 &&
         current_->pinned_core != current_core_) ||
        (pinned_threads_[current_core_] != 0 &&
         pinned_threads_[current_core_] != current_->address)) {
        throw std::logic_error("Cafe core already pinned");
    }
    current_->pinned_core = static_cast<uint8_t>(current_core_);
    pinned_threads_[current_core_] = current_->address;
}

void Machine::unpin_current_core() {
    if (current_ == nullptr || current_->pinned_core != current_core_ ||
        pinned_threads_[current_core_] != current_->address) {
        throw std::logic_error("Cafe thread is not pinned to this core");
    }
    pinned_threads_[current_core_] = 0;
    current_->pinned_core = 0xFF;
}

int32_t Machine::current_thread_priority() const {
    if (current_ == nullptr) {
        throw std::logic_error("no current Cafe thread");
    }
    return current_->priority;
}

uint64_t Machine::current_time_ticks() const {
    // With wall-clock pacing, guest time is the shared Wii U timebase. The
    // host workers' instruction deltas measure aggregate CPU work across
    // cores, so using them as clock ticks would make OS time run faster when
    // several guest cores are busy at once.
    if (clock_tie_ != nullptr && clock_tie_->started()) {
        return clock_tie_->target_ticks();
    }
    if (current_ == nullptr) {
        return coreinit_.ticks();
    }
    return coreinit_.ticks() +
           (current_->cpu.instruction_count -
            slice_start_instruction_count_);
}

void Machine::clamp_clock_to_wall() {
    if (clock_tie_ == nullptr || !clock_tie_->started()) {
        return;
    }
    const uint64_t now = current_time_ticks();
    const uint64_t target = clock_tie_->clamp_forward(now);
    if (target > now) {
        coreinit_.advance_ticks(target - now);
    }
}

void Machine::advance_idle_to(uint64_t target) {
    const bool wall_clock = clock_tie_ != nullptr && clock_tie_->started();
    const uint64_t now =
        wall_clock ? clock_tie_->target_ticks() : coreinit_.ticks();
    if (target <= now) {
        return;
    }
    if (clock_tie_ != nullptr) {
        static const bool census_on =
            idlecensus::enabled(NWII_CACHED_GETENV("NWIIU_IDLE_WAIT_CENSUS"));
        const auto t0 = census_on ? std::chrono::steady_clock::now()
                                  : std::chrono::steady_clock::time_point{};
        const uint64_t want_us = (target - now) * 4 / (abi::kBusClockSpeed / 1'000'000);
        target = clock_tie_->idle_to(now, target);
        if (census_on) {
            static idlecensus::Census census;
            static auto last = std::chrono::steady_clock::now();
            const auto t1 = std::chrono::steady_clock::now();
            const uint64_t ns = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
            census.jump(ns);
            const Thread* earliest = nullptr;
            for (const auto& t : threads_) {
                if (t.state != ThreadState::waiting) continue;
                if (t.sleeping) {
                    if (earliest == nullptr || t.wake_tick < earliest->wake_tick) earliest = &t;
                } else {
                    census.add('b', t.address, t.wait_object, ns);
                }
            }
            if (earliest != nullptr) {
                census.add('s', earliest->address, earliest->cpu.lr, ns);
                // w:THREAD@BUCKET, bucket = log2 of the remaining guest sleep in us.
                uint32_t bucket = 0;
                while (bucket < 31 && (uint64_t{1} << (bucket + 1)) <= want_us) ++bucket;
                census.add('w', earliest->address, bucket, ns);
            }
            if (t1 - last >= std::chrono::seconds(2)) {
                // One name line per guest thread (OSSetThreadName pointer).
                static std::map<uint32_t, bool> named;
                for (const auto& t : threads_) {
                    if (named[t.address]) continue;
                    named[t.address] = true;
                    char name[48] = {};
                    try {
                        const uint32_t p = image_.memory.read32(
                            t.address + abi::kOsThreadNameOffset, 0);
                        for (uint32_t i = 0; p != 0 && i + 1 < sizeof name; ++i) {
                            const auto c = static_cast<char>(image_.memory.read8(p + i, 0));
                            if (c == '\0') break;
                            name[i] = (c >= 32 && c < 127) ? c : '?';
                        }
                    } catch (...) {
                    }
                    std::fprintf(stderr, "IDLE-WAIT-THREAD %08X prio=%d entry=%08X name=%s\n",
                                 t.address, t.priority,
                                 image_.memory.read32(t.address + abi::kOsThreadEntryOffset, 0),
                                 name[0] != '\0' ? name : "-");
                }
                std::fprintf(stderr, "%s\n", census.report(12).c_str());
                census.clear();
                last = t1;
            }
        }
        // Wall time is the guest clock while pacing is active. Sleeping until
        // the deadline advances it; adding the delta to instruction-count
        // ticks would reintroduce multicore time drift.
        if (wall_clock) {
            return;
        }
    }
    coreinit_.advance_ticks(target - now);
}

void Machine::block_current(uint32_t wait_object) {
    if (current_ == nullptr) {
        throw std::logic_error("no current Cafe thread");
    }
    block_thread(current_->address, wait_object);
}

void Machine::sleep_current_on(uint32_t wait_object, uint64_t delta_ticks) {
    if (current_ == nullptr) {
        throw std::logic_error("no current Cafe thread");
    }
    current_->state = ThreadState::waiting;
    current_->wait_object = wait_object;
    current_->sleeping = true;
    const uint64_t now = current_time_ticks();
    current_->wake_tick =
        delta_ticks > std::numeric_limits<uint64_t>::max() - now
            ? std::numeric_limits<uint64_t>::max()
            : now + delta_ticks;
    coreinit_.set_thread_state(current_->address, abi::kThreadWaiting);
    trace_movie_thread(*current_, "sleep-on");
}

bool Machine::is_waiting_on(uint32_t thread_address,
                            uint32_t wait_object) const {
    const auto found = std::find_if(
        threads_.begin(), threads_.end(),
        [thread_address](const Thread& candidate) {
            return candidate.address == thread_address;
        });
    return found != threads_.end() &&
           found->state == ThreadState::waiting &&
           found->wait_object == wait_object;
}

void Machine::exit_current(int32_t value) {
    if (current_ == nullptr) {
        throw std::logic_error("no current Cafe thread");
    }
    image_.memory.write32(
        current_->address + abi::kOsThreadExitValueOffset,
        static_cast<uint32_t>(value), current_->cpu.pc);
    if (NWII_CACHED_GETENV("NWIIU_THREAD_TRACE") != nullptr)
        std::fprintf(stderr, "THREAD-EXIT addr=%08X entry=%08X lr=%08X val=%d\n", current_->address,
                     image_.memory.read32(current_->address + abi::kOsThreadEntryOffset, current_->cpu.pc),
                     current_->cpu.lr, value);
    if (const char* tt = NWII_CACHED_GETENV("NWIIU_THREAD_TRACE"); tt != nullptr && tt[0] == 50)
        nwii_ring_dump_req.store(true);
    current_->state = ThreadState::moribund;
    coreinit_.set_thread_state(current_->address, abi::kThreadMoribund);
}

void Machine::block_thread(uint32_t thread_address, uint32_t wait_object) {
    auto& blocked = thread(thread_address);
    if (blocked.state == ThreadState::moribund) {
        throw std::invalid_argument("cannot block moribund Cafe thread");
    }
    blocked.state = ThreadState::waiting;
    blocked.wait_object = wait_object;
    coreinit_.set_thread_state(blocked.address, abi::kThreadWaiting);
    trace_movie_thread(blocked, "block");
}

void Machine::wake_thread(uint32_t thread_address) {
    auto& woken = thread(thread_address);
    if (woken.state != ThreadState::waiting) {
        throw std::invalid_argument("Cafe thread is not waiting");
    }
    const bool can_run_on_another_core =
        current_ != nullptr &&
        (woken.affinity &
         static_cast<uint8_t>(7u & ~(1u << current_core_id()))) != 0;
    enqueue(woken);
    if (can_run_on_another_core && cross_core_wake_ == 0) {
        cross_core_wake_ = thread_address;
    }
}

void Machine::wake_waiters(uint32_t wait_object) {
    for (auto& candidate : threads_) {
        if (candidate.state == ThreadState::waiting &&
            candidate.wait_object == wait_object) {
            enqueue(candidate);
        }
    }
}

void Machine::sleep_current(uint64_t delta_ticks) {
    if (current_ == nullptr) {
        throw std::logic_error("no current Cafe thread");
    }
    current_->state = ThreadState::waiting;
    current_->wait_object = 0;
    current_->sleeping = true;
    current_->wake_tick = current_time_ticks() + delta_ticks;
    coreinit_.set_thread_state(current_->address, abi::kThreadWaiting);
    trace_movie_thread(*current_, "sleep");
}

void Machine::fire_due_alarms() {
    if (!CafeCoreinit::alarm_fire_enabled() ||
        coreinit_.armed_alarm_count() == 0) {
        return;
    }
    const uint64_t now =
        clock_tie_ != nullptr && clock_tie_->started()
            ? clock_tie_->target_ticks()
            : coreinit_.ticks();
    for (const auto& due : coreinit_.take_due_alarms(now)) {
        // Cafe runs alarm callbacks in interrupt context; borrow a ready
        // thread like the other external callbacks (r3 = the alarm).
        queue_callback(due.callback, due.alarm, true);
    }
}

void Machine::wake_elapsed_sleepers() {
    const uint64_t now =
        clock_tie_ != nullptr && clock_tie_->started()
            ? clock_tie_->target_ticks()
            : coreinit_.ticks();
    for (auto& candidate : threads_) {
        if (candidate.state == ThreadState::waiting && candidate.sleeping &&
            candidate.wake_tick <= now) {
            enqueue(candidate);
        }
    }
}

bool Machine::wake_earliest_sleeper() {
    Thread* earliest = nullptr;
    for (auto& candidate : threads_) {
        if (candidate.state == ThreadState::waiting && candidate.sleeping &&
            (earliest == nullptr ||
             candidate.wake_tick < earliest->wake_tick)) {
            earliest = &candidate;
        }
    }
    if (earliest == nullptr) {
        return false;
    }
    advance_idle_to(earliest->wake_tick);
    enqueue(*earliest);
    return true;
}
} // namespace nwii::runtime

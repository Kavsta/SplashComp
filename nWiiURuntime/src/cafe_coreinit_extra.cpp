// tphd-hle: coreinit imports Twilight Princess HD needs that Paper Mario and
// Wind Waker HD never used: semaphores, condition variables, thread sleep
// queues, thread suspend/priority/cancel/detach, locked cache, calendar
// time, and small system queries. Everything here only adds handlers for
// symbols the other titles do not import, so their behaviour is unchanged.
#include "runtime/cafe_coreinit.h"
#include "runtime/cafe_runtime.h"
#include "runtime/machine.h"

#include <algorithm>
#include <limits>

namespace nwii::runtime {
namespace {
constexpr uint32_t kOsSemaphoreSize = 0x1C;
constexpr uint32_t kOsSemaphoreTag = 0x73456D41;  // 'sEmA'
constexpr uint32_t kSemaphoreNameOffset = 0x04;
constexpr uint32_t kSemaphoreCountOffset = 0x08;
constexpr uint32_t kSemaphoreQueueOffset = 0x0C;
constexpr uint32_t kOsCondSize = 0x1C;
constexpr uint32_t kOsCondTag = 0x634E6456;  // 'cNdV'
constexpr uint32_t kCondNameOffset = 0x04;
constexpr uint32_t kCondQueueOffset = 0x0C;
constexpr uint32_t kAlarmNameOffset = 0x04;
constexpr uint32_t kLockedCacheSize = 0x4000;
constexpr uint32_t kThreadAttrDetached = 0x8;
// Cafe timer clock = bus clock / 4; OSTime counts from 2000-01-01.
constexpr uint64_t kTicksPerSecond = abi::kBusClockSpeed / 4;
// Retail console type reported by OSGetConsoleType (unverified constant; the
// title only needs a stable non-zero retail-looking value).
constexpr uint32_t kConsoleTypeRetail = 0x03000050;

int64_t floor_div(int64_t a, int64_t b) {
    int64_t q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) {
        --q;
    }
    return q;
}

// Howard Hinnant's days -> civil date (proleptic Gregorian), days since
// 1970-01-01.
void civil_from_days(int64_t z, int32_t& year, int32_t& month,
                     int32_t& day) {
    z += 719468;
    const int64_t era = floor_div(z, 146097);
    const int64_t doe = z - era * 146097;
    const int64_t yoe =
        (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153;
    day = static_cast<int32_t>(doy - (153 * mp + 2) / 5 + 1);
    month = static_cast<int32_t>(mp < 10 ? mp + 3 : mp - 9);
    if (month <= 2) {
        ++y;
    }
    year = static_cast<int32_t>(y);
}

bool is_leap(int32_t year) {
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}
} // namespace

bool CafeCoreinit::post_message(uint32_t queue, uint32_t message,
                                uint32_t pc) {
    CPUContext cpu;
    cpu.pc = pc;
    cpu.lr = pc;
    cpu.gpr[3] = queue;
    cpu.gpr[4] = message;
    cpu.gpr[5] = 0;  // non-blocking, FIFO
    send_message(cpu);
    return cpu.gpr[3] != 0;
}

void CafeCoreinit::init_message_queue(uint32_t queue, uint32_t buffer,
                                      uint32_t count, uint32_t name,
                                      uint32_t pc) {
    validate_range(queue, abi::kOsMessageQueueSize, pc, MemoryAccess::write);
    abi::write_u32(memory_, queue, abi::kMessageQueueTagOffset,
                   abi::kOsMessageQueueTag, pc);
    abi::write_u32(memory_, queue, abi::kMessageQueueNameOffset, name, pc);
    for (const uint32_t offset : {abi::kMessageQueueSendQueueOffset,
                                  abi::kMessageQueueRecvQueueOffset}) {
        abi::write_u32(memory_, queue, offset + abi::kThreadQueueHeadOffset,
                       0, pc);
        abi::write_u32(memory_, queue, offset + abi::kThreadQueueTailOffset,
                       0, pc);
        abi::write_u32(memory_, queue, offset + abi::kThreadQueueParentOffset,
                       queue, pc);
    }
    abi::write_u32(memory_, queue, abi::kMessageQueueMessagesOffset, buffer,
                   pc);
    abi::write_u32(memory_, queue, abi::kMessageQueueSizeOffset, count, pc);
    abi::write_u32(memory_, queue, abi::kMessageQueueFirstOffset, 0, pc);
    abi::write_u32(memory_, queue, abi::kMessageQueueUsedOffset, 0, pc);
    message_queues_.insert_or_assign(queue, MessageQueueState{});
}

HleAction CafeCoreinit::wait_semaphore(CPUContext& cpu) {
    const uint32_t address = cpu.gpr[3];
    validate_range(address, kOsSemaphoreSize, cpu.pc, MemoryAccess::write);
    const auto found = semaphores_.find(address);
    if (found == semaphores_.end() ||
        abi::read_u32(memory_, address, 0, cpu.pc) != kOsSemaphoreTag) {
        fault("invalid semaphore", address, kOsSemaphoreSize, cpu.pc);
    }
    if (machine_ == nullptr) {
        fault("semaphore requires Cafe scheduler", address, kOsSemaphoreSize,
              cpu.pc);
    }
    const int32_t count = static_cast<int32_t>(
        abi::read_u32(memory_, address, kSemaphoreCountOffset, cpu.pc));
    const uint32_t current = machine_->current_thread_address();
    auto& waiters = found->second.waiters;
    if (count > 0) {
        std::erase_if(waiters, [current](const MutexWaiter& waiter) {
            return waiter.thread == current;
        });
        abi::write_u32(memory_, address, kSemaphoreCountOffset,
                       static_cast<uint32_t>(count - 1), cpu.pc);
        cpu.gpr[3] = static_cast<uint32_t>(count);  // previous count
        return HleAction::return_to_lr;
    }
    if (std::none_of(waiters.begin(), waiters.end(),
                     [current](const MutexWaiter& waiter) {
                         return waiter.thread == current;
                     })) {
        waiters.push_back(
            {current, machine_->current_thread_priority(), wait_sequence_++});
    }
    machine_->block_current(address);
    return HleAction::reschedule;  // the wait re-executes after a signal
}

HleAction CafeCoreinit::signal_semaphore(CPUContext& cpu) {
    const uint32_t address = cpu.gpr[3];
    validate_range(address, kOsSemaphoreSize, cpu.pc, MemoryAccess::write);
    const auto found = semaphores_.find(address);
    if (found == semaphores_.end() ||
        abi::read_u32(memory_, address, 0, cpu.pc) != kOsSemaphoreTag) {
        fault("invalid semaphore", address, kOsSemaphoreSize, cpu.pc);
    }
    if (machine_ == nullptr) {
        fault("semaphore requires Cafe scheduler", address, kOsSemaphoreSize,
              cpu.pc);
    }
    const uint32_t previous =
        abi::read_u32(memory_, address, kSemaphoreCountOffset, cpu.pc);
    abi::write_u32(memory_, address, kSemaphoreCountOffset, previous + 1,
                   cpu.pc);
    cpu.gpr[3] = previous;
    auto waiters = std::move(found->second.waiters);
    found->second.waiters.clear();
    for (const auto& waiter : waiters) {
        if (machine_->is_waiting_on(waiter.thread, address)) {
            machine_->wake_thread(waiter.thread);
        }
    }
    if (!waiters.empty()) {
        cpu.pc = cpu.lr;
        return HleAction::reschedule;
    }
    return HleAction::return_to_lr;
}

HleAction CafeCoreinit::wait_cond(CPUContext& cpu) {
    const uint32_t cond_address = cpu.gpr[3];
    const uint32_t mutex_address = cpu.gpr[4];
    validate_range(cond_address, kOsCondSize, cpu.pc, MemoryAccess::write);
    const auto found = conds_.find(cond_address);
    if (found == conds_.end() ||
        abi::read_u32(memory_, cond_address, 0, cpu.pc) != kOsCondTag) {
        fault("invalid condition variable", cond_address, kOsCondSize,
              cpu.pc);
    }
    if (machine_ == nullptr) {
        fault("condition variable requires Cafe scheduler", cond_address,
              kOsCondSize, cpu.pc);
    }
    auto& cond = found->second;
    const uint32_t current = machine_->current_thread_address();
    const auto relock = cond.relock.find(current);
    if (relock == cond.relock.end()) {
        // Phase 1: release the mutex completely, then sleep on the cond.
        auto& state = mutex(mutex_address, cpu.pc);
        if (state.owner != current) {
            fault("OSWaitCond without owning the mutex", mutex_address,
                  abi::kOsMutexSize, cpu.pc);
        }
        const uint32_t recursion = state.recursion;
        state.recursion = 1;
        unlock_mutex(mutex_address, cpu);
        cond.relock.emplace(current,
                            CondRelock{mutex_address, recursion, false});
        cond.waiters.push_back(
            {current, machine_->current_thread_priority(), wait_sequence_++});
        machine_->block_current(cond_address);
        return HleAction::reschedule;
    }
    if (!relock->second.signaled) {
        machine_->block_current(cond_address);  // spurious wake: keep waiting
        return HleAction::reschedule;
    }
    // Phase 2: signalled; take the mutex back with its old recursion count.
    const CondRelock saved = relock->second;
    if (lock_mutex(saved.mutex, cpu) == HleAction::reschedule) {
        return HleAction::reschedule;  // blocked on the mutex; retry later
    }
    auto& state = mutex(saved.mutex, cpu.pc);
    state.recursion = saved.recursion;
    mirror_mutex(saved.mutex, state, cpu.pc);
    cond.relock.erase(current);
    return HleAction::return_to_lr;
}

HleAction CafeCoreinit::signal_cond(CPUContext& cpu) {
    const uint32_t address = cpu.gpr[3];
    validate_range(address, kOsCondSize, cpu.pc, MemoryAccess::write);
    const auto found = conds_.find(address);
    if (found == conds_.end() ||
        abi::read_u32(memory_, address, 0, cpu.pc) != kOsCondTag) {
        fault("invalid condition variable", address, kOsCondSize, cpu.pc);
    }
    if (machine_ == nullptr) {
        fault("condition variable requires Cafe scheduler", address,
              kOsCondSize, cpu.pc);
    }
    auto& cond = found->second;
    auto waiters = std::move(cond.waiters);
    cond.waiters.clear();
    // OSSignalCond wakes every waiter (Cafe has no signal-one).
    for (const auto& waiter : waiters) {
        const auto relock = cond.relock.find(waiter.thread);
        if (relock != cond.relock.end()) {
            relock->second.signaled = true;
        }
        if (machine_->is_waiting_on(waiter.thread, address)) {
            machine_->wake_thread(waiter.thread);
        }
    }
    if (!waiters.empty()) {
        cpu.pc = cpu.lr;
        return HleAction::reschedule;
    }
    return HleAction::return_to_lr;
}

HleAction CafeCoreinit::sleep_thread(CPUContext& cpu) {
    const uint32_t queue = cpu.gpr[3];
    if (machine_ == nullptr) {
        fault("thread sleep requires Cafe scheduler", queue, 4, cpu.pc);
    }
    validate_range(queue, abi::kOsThreadQueueSize, cpu.pc,
                   MemoryAccess::read);
    auto& state = sleep_queues_[queue];
    const uint32_t current = machine_->current_thread_address();
    const auto woken =
        std::find(state.woken.begin(), state.woken.end(), current);
    if (woken != state.woken.end()) {
        state.woken.erase(woken);
        return HleAction::return_to_lr;
    }
    if (std::find(state.sleepers.begin(), state.sleepers.end(), current) ==
        state.sleepers.end()) {
        state.sleepers.push_back(current);
    }
    machine_->block_current(queue);
    return HleAction::reschedule;
}

HleAction CafeCoreinit::wakeup_thread(CPUContext& cpu) {
    const uint32_t queue = cpu.gpr[3];
    if (machine_ == nullptr) {
        fault("thread wakeup requires Cafe scheduler", queue, 4, cpu.pc);
    }
    const auto found = sleep_queues_.find(queue);
    if (found == sleep_queues_.end() || found->second.sleepers.empty()) {
        return HleAction::return_to_lr;
    }
    auto sleepers = std::move(found->second.sleepers);
    found->second.sleepers.clear();
    for (const uint32_t thread : sleepers) {
        if (machine_->is_waiting_on(thread, queue)) {
            found->second.woken.push_back(thread);
            machine_->wake_thread(thread);
        }
    }
    cpu.pc = cpu.lr;
    return HleAction::reschedule;
}

void CafeCoreinit::register_extra_handlers(CafeRuntime& runtime) {
    // ---- semaphores (OSSemaphore: tag, name, count, thread queue) ----
    const auto init_semaphore = [this](CPUContext& cpu, uint32_t name) {
        const uint32_t address = cpu.gpr[3];
        validate_range(address, kOsSemaphoreSize, cpu.pc,
                       MemoryAccess::write);
        for (uint32_t offset = 0; offset < kOsSemaphoreSize; offset += 4) {
            abi::write_u32(memory_, address, offset, 0, cpu.pc);
        }
        abi::write_u32(memory_, address, 0, kOsSemaphoreTag, cpu.pc);
        abi::write_u32(memory_, address, kSemaphoreNameOffset, name, cpu.pc);
        abi::write_u32(memory_, address, kSemaphoreCountOffset, cpu.gpr[4],
                       cpu.pc);
        abi::write_u32(memory_, address,
                       kSemaphoreQueueOffset + abi::kThreadQueueParentOffset,
                       address, cpu.pc);
        semaphores_.insert_or_assign(address, SemaphoreState{});
    };
    runtime.register_handler(
        "coreinit", "OSInitSemaphore",
        [init_semaphore](CPUContext& cpu, GuestMemory&) {
            init_semaphore(cpu, 0);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSWaitSemaphore",
        [this](CPUContext& cpu, GuestMemory&) { return wait_semaphore(cpu); });
    runtime.register_handler(
        "coreinit", "OSSignalSemaphore",
        [this](CPUContext& cpu, GuestMemory&) {
            return signal_semaphore(cpu);
        });

    // ---- condition variables (OSCond: tag, name, pad, thread queue) ----
    runtime.register_handler(
        "coreinit", "OSInitCond", [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t address = cpu.gpr[3];
            validate_range(address, kOsCondSize, cpu.pc, MemoryAccess::write);
            for (uint32_t offset = 0; offset < kOsCondSize; offset += 4) {
                abi::write_u32(memory_, address, offset, 0, cpu.pc);
            }
            abi::write_u32(memory_, address, 0, kOsCondTag, cpu.pc);
            abi::write_u32(memory_, address, kCondNameOffset, 0, cpu.pc);
            abi::write_u32(memory_, address,
                           kCondQueueOffset + abi::kThreadQueueParentOffset,
                           address, cpu.pc);
            conds_.insert_or_assign(address, CondState{});
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSWaitCond",
        [this](CPUContext& cpu, GuestMemory&) { return wait_cond(cpu); });
    runtime.register_handler(
        "coreinit", "OSSignalCond",
        [this](CPUContext& cpu, GuestMemory&) { return signal_cond(cpu); });

    // ---- thread sleep queues ----
    runtime.register_handler(
        "coreinit", "OSSleepThread",
        [this](CPUContext& cpu, GuestMemory&) { return sleep_thread(cpu); });
    runtime.register_handler(
        "coreinit", "OSWakeupThread",
        [this](CPUContext& cpu, GuestMemory&) { return wakeup_thread(cpu); });

    // ---- thread control ----
    // OSSuspendThread: returns the previous suspend count. A ready/running
    // thread leaves dispatch (suspending the current thread yields at once);
    // a thread that is blocked keeps waiting and only the count is raised.
    runtime.register_handler(
        "coreinit", "OSSuspendThread",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t thread = cpu.gpr[3];
            validate_range(thread, abi::kOsThreadSize, cpu.pc,
                           MemoryAccess::write);
            if (machine_ == nullptr || !machine_->has_thread(thread)) {
                fault("unknown Cafe thread", thread, abi::kOsThreadSize,
                      cpu.pc);
            }
            const uint32_t old = abi::read_u32(
                memory_, thread, abi::kOsThreadSuspendOffset, cpu.pc);
            abi::write_u32(memory_, thread, abi::kOsThreadSuspendOffset,
                           old + 1, cpu.pc);
            cpu.gpr[3] = old;
            if (old == 0 && machine_->suspend_thread(thread)) {
                if (thread == machine_->current_thread_address()) {
                    cpu.pc = cpu.lr;
                    return HleAction::reschedule;
                }
            }
            return HleAction::return_to_lr;
        });
    // OSContinueThread: drop every suspension at once.
    runtime.register_handler(
        "coreinit", "OSContinueThread",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t thread = cpu.gpr[3];
            validate_range(thread, abi::kOsThreadSize, cpu.pc,
                           MemoryAccess::write);
            if (machine_ == nullptr || !machine_->has_thread(thread)) {
                fault("unknown Cafe thread", thread, abi::kOsThreadSize,
                      cpu.pc);
            }
            const uint32_t old = abi::read_u32(
                memory_, thread, abi::kOsThreadSuspendOffset, cpu.pc);
            abi::write_u32(memory_, thread, abi::kOsThreadSuspendOffset, 0,
                           cpu.pc);
            if (old != 0) {
                machine_->resume_thread(thread);
                cpu.pc = cpu.lr;
                return HleAction::reschedule;
            }
            return HleAction::return_to_lr;
        });
    // OSSetThreadPriority(thread, 0..31): TRUE, or FALSE when out of range.
    runtime.register_handler(
        "coreinit", "OSSetThreadPriority",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t thread = cpu.gpr[3];
            const int32_t priority = static_cast<int32_t>(cpu.gpr[4]);
            validate_range(thread, abi::kOsThreadSize, cpu.pc,
                           MemoryAccess::write);
            if (machine_ == nullptr || !machine_->has_thread(thread)) {
                fault("unknown Cafe thread", thread, abi::kOsThreadSize,
                      cpu.pc);
            }
            if (priority < 0 || priority > 31) {
                cpu.gpr[3] = 0;
                return HleAction::return_to_lr;
            }
            // base priority carries 32 per thread type (see OSGetThreadPriority)
            const uint32_t type = abi::read_u32(
                memory_, thread, abi::kOsThreadTypeOffset, cpu.pc);
            const uint32_t stored =
                static_cast<uint32_t>(priority) + 32u * std::min(type, 2u);
            abi::write_u32(memory_, thread, abi::kOsThreadBasePriorityOffset,
                           stored, cpu.pc);
            abi::write_u32(memory_, thread, abi::kOsThreadPriorityOffset,
                           stored, cpu.pc);
            machine_->set_thread_priority(thread, priority);
            cpu.gpr[3] = 1;
            cpu.pc = cpu.lr;
            return HleAction::reschedule;  // a higher priority may now run
        });
    // OSDetachThread: set the detached attribute bit.
    runtime.register_handler(
        "coreinit", "OSDetachThread", [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t thread = cpu.gpr[3];
            validate_range(thread, abi::kOsThreadSize, cpu.pc,
                           MemoryAccess::write);
            const uint8_t attr =
                abi::read_u8(memory_, thread, abi::kOsThreadAttrOffset,
                             cpu.pc);
            abi::write_u8(memory_, thread, abi::kOsThreadAttrOffset,
                          static_cast<uint8_t>(attr | kThreadAttrDetached),
                          cpu.pc);
            return HleAction::return_to_lr;
        });
    // OSCancelThread: this runtime has no cancellation points, so the
    // request ends the thread now (exit value -1); cancelling the calling
    // thread is an exit.
    runtime.register_handler(
        "coreinit", "OSCancelThread", [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t thread = cpu.gpr[3];
            if (machine_ == nullptr || !machine_->has_thread(thread)) {
                fault("unknown Cafe thread", thread, abi::kOsThreadSize,
                      cpu.pc);
            }
            if (thread == machine_->current_thread_address()) {
                if (!machine_->return_from_callback()) {
                    machine_->exit_current(-1);
                }
                return HleAction::reschedule;
            }
            abi::write_u32(memory_, thread, abi::kOsThreadExitValueOffset,
                           0xFFFFFFFFu, cpu.pc);
            machine_->terminate_thread(thread);
            return HleAction::return_to_lr;
        });
    // OSCheckActiveThreads: number of threads that have not exited.
    runtime.register_handler(
        "coreinit", "OSCheckActiveThreads",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = machine_ != nullptr ? machine_->active_thread_count()
                                             : 0;
            return HleAction::return_to_lr;
        });
    // The OSContext of the running thread is the head of its OSThread.
    runtime.register_handler(
        "coreinit", "OSGetCurrentContext",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = machine_ != nullptr ? machine_->current_thread_address()
                                             : abi::kMainThread;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSGetStackPointer", [](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = cpu.gpr[1];
            return HleAction::return_to_lr;
        });

    // ---- queues / alarms with a name ----
    runtime.register_handler(
        "coreinit", "OSInitMessageQueueEx",
        [this](CPUContext& cpu, GuestMemory&) {
            init_message_queue(cpu.gpr[3], cpu.gpr[4], cpu.gpr[5], cpu.gpr[6],
                               cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSCreateAlarmEx", [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t alarm = cpu.gpr[3];
            validate_range(alarm, abi::kOsAlarmSize, cpu.pc,
                           MemoryAccess::write);
            for (uint32_t offset = 0; offset < abi::kOsAlarmSize;
                 offset += 4) {
                abi::write_u32(memory_, alarm, offset, 0, cpu.pc);
            }
            abi::write_u32(memory_, alarm, abi::kAlarmTagOffset,
                           abi::kOsAlarmTag, cpu.pc);
            abi::write_u32(memory_, alarm, kAlarmNameOffset, cpu.gpr[4],
                           cpu.pc);
            abi::write_u32(memory_, alarm,
                           abi::kAlarmThreadQueueOffset +
                               abi::kThreadQueueParentOffset,
                           alarm, cpu.pc);
            return HleAction::return_to_lr;
        });

    // ---- locked cache ----
    // The 16 KB locked cache is modelled as one block of plain MEM2: DMA
    // enable/disable are no-ops (copies are ordinary memory), LCAlloc hands
    // out the single block, LCDealloc returns it.
    runtime.register_handler(
        "coreinit", "LCAlloc", [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t size = cpu.gpr[3];
            if (size == 0 || size > kLockedCacheSize || locked_cache_ != 0) {
                cpu.gpr[3] = 0;
                return HleAction::return_to_lr;
            }
            locked_cache_ = allocate_expanded(abi::kMem2Heap,
                                              kLockedCacheSize, 32, cpu.pc);
            cpu.gpr[3] = locked_cache_;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "LCDealloc", [this](CPUContext& cpu, GuestMemory&) {
            if (locked_cache_ != 0) {
                free_expanded(abi::kMem2Heap, locked_cache_, cpu.pc);
                locked_cache_ = 0;
            }
            return HleAction::return_to_lr;
        });
    for (const char* symbol : {"LCEnableDMA", "LCDisableDMA"}) {
        runtime.register_handler(
            "coreinit", symbol, [](CPUContext&, GuestMemory&) {
                return HleAction::return_to_lr;
            });
    }

    // ---- system queries ----
    runtime.register_handler(
        "coreinit", "OSGetConsoleType", [](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = kConsoleTypeRetail;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSGetShutdownReason",
        [](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = 0;  // no shutdown requested
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSIsHomeButtonMenuEnabled",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = home_button_menu_enabled_ ? 1 : 0;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "__PPCHalt", [this](CPUContext& cpu, GuestMemory&) {
            fault("title called __PPCHalt", cpu.lr, 4, cpu.pc);
            return HleAction::return_to_lr;
        });

    // OSTicksToCalendarTime(OSTime ticks in r3:r4, OSCalendarTime* in r5):
    // ten int32 fields: sec min hour mday mon year wday yday msec usec.
    runtime.register_handler(
        "coreinit", "OSTicksToCalendarTime",
        [this](CPUContext& cpu, GuestMemory&) {
            const int64_t ticks = static_cast<int64_t>(
                (uint64_t{cpu.gpr[3]} << 32) | cpu.gpr[4]);
            const uint32_t out = cpu.gpr[5];
            validate_range(out, 0x28, cpu.pc, MemoryAccess::write);
            const int64_t tps = static_cast<int64_t>(kTicksPerSecond);
            const int64_t seconds = floor_div(ticks, tps);
            const int64_t rem = ticks - seconds * tps;
            const int64_t days = floor_div(seconds, 86400);
            const int64_t day_seconds = seconds - days * 86400;
            // 2000-01-01 is 10957 days after the Unix epoch.
            int32_t year{}, month{}, mday{};
            civil_from_days(days + 10957, year, month, mday);
            static constexpr std::array<int32_t, 12> cumulative{
                0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
            int32_t yday = cumulative[static_cast<size_t>(month - 1)] +
                           mday - 1;
            if (month > 2 && is_leap(year)) {
                ++yday;
            }
            const int32_t wday = static_cast<int32_t>(
                ((days % 7) + 7 + 6) % 7);  // 2000-01-01 was a Saturday
            const std::array<int32_t, 10> fields{
                static_cast<int32_t>(day_seconds % 60),
                static_cast<int32_t>((day_seconds / 60) % 60),
                static_cast<int32_t>(day_seconds / 3600),
                mday,
                month - 1,
                year,
                wday,
                yday,
                static_cast<int32_t>(rem * 1000 / tps),
                static_cast<int32_t>((rem * 1000000 / tps) % 1000)};
            for (uint32_t index = 0; index < fields.size(); ++index) {
                abi::write_u32(memory_, out, index * 4,
                               static_cast<uint32_t>(fields[index]), cpu.pc);
            }
            return HleAction::return_to_lr;
        });
}
} // namespace nwii::runtime

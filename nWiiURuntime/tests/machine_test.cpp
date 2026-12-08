// pmharden: these tests use assert(); keep it live in Release (-DNDEBUG) builds.
#undef NDEBUG
#include "runtime/cafe_abi.h"
#include "runtime/machine.h"
#include "test_support.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <thread>
#include <type_traits>
#include <vector>

namespace {
using nwii::runtime::CPUContext;
using nwii::runtime::ExecutionImage;
using nwii::runtime::GuestMemory;
using nwii::runtime::HleAction;
using nwii::runtime::Machine;
using nwii::runtime::StopCategory;
namespace abi = nwii::runtime::abi;

static_assert(!std::is_copy_constructible_v<Machine>);
static_assert(!std::is_move_constructible_v<Machine>);
static_assert(!std::is_copy_assignable_v<Machine>);
static_assert(!std::is_move_assignable_v<Machine>);

constexpr uint32_t kCodeA = 0x02000000;
constexpr uint32_t kCodeB = 0x02000100;
constexpr uint32_t kReturnA = 0x02000200;
constexpr uint32_t kReturnB = 0x02000300;
constexpr uint32_t kLock = 0xC0002000;
constexpr uint32_t kUnlock = 0xC0002004;
constexpr uint32_t kTryLock = 0xC0002008;
constexpr uint32_t kSleep = 0xC000200C;
constexpr uint32_t kQueueInit = 0xC0002010;
constexpr uint32_t kQueueSend = 0xC0002014;
constexpr uint32_t kQueueReceive = 0xC0002018;
constexpr uint32_t kMutex = 0x10000000;
constexpr uint32_t kAudioRegister = 0xC0002020;
constexpr uint32_t kCallbackExit = 0xC0002024;
constexpr uint32_t kCallback = 0x02000400;
constexpr uint32_t kCallbackMarker = 0x10001000;
constexpr uint32_t kWaitForVsync = 0xC0002028;
constexpr uint32_t kHleContention = 0xC0002030;

void map_words(ExecutionImage& image, uint32_t address,
               std::array<uint32_t, 8> words) {
    std::array<uint8_t, 32> bytes{};
    for (size_t index = 0; index < words.size(); ++index) {
        bytes[index * 4] = static_cast<uint8_t>(words[index] >> 24);
        bytes[index * 4 + 1] = static_cast<uint8_t>(words[index] >> 16);
        bytes[index * 4 + 2] = static_cast<uint8_t>(words[index] >> 8);
        bytes[index * 4 + 3] = static_cast<uint8_t>(words[index]);
    }
    image.memory.map(address, static_cast<uint32_t>(bytes.size()),
                     {true, false, true}, bytes);
}

ExecutionImage make_image() {
    ExecutionImage image;
    image.stack_base = 0x4FF00000;
    image.stack_top = 0x50000000;
    constexpr std::array<uint32_t, 8> increments{
        0x38630001, 0x38630001, 0x38630001, 0x38630001,
        0x38630001, 0x38630001, 0x38630001, 0x38630001,
    };
    map_words(image, kCodeA, increments);
    map_words(image, kCodeB, increments);
    constexpr std::array<uint32_t, 8> nops{
        0x60000000, 0x60000000, 0x60000000, 0x60000000,
        0x60000000, 0x60000000, 0x60000000, 0x60000000,
    };
    map_words(image, kReturnA, nops);
    map_words(image, kReturnB, nops);
    return image;
}

void test_quantum_global_budget_ticks_and_fifo() {
    auto image = make_image();
    Machine machine(image);
    machine.main_context().pc = kCodeA;
    CPUContext second;
    second.pc = kCodeB;
    const uint32_t second_thread = machine.add_thread(second, 16);

    const auto stop = machine.run(4, 1);
    test::require(stop.category == StopCategory::instruction_budget &&
                      stop.reason == "global instruction budget exhausted" &&
                      stop.instruction_count == 4,
                  "global instruction budget is separate from slices");
    test::require(machine.main_context().gpr[3] == 2 &&
                      machine.context(second_thread).gpr[3] == 2,
                  "equal-priority contexts use stable FIFO quanta");
    test::require(stop.pc == machine.context(second_thread).pc,
                  "scheduler stop reports the last active thread");
    test::require(machine.coreinit().ticks() == 4,
                  "Cafe ticks advance by executed instruction deltas");
}

// The save root the game boots with is exported for the tiered prewarm (`auto` resume room).
void test_save_root_exported_for_prewarm() {
    test::TempDir tmp;
    unsetenv("NWIIU_SAVE_ROOT");
    {
        auto image = make_image();
        Machine none(image);
        test::require(std::getenv("NWIIU_SAVE_ROOT") == nullptr, "no save root: nothing exported");
    }
    auto image = make_image();
    Machine machine(image, tmp.path(), tmp.path() / "saves", std::nullopt);
    const char* v = std::getenv("NWIIU_SAVE_ROOT");
    test::require(v != nullptr && std::filesystem::path(v) == std::filesystem::weakly_canonical(tmp.path() / "saves"),
                  "save root exported as NWIIU_SAVE_ROOT");
    unsetenv("NWIIU_SAVE_ROOT");
}

void test_host_sleep_allows_another_core_to_enter_hle() {
    setenv("NWIIU_HOST_THREADS", "3", 1);
    auto image = make_image();
    image.imports.emplace(kSleep, nwii::runtime::ImportTarget{"test", "HostSleep"});
    image.imports.emplace(kTryLock, nwii::runtime::ImportTarget{"test", "OtherCore"});
    Machine machine(image);
    machine.main_context().pc = kSleep;
    machine.set_thread_affinity(machine.main_thread_address(), 1);
    CPUContext second;
    second.pc = kTryLock;
    const uint32_t worker = machine.add_thread(second, 16);
    machine.set_thread_affinity(worker, 4);
    machine.block_thread(worker, kMutex);
    std::atomic<bool> sleeping{}, progressed{};
    machine.executor().register_hle(kSleep, [&](CPUContext&, GuestMemory&) {
        sleeping = true;
        machine.wake_thread(worker);
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(100);
        machine.sleep_host_until(std::chrono::duration_cast<std::chrono::nanoseconds>(
            deadline.time_since_epoch()).count());
        sleeping = false;
        return HleAction::exit;
    });
    machine.executor().register_hle(kTryLock, [&](CPUContext&, GuestMemory&) {
        progressed = sleeping.load();
        machine.block_current(kMutex);
        return HleAction::reschedule;
    });
    const auto stop = machine.run(100, 10);
    test::require(stop.category == StopCategory::guest_exit && progressed,
                  "a pacing sleep releases the HLE gate for another Cafe core");
}

void test_host_hle_contention_preserves_progress(bool park) {
    setenv("NWIIU_HOST_THREADS", "3", 1);
    if (park) {
        setenv("NWIIU_HLE_PARK", "1", 1);
    } else {
        unsetenv("NWIIU_HLE_PARK");
    }
    auto image = make_image();
    image.imports.emplace(
        kHleContention,
        nwii::runtime::ImportTarget{"test", "HLEContention"});
    Machine machine(image);
    machine.main_context().pc = kHleContention;
    machine.main_context().gpr[3] = 1;
    machine.set_thread_affinity(machine.main_thread_address(), 2);

    constexpr uint32_t kCoreCount = 3;
    constexpr uint32_t kCallsPerCore = 32;
    std::array<std::atomic<uint32_t>, kCoreCount> calls{};
    std::atomic<uint32_t> in_flight{};
    std::atomic<bool> overlap{};
    std::atomic<bool> invalid_context{};
    constexpr std::array<uint32_t, 2> cores{0, 2};
    constexpr std::array<uint32_t, 2> threads{
        abi::kDefaultThreadCore0, abi::kDefaultThreadCore2};
    for (size_t index = 0; index < cores.size(); ++index) {
        const uint32_t core = cores[index];
        const uint32_t thread = threads[index];
        auto& context = machine.context(thread);
        context.pc = kHleContention;
        context.gpr[3] = core;
        machine.resume_thread(thread);
    }
    machine.executor().register_hle(
        kHleContention,
        [&](CPUContext& context, GuestMemory&) {
            const uint32_t core = context.gpr[3];
            if (core >= kCoreCount) {
                invalid_context = true;
                return nwii::runtime::HleAction::exit;
            }
            if (in_flight.fetch_add(1, std::memory_order_acq_rel) != 0) {
                overlap = true;
            }
            // Hold the HLE gate long enough to make all three host cores
            // contend on the same lock, then block each guest thread after
            // its fixed share of work so the scheduler can finish cleanly.
            std::this_thread::sleep_for(std::chrono::microseconds(250));
            const uint32_t completed = ++calls[core];
            in_flight.fetch_sub(1, std::memory_order_release);
            if (completed == kCallsPerCore) {
                machine.block_current(kMutex + core * 4);
            }
            return nwii::runtime::HleAction::reschedule;
        });

    const auto stop = machine.run(100000, 64);
    test::require(stop.category == StopCategory::deadlock &&
                      !invalid_context.load(),
                  "three contending Cafe cores finish by blocking cleanly");
    test::require(!overlap.load() && in_flight.load() == 0,
                  "HLE lock keeps shared runtime state exclusive");
    for (const auto& count : calls) {
        test::require(count.load() == kCallsPerCore,
                  "contended HLE wait lets every Cafe core make progress");
    }
}

void test_priority_selection() {
    {
        auto image = make_image();
        Machine machine(image);
        machine.main_context().pc = kCodeA;
        CPUContext higher_priority;
        higher_priority.pc = kCodeB;
        const uint32_t higher = machine.add_thread(higher_priority, 4);
        machine.set_thread_affinity(machine.main_thread_address(), 1);
        machine.set_thread_affinity(higher, 1);

        machine.run(3, 1);
        test::require(machine.main_context().gpr[3] == 0 &&
                          machine.context(higher).gpr[3] == 3,
                      "lowest numeric priority wins on the same CPU");
    }
    {
        auto image = make_image();
        Machine machine(image);
        machine.main_context().pc = kCodeA;
        CPUContext lower_priority;
        lower_priority.pc = kCodeB;
        const uint32_t lower = machine.add_thread(lower_priority, 17);
        machine.set_thread_affinity(lower, 4);

        machine.run(2, 1);
        test::require(machine.main_context().gpr[3] == 1 &&
                          machine.context(lower).gpr[3] == 1,
                      "lower-priority work progresses on another CPU");
    }
}

// zelda-int NWIIU_STARVE_GUARD_MS: a priority-16 thread that never blocks keeps
// its core; a priority-17 thread on the same core never runs (strict priority,
// like Cafe OS) unless the guard is on, which hands it one quantum per <ms> of
// guest time it has been ready. (Test ticks = instructions: 1 ms = 62,156.)
void test_starve_guard() {
    constexpr uint32_t kHog = 0x02000500;  // b .
    constexpr uint32_t kLow = 0x02000600;  // addi r3,r3,1 ; b .-4
    struct Result {
        uint32_t low_count;
        uint64_t grants;
        uint32_t hog_core1;
    };
    const auto run_case = [&](const char* guard, int32_t low_priority) {
        if (guard != nullptr) {
            setenv("NWIIU_STARVE_GUARD_MS", guard, 1);
        } else {
            unsetenv("NWIIU_STARVE_GUARD_MS");
        }
        auto image = make_image();
        map_words(image, kHog, {0x48000000, 0x60000000, 0x60000000, 0x60000000,
                                0x60000000, 0x60000000, 0x60000000, 0x60000000});
        map_words(image, kLow, {0x38630001, 0x4BFFFFFC, 0x60000000, 0x60000000,
                                0x60000000, 0x60000000, 0x60000000, 0x60000000});
        Machine machine(image);
        machine.main_context().pc = kHog;
        machine.set_thread_priority(machine.main_thread_address(), 16);
        machine.set_thread_affinity(machine.main_thread_address(), 2);
        CPUContext low;
        low.pc = kLow;
        const uint32_t low_thread = machine.add_thread(low, low_priority);
        machine.set_thread_affinity(low_thread, 2);
        machine.run(400000, 1000);
        unsetenv("NWIIU_STARVE_GUARD_MS");
        return Result{machine.context(low_thread).gpr[3], machine.starve_guard_grants(),
                      machine.main_context().pc};
    };
    const Result off = run_case(nullptr, 17);
    test::require(off.low_count == 0 && off.grants == 0,
                  "guard off: the priority-17 thread starves behind the priority-16 loop");
    const Result zero = run_case("0", 17);
    test::require(zero.low_count == 0 && zero.grants == 0, "NWIIU_STARVE_GUARD_MS=0 is off");
    const Result on = run_case("1", 17);
    // 400,000 instructions = ~6.4 ms of test time: one 1000-instruction quantum
    // after every ~62,156 starved instructions (6 grants), 2 instructions per
    // increment.
    test::require(on.grants >= 5 && on.grants <= 7,
                  "guard on: one grant per elapsed guard period");
    test::require(on.low_count >= 5 * 400 && on.low_count <= 7 * 500,
                  "guard on: the starved thread runs one quantum per grant");
    test::require(on.hog_core1 == kHog, "the higher-priority loop keeps running");
    // Roles swapped: the priority-15 thread keeps the core, the guard now
    // lends the priority-16 loop its quanta; the busy thread loses ~1.5 %.
    const Result higher = run_case("1", 15);
    test::require(higher.grants >= 5 && higher.low_count > 190000,
                  "the highest-priority thread keeps nearly all of its core");
}

void test_cross_core_affinity_scheduling() {
    {
        auto image = make_image();
        Machine machine(image);
        machine.main_context().pc = kCodeA;
        CPUContext cpu2_only;
        cpu2_only.pc = kCodeB;
        const uint32_t second = machine.add_thread(cpu2_only, 16);
        machine.set_thread_affinity(machine.main_thread_address(), 1);
        machine.set_thread_affinity(second, 4);

        const auto stop = machine.run(2, 1);
        test::require(stop.category == StopCategory::instruction_budget &&
                          machine.main_context().gpr[3] == 1 &&
                          machine.context(second).gpr[3] == 1,
                      "CPU-specific threads run in stable FIFO order");
    }
    {
        auto image = make_image();
        Machine machine(image);
        machine.main_context().pc = kCodeA;
        CPUContext multi_affinity;
        multi_affinity.pc = kCodeB;
        const uint32_t second = machine.add_thread(multi_affinity, 16);
        machine.set_thread_affinity(machine.main_thread_address(), 2);
        machine.set_thread_affinity(second, 6);

        const auto stop = machine.run(2, 1);
        test::require(stop.category == StopCategory::instruction_budget &&
                          machine.main_context().gpr[3] == 1 &&
                          machine.context(second).gpr[3] == 1,
                      "CPU1 and multi-affinity threads run in stable FIFO order");
    }
}

void test_pinned_core_excludes_other_threads() {
    constexpr uint32_t kPin = 0xC0002FF0;
    constexpr uint32_t kUnpin = 0xC0002FF4;
    auto image = make_image();
    image.imports.emplace(
        kPin, nwii::runtime::ImportTarget{"test", "PinCurrentCore"});
    image.imports.emplace(
        kUnpin, nwii::runtime::ImportTarget{"test", "UnpinCurrentCore"});
    Machine machine(image);
    machine.executor().register_hle(
        kPin, [&machine](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = machine.current_core_id();
            machine.pin_current_core();
            return HleAction::return_to_lr;
        });
    machine.executor().register_hle(
        kUnpin, [&machine](CPUContext&, GuestMemory&) {
            machine.unpin_current_core();
            return HleAction::return_to_lr;
        });
    machine.main_context().pc = kPin;
    machine.main_context().lr = kReturnA;
    machine.run(1, 1);
    const uint32_t core = machine.main_context().gpr[3];

    CPUContext higher_priority;
    higher_priority.pc = kCodeB;
    const uint32_t second = machine.add_thread(higher_priority, 15);
    machine.set_thread_affinity(second, static_cast<uint8_t>(1u << core));

    machine.run(1, 1);
    test::require(machine.context(second).gpr[3] == 0,
                  "a pinned core runs only its owning Cafe thread");

    machine.main_context().pc = kUnpin;
    machine.main_context().lr = kReturnA;
    machine.run(1, 1);
    machine.run(1, 1);
    test::require(machine.context(second).gpr[3] == 1,
                  "unpinning releases the core to another Cafe thread");
}


void test_deadlock_does_not_spin() {
    auto image = make_image();
    Machine machine(image);
    machine.main_context().pc = kCodeA;
    CPUContext second;
    second.pc = kCodeB;
    const uint32_t second_thread = machine.add_thread(second, 16);
    machine.block_thread(machine.main_thread_address(), 0x1111);
    machine.block_thread(second_thread, 0x2222);

    const auto stop = machine.run(1000, 10);
    test::require(stop.category == StopCategory::deadlock &&
                      stop.instruction_count == 0 &&
                      machine.coreinit().ticks() == 0,
                  "no ready thread or future wake reports deadlock once");
    test::require(image.memory.read8(machine.main_thread_address() +
                                         abi::kOsThreadStateOffset,
                                     0) == abi::kThreadWaiting &&
                      image.memory.read8(second_thread +
                                             abi::kOsThreadStateOffset,
                                         0) == abi::kThreadWaiting,
                  "wait state mirrored before deadlock");
}

void test_mutex_block_unlock_retry_and_lr_return() {
    auto image = make_image();
    image.imports.emplace(kLock,
                          nwii::runtime::ImportTarget{"coreinit", "OSLockMutex"});
    image.imports.emplace(kUnlock, nwii::runtime::ImportTarget{
                                       "coreinit", "OSUnlockMutex"});
    image.memory.map(kMutex, abi::kOsMutexSize, {true, true, false});
    Machine machine(image);
    machine.coreinit().init_mutex(kMutex, 0);

    auto& owner = machine.main_context();
    owner.pc = kLock;
    owner.lr = kReturnB;
    owner.gpr[3] = kMutex;
    machine.run(1, 1);
    test::require(image.memory.read32(kMutex + abi::kMutexOwnerOffset, 0) ==
                          machine.main_thread_address() &&
                      image.memory.read32(
                          kMutex + abi::kMutexRecursionOffset, 0) == 1,
                  "first context owns initialized mutex");

    CPUContext waiter;
    waiter.pc = kLock;
    waiter.lr = kReturnA;
    waiter.gpr[3] = kMutex;
    const uint32_t waiter_thread = machine.add_thread(waiter, 4);
    owner.pc = kUnlock;
    owner.lr = kReturnB;
    owner.gpr[3] = kMutex;

    const auto stop = machine.run(2, 1);
    test::require(stop.category == StopCategory::instruction_budget &&
                      stop.instruction_count == 2,
                  "blocked import consumes no global budget");
    const auto& resumed = machine.context(waiter_thread);
    test::require(resumed.pc == kReturnA + 4 && resumed.lr == kReturnA &&
                      resumed.history_size == 1 &&
                      resumed.pc_history[0] == kReturnA,
                  "wake retries blocked import then returns through LR");
    test::require(image.memory.read32(kMutex + abi::kMutexOwnerOffset, 0) ==
                          waiter_thread &&
                      image.memory.read32(
                          kMutex + abi::kMutexRecursionOffset, 0) == 1 &&
                      image.memory.read32(
                          kMutex + abi::kMutexQueueHeadOffset, 0) == 0 &&
                      image.memory.read32(
                          kMutex + abi::kMutexQueueTailOffset, 0) == 0,
                  "final unlock wakes and transfers ownership exactly once");
}
void test_contended_try_lock_does_not_enqueue_or_preempt() {
    auto image = make_image();
    image.imports.emplace(
        kLock, nwii::runtime::ImportTarget{"coreinit", "OSLockMutex"});
    image.imports.emplace(
        kTryLock,
        nwii::runtime::ImportTarget{"coreinit", "OSTryLockMutex"});
    image.memory.map(kMutex, abi::kOsMutexSize, {true, true, false});
    Machine machine(image);
    machine.coreinit().init_mutex(kMutex, 0);

    auto& owner = machine.main_context();
    owner.pc = kLock;
    owner.lr = kReturnB;
    owner.gpr[3] = kMutex;
    machine.run(1, 1);
    owner.pc = kCodeA;

    CPUContext contender;
    contender.pc = kTryLock;
    contender.lr = kReturnA;
    contender.gpr[3] = kMutex;
    const uint32_t contender_thread = machine.add_thread(contender, 4);

    const auto stop = machine.run(2, 2);
    const auto& after = machine.context(contender_thread);
    test::require(
        stop.category == StopCategory::instruction_budget &&
            stop.instruction_count == 2 && after.gpr[3] == 0 &&
            after.instruction_count == 2 && after.pc == kReturnA + 8,
        "contended OSTryLockMutex returns exact FALSE and keeps running");
    test::require(
        machine.main_context().instruction_count == 1 &&
            image.memory.read8(contender_thread + abi::kOsThreadStateOffset,
                               0) == abi::kThreadReady,
        "contended OSTryLockMutex does not block or preempt");
    test::require(
        image.memory.read32(kMutex + abi::kMutexOwnerOffset, 0) ==
                machine.main_thread_address() &&
            image.memory.read32(kMutex + abi::kMutexRecursionOffset, 0) == 1 &&
            image.memory.read32(kMutex + abi::kMutexQueueHeadOffset, 0) == 0 &&
            image.memory.read32(kMutex + abi::kMutexQueueTailOffset, 0) == 0,
        "contended OSTryLockMutex does not mutate ownership or wait queues");
}

void test_sleep_ticks_timed_wake_and_handoff() {
    {
        auto image = make_image();
        image.imports.emplace(
            kSleep,
            nwii::runtime::ImportTarget{"coreinit", "OSSleepTicks"});
        Machine machine(image);
        auto& sleeper = machine.main_context();
        sleeper.pc = kSleep;
        sleeper.lr = kReturnA;
        sleeper.gpr[3] = 0;
        sleeper.gpr[4] = 100;

        const auto stop = machine.run(4, 4);
        test::require(stop.category == StopCategory::instruction_budget &&
                          stop.instruction_count == 4 &&
                          sleeper.pc == kReturnA + 16 &&
                          machine.coreinit().ticks() == 104,
                      "lone sleeper advances time to its deadline and wakes");
    }
    {
        auto image = make_image();
        image.imports.emplace(
            kSleep,
            nwii::runtime::ImportTarget{"coreinit", "OSSleepTicks"});
        Machine machine(image);
        auto& sleeper = machine.main_context();
        sleeper.pc = kSleep;
        sleeper.lr = kReturnA;
        sleeper.gpr[3] = 0;
        sleeper.gpr[4] = 4;
        CPUContext worker;
        worker.pc = kCodeB;
        worker.lr = kReturnB;
        const uint32_t worker_thread = machine.add_thread(worker, 17);

        const auto stop = machine.run(6, 2);
        test::require(
            stop.category == StopCategory::instruction_budget &&
                machine.context(worker_thread).gpr[3] == 4 &&
                machine.main_context().instruction_count == 2 &&
                machine.main_context().pc == kReturnA + 8,
            "sleeping thread yields to lower priority and wakes on elapsed ticks");
        test::require(image.memory.read8(machine.main_thread_address() +
                                             abi::kOsThreadStateOffset,
                                         0) != abi::kThreadWaiting,
                      "elapsed sleeper leaves the guest waiting state");
    }
    {
        auto image = make_image();
        image.imports.emplace(
            kSleep,
            nwii::runtime::ImportTarget{"coreinit", "OSSleepTicks"});
        Machine machine(image);
        auto& sleeper = machine.main_context();
        sleeper.pc = kSleep;
        sleeper.lr = kReturnA;
        sleeper.gpr[3] = 0xFFFFFFFF;
        sleeper.gpr[4] = 0xFFFFFFF6;

        const auto stop = machine.run(2, 2);
        test::require(stop.category == StopCategory::instruction_budget &&
                          stop.instruction_count == 2 &&
                          sleeper.pc == kReturnA + 8 &&
                          machine.coreinit().ticks() == 2,
                      "non-positive tick counts return without sleeping");
    }
}

void test_message_queue_send_wakes_blocked_receiver() {
    constexpr uint32_t queue = 0x10001000;
    constexpr uint32_t buffer = 0x10001040;
    constexpr uint32_t source = 0x10001050;
    constexpr uint32_t out = 0x10001060;
    auto image = make_image();
    image.imports.emplace(
        kQueueInit,
        nwii::runtime::ImportTarget{"coreinit", "OSInitMessageQueue"});
    image.imports.emplace(
        kQueueSend,
        nwii::runtime::ImportTarget{"coreinit", "OSSendMessage"});
    image.imports.emplace(
        kQueueReceive,
        nwii::runtime::ImportTarget{"coreinit", "OSReceiveMessage"});
    image.memory.map(queue, 0x100, {true, true, false});
    image.memory.write32(source, 0xCAFEF00D, 0);
    image.memory.write32(source + 4, 0x11111111, 0);
    image.memory.write32(source + 8, 0x22222222, 0);
    image.memory.write32(source + 12, 0x33333333, 0);
    Machine machine(image);

    auto& sender = machine.main_context();
    sender.pc = kQueueInit;
    sender.lr = kReturnB;
    sender.gpr[3] = queue;
    sender.gpr[4] = buffer;
    sender.gpr[5] = 1;
    machine.run(1, 1);

    CPUContext receiver;
    receiver.pc = kQueueReceive;
    receiver.lr = kReturnA;
    receiver.gpr[3] = queue;
    receiver.gpr[4] = out;
    receiver.gpr[5] = 1;
    const uint32_t receiver_thread = machine.add_thread(receiver, 4);
    sender.pc = kQueueSend;
    sender.lr = kReturnB;
    sender.gpr[3] = queue;
    sender.gpr[4] = source;
    sender.gpr[5] = 0;

    const auto stop = machine.run(2, 1);
    const auto& woken = machine.context(receiver_thread);
    test::require(stop.category == StopCategory::instruction_budget &&
                      stop.instruction_count == 2 &&
                      woken.gpr[3] == 1 && woken.pc == kReturnA + 8 &&
                      woken.instruction_count == 2,
                  "send wakes the blocked receiver exactly once through LR");
    test::require(image.memory.read32(out, 0) == 0xCAFEF00D &&
                      image.memory.read32(out + 12, 0) == 0x33333333 &&
                      image.memory.read32(queue + 0x38, 0) == 0 &&
                      image.memory.read32(queue + 0x1C, 0) == 0 &&
                      image.memory.read32(queue + 0x20, 0) == 0,
                  "woken receiver dequeues the sent message and clears waits");
    test::require(sender.gpr[3] == 1 && sender.pc == kReturnB &&
                      sender.instruction_count == 1,
                  "sender returns TRUE and hands off to the woken receiver");
}

void test_message_wake_runs_lower_priority_thread_on_other_core() {
    constexpr uint32_t queue = 0x10001000;
    constexpr uint32_t buffer = 0x10001040;
    constexpr uint32_t source = 0x10001050;
    constexpr uint32_t out = 0x10001060;
    auto image = make_image();
    image.imports.emplace(
        kQueueInit,
        nwii::runtime::ImportTarget{"coreinit", "OSInitMessageQueue"});
    image.imports.emplace(
        kQueueSend,
        nwii::runtime::ImportTarget{"coreinit", "OSSendMessage"});
    image.imports.emplace(
        kQueueReceive,
        nwii::runtime::ImportTarget{"coreinit", "OSReceiveMessage"});
    image.memory.map(queue, 0x100, {true, true, false});
    image.memory.write32(source, 0xCAFEF00D, 0);
    Machine machine(image);
    auto& sender = machine.main_context();
    sender.pc = kQueueInit;
    sender.lr = kReturnB;
    sender.gpr[3] = queue;
    sender.gpr[4] = buffer;
    sender.gpr[5] = 1;
    machine.run(1, 1);

    CPUContext receiver;
    receiver.pc = kQueueReceive;
    receiver.lr = kReturnA;
    receiver.gpr[3] = queue;
    receiver.gpr[4] = out;
    receiver.gpr[5] = 1;
    const uint32_t receiver_thread = machine.add_thread(receiver, 18);
    machine.set_thread_affinity(machine.main_thread_address(), 2);
    machine.set_thread_affinity(receiver_thread, 1);
    machine.block_thread(machine.main_thread_address(), 0xDEADBEEF);
    machine.run(1, 1);

    machine.wake_thread(machine.main_thread_address());
    sender.pc = kQueueSend;
    sender.lr = kReturnB;
    sender.gpr[3] = queue;
    sender.gpr[4] = source;
    sender.gpr[5] = 0;
    const auto stop = machine.run(2, 1);

    test::require(
        stop.category == StopCategory::instruction_budget &&
            image.memory.read32(out, 0) == 0xCAFEF00D,
        "cross-core wake runs a lower-priority blocked receiver");
}

void test_time_observes_current_slice_progress() {
    auto image = make_image();
    image.imports.emplace(
        kCodeA + 4,
        nwii::runtime::ImportTarget{"coreinit", "OSGetSystemTime"});
    Machine machine(image);
    machine.main_context().pc = kCodeA;
    machine.main_context().lr = kReturnA;

    machine.run(2, 2);
    test::require(machine.main_context().gpr[3] == 0 &&
                      machine.main_context().gpr[4] == 1 &&
                      machine.coreinit().ticks() == 2,
                  "system time includes instructions earlier in same slice");
}

void test_audio_callback_runs_without_consuming_guest_thread() {
    auto image = make_image();
    constexpr std::array<uint32_t, 8> callback{
        0x3CA01000, 0x90651000, 0x90251004, 0x4E800020,
        0x60000000, 0x60000000, 0x60000000, 0x60000000,
    };
    map_words(image, kCallback, callback);
    // The AX callback frame is pushed below the borrowed thread's stack pointer.
    image.memory.map(0x4FFE0000, 0x10000, {true, true, false});
    const std::array<uint8_t, 8> marker{};
    image.memory.map(kCallbackMarker, marker.size(), {true, true, false},
                     marker);
    image.imports.emplace(
        kAudioRegister,
        nwii::runtime::ImportTarget{"snd_core",
                                    "AXRegisterDeviceFinalMixCallback"});
    image.imports.emplace(
        kCodeA,
        nwii::runtime::ImportTarget{"coreinit", "OSSleepTicks"});
    image.imports.emplace(
        kCallbackExit,
        nwii::runtime::ImportTarget{"coreinit", "OSExitThread"});

    Machine machine(image);
    auto& main = machine.main_context();
    main.pc = kAudioRegister;
    main.lr = kCodeA;
    main.gpr[3] = 0;
    main.gpr[4] = kCallback;
    CPUContext callback_thread;
    callback_thread.pc = kCodeB;
    callback_thread.gpr[1] = 0x4FFF0000;
    callback_thread.gpr[3] = 10;
    const uint32_t callback_thread_address =
        machine.add_thread(callback_thread, 31);

    const auto stop = machine.run(5, 1);
    test::require(
        stop.category == StopCategory::instruction_budget &&
            image.memory.read32(kCallbackMarker, main.pc) == 0x0101D000 &&
            image.memory.read32(kCallbackMarker + 4, main.pc) ==
                callback_thread.gpr[1] - 0x400 &&  // callback frame pushed below the borrowed sp
            image.memory.read32(0x0101D000, main.pc) == 0x0101D010 &&
            image.memory.read32(0x0101D010, main.pc) == 0x0101D100 &&
            image.memory.read16(0x0101D004, main.pc) == 6 &&
            image.memory.read16(0x0101D006, main.pc) == 144 &&
            image.memory.read16(0x0101D008, main.pc) == 1 &&
            image.memory.read16(0x0101D00A, main.pc) == 6 &&
            main.gpr[3] == 0 &&
            machine.context(callback_thread_address).gpr[3] == 11,
        "AX callback runs asynchronously and restores its borrowed thread");
    image.memory.write32(kCallbackMarker, 0, main.pc);
    machine.cafe_runtime().service_audio_frame();
    const auto repeated = machine.run(4, 1);
    test::require(
        repeated.category == StopCategory::instruction_budget &&
            image.memory.read32(kCallbackMarker, main.pc) == 0x0101D000,
        "AX callback repeats on a serviced audio frame");
}

// Exercise the real scheduler boundary, including multiple frames queued before
// any guest callback gets to run. Aux C has no direct/main send, like the music.
void test_aux_audio_frame_pipeline() {
    std::array<std::vector<std::array<int16_t, nwii::runtime::CafeRuntime::kAudioFrameSamples>>, 20> reference;
    std::array<std::vector<uint8_t>, 20> reference_guest;
    for (bool bulk : {false, true}) {
    for (uint32_t scenario = 0; scenario < 20; ++scenario) {
        const uint32_t expected_frames = scenario == 18 ? 38 : scenario == 15 ? 22 :
                                         scenario == 16 || scenario == 19 ? 5 : 11;
        const bool renderer32 = scenario == 11 || scenario == 12;
        const uint32_t renderer_samples = renderer32 ? 96 : 144;
        const uint32_t device = scenario == 3 || scenario == 8 ? 1 : 0;
        const uint32_t id = scenario == 8 ? 1 : 0;
        const uint32_t channel_index = scenario == 7 ? 1 : 0;
        const int32_t factor = scenario == 9 ? 40 : 2;
        const bool main_send = scenario == 10;
        const bool reset = scenario == 4;
        const bool unregister = scenario == 5;
        const bool no_final = scenario == 6;
        const bool no_aux = scenario == 17;
        const uint16_t return_gain = scenario == 0 ? 0 :
                                     scenario == 1 ? 0x4000 : 0x8000;
        auto image = make_image();
        constexpr uint32_t loop = 0x02000800;
        constexpr uint32_t aux_callback = kCallback;
        constexpr uint32_t final_callback = kCallback + 0x40;
        constexpr uint32_t api = 0xC0003000;
        constexpr uint32_t data = kCallbackMarker;
        constexpr uint32_t offsets = data + 0x100;
        constexpr uint32_t mix = data + 0x120;
        constexpr uint32_t samples = data + 0x1000;
        map_words(image, loop, {0x48000000, 0, 0, 0, 0, 0, 0, 0});
        map_words(image, aux_callback, {0x4E800020, 0, 0, 0, 0, 0, 0, 0});
        map_words(image, final_callback, {0x4E800020, 0, 0, 0, 0, 0, 0, 0});
        image.memory.map(data, 0x4000, {true, true, false});
        image.memory.map(0x4FFE0000, 0x10000, {true, true, false});
        const std::array<const char*, 10> functions{
            "AXAcquireVoiceEx", "AXSetVoiceOffsets", "AXSetVoiceDeviceMix",
            "AXSetVoiceState", "AXRegisterAuxCallback", "AXSetAuxReturnVolume",
            "AXInit", "AXInitWithParams", "AXSetDeviceUpsampleStage", "AXSetVoiceSrc"};
        for (uint32_t i = 0; i < functions.size(); ++i) {
            image.imports.emplace(api + i * 4,
                nwii::runtime::ImportTarget{"sndcore2", functions[i]});
        }
        image.imports.emplace(kAudioRegister, nwii::runtime::ImportTarget{
            "sndcore2", "AXRegisterDeviceFinalMixCallback"});
        image.imports.emplace(aux_callback, nwii::runtime::ImportTarget{"test", "Aux"});
        image.imports.emplace(final_callback, nwii::runtime::ImportTarget{"test", "Final"});
        Machine machine(image);
        auto& cafe = machine.cafe_runtime();
        cafe.set_audio_bulk(bulk);
        cafe.set_audio_profile(bulk);
        CPUContext cpu;
        cpu.lr = loop;
        const auto call = [&](uint32_t address,
                              std::initializer_list<uint32_t> args) {
            std::fill(cpu.gpr.begin() + 3, cpu.gpr.end(), 0);
            std::copy(args.begin(), args.end(), cpu.gpr.begin() + 3);
            cpu.pc = address;
            machine.executor().run(cpu, cpu.instruction_count + 1);
            return cpu.gpr[3];
        };
        uint32_t aux_count = 0, final_count = 0;
        machine.executor().register_hle(aux_callback,
            [&](CPUContext& callback, GuestMemory& memory) {
                test::require(callback.gpr[4] == 0x1234 &&
                    memory.read32(callback.gpr[5], 0) == (device == 0 ? 6u : 4u) &&
                    memory.read32(callback.gpr[5] + 4, 0) == renderer_samples,
                    "aux callback receives buffer table, user argument and shape in r3/r4/r5");
                const uint32_t channel = memory.read32(callback.gpr[3] + channel_index * 4, 0);
                const int32_t expected = aux_count % 2 == 0 ? 1000 : 2000;
                test::require(static_cast<int32_t>(memory.read32(channel, 0)) == expected,
                    "queued audio frames are decoded once and not overwritten before their callbacks");
                for (uint32_t i = 0; i < renderer_samples; ++i) {
                    const int32_t value = static_cast<int32_t>(memory.read32(channel + i * 4, 0));
                    memory.write32(channel + i * 4, static_cast<uint32_t>(value * factor), 0);
                }
                ++aux_count;
                return HleAction::return_to_lr;
            });
        machine.executor().register_hle(final_callback,
            [&](CPUContext& callback, GuestMemory& memory) {
                test::require(unregister || no_aux || aux_count == final_count + 1,
                    "aux callback completes before the final mix callback");
                const int32_t source = final_count % 2 == 0 ? 1000 : 2000;
                const int32_t expected = unregister || no_aux ? 0 : std::clamp<int64_t>(
                    static_cast<int64_t>(source) * factor * return_gain / 0x8000 + (main_send ? source / 2 : 0),
                    INT16_MIN, INT16_MAX);
                const uint32_t final_samples = callback.gpr[3] + 0x100 +
                    (id * (device == 0 ? 6 : 4) + channel_index) * 144 * 4;
                test::require(static_cast<int32_t>(memory.read32(final_samples, 0)) == expected,
                    "final callback sees processed Aux C return with the requested gain, including mute");
                // Capture must observe guest final-mix writes, too.
                memory.write32(final_samples, 123, 0);
                ++final_count;
                return HleAction::return_to_lr;
            });
        if (scenario >= 11) {
            image.memory.write32(data + 0x300, renderer32 ? 0 : 1, 0);
            call(api + 28, {data + 0x300});
            call(api + 32, {device, scenario == 12 ? 1u : 0u});
        }
        for (uint32_t i = 0; i < 288; ++i) {
            image.memory.write16(samples + i * 2, i < 144 ? 1000 : 2000, 0);
        }
        image.memory.write16(offsets, 0x0A, 0);
        image.memory.write16(offsets + 2, 1, 0);
        image.memory.write32(offsets + 8, 287, 0);
        image.memory.write32(offsets + 0x10, samples, 0);
        image.memory.write16(mix + channel_index * 16 + 12, 0x8000, 0); // Aux C only.
        if (main_send) image.memory.write16(mix, 0x4000, 0);
        const uint32_t voice = call(api, {31, 0, 0});
        if (renderer32) {
            image.memory.write32(data + 0x320, 0x18000, 0);
            call(api + 36, {voice, data + 0x320});
        }
        call(api + 4, {voice, offsets});
        call(api + 8, {voice, device, id, mix});
        call(api + 12, {voice, 1});
        call(api + 16, {device, id, 2, aux_callback, 0x1234});
        call(api + 20, {device, id, 2, return_gain});
        if (!no_final) call(kAudioRegister, {device, final_callback});
        machine.clear_active_callback(); // Discard the initial registration notification.
        auto& main = machine.main_context();
        main.pc = loop;
        main.gpr[1] = 0x4FFF0000;
        main.gpr[3] = 0xAB;
        main.gpr[4] = 0xCD;
        main.gpr[5] = 0xEF;
        if (no_aux) cafe.set_audio_aux_enabled(false);
        if (scenario >= 14) {
            cafe.service_audio_clock(1'000'000'000);
            cafe.service_audio_clock(scenario == 18 ? 11'000'000'000 :
                                     scenario == 19 ? 500'000'000 :
                                     scenario == 15 ? 1'050'000'000 :
                                     scenario == 16 ? 1'000'000'000 : 1'016'666'667);
        } else {
            cafe.service_audio_frame();
            cafe.service_audio_frame(); // 11 x 144 samples, with carried phase.
        }
        if (reset) call(api + 24, {});
        if (unregister) call(api + 16, {device, id, 2, 0, 0});
        const auto stop = machine.run(1000, 1);
        test::require(stop.category == StopCategory::instruction_budget &&
            main.gpr[3] == 0xAB && main.gpr[4] == 0xCD && main.gpr[5] == 0xEF,
            "audio callbacks restore borrowed registers and return to normal scheduling");
        if (!reset) test::require(image.memory.read32(voice + 0x40, 0) == (expected_frames % 2) * 144,
            "32/48 kHz frames consume the same 3 ms of 48 kHz source at the configured SRC ratio");
        test::require(aux_count == (reset || unregister || no_aux ? 0u : expected_frames) &&
                      final_count == (reset || no_final ? 0u : expected_frames),
            "audio reset/unregistration skips stale callbacks without losing other frames");
        std::array<int16_t, nwii::runtime::CafeRuntime::kAudioFrameSamples> output{};
        uint32_t frames = 0;
        while (cafe.pop_audio_frame(output)) {
            const int16_t expected = device == 1 ? 0 : no_final ?
                static_cast<int16_t>(frames % 2 == 0 ? 2000 : 4000) : 123;
            test::require(output[channel_index] == expected && output[1 - channel_index] == 0,
                "post-final capture keeps stereo/device isolation, including no final callback");
            if (!bulk) reference[scenario].push_back(output);
            else test::require(frames < reference[scenario].size() &&
                               output == reference[scenario][frames],
                "bulk audio capture is sample-for-sample identical to scalar processing");
            ++frames;
        }
        // DRC has eight planes, extending beyond the first 0x1000 bytes.
        constexpr size_t final_bytes = 0x3000;
        std::vector<uint8_t> guest(final_bytes + 9 * 0x1000);
        image.memory.read_bytes(0x0101D000, std::span<uint8_t>(guest).first(final_bytes), 0);
        image.memory.read_bytes(0x01020000, std::span<uint8_t>(guest).subspan(final_bytes), 0);
        if (!bulk) reference_guest[scenario] = guest;
        else test::require(guest == reference_guest[scenario],
            "bulk audio preserves every final/auxiliary buffer and callback metadata byte");
        test::require(frames == (reset ? 0u : expected_frames),
            "each queued frame is captured exactly once and reset cancels old output");
    }
    }
}

void test_synchronous_callbacks_preserve_caller_and_complete_batch() {
    auto image = make_image();
    constexpr uint32_t invoke = 0xC0002040;
    constexpr std::array<uint32_t, 8> code{
        0x4E800020, 0, 0, 0, 0, 0, 0, 0};
    map_words(image, kCallback, code);
    image.memory.map(image.stack_base, image.stack_top - image.stack_base,
                     {true, true, false});
    image.imports.emplace(invoke, nwii::runtime::ImportTarget{"test", "Invoke"});
    image.imports.emplace(kCallback, nwii::runtime::ImportTarget{"test", "Callback"});
    image.imports.emplace(kCallbackExit,
        nwii::runtime::ImportTarget{"coreinit", "OSExitThread"});
    Machine machine(image);
    std::vector<uint32_t> arguments;
    machine.executor().register_hle(invoke, [&](CPUContext& cpu, GuestMemory&) {
        cpu.gpr[3] = 0xE4;
        test::require(machine.call_guest_callbacks(cpu,
                         {{kCallback, 17}, {kCallback, 29}}),
                      "synchronous callback batch starts on a scheduled caller");
        return HleAction::reschedule;
    });
    machine.executor().register_hle(kCallback, [&](CPUContext& cpu, GuestMemory&) {
        test::require(machine.current_thread_address() == machine.main_thread_address(),
                      "synchronous callback executes on the decode caller thread");
        test::require(cpu.gpr[1] == image.stack_top - 0x420,
                      "synchronous callback receives a fresh stack frame");
        arguments.push_back(cpu.gpr[3]);
        cpu.gpr[5] = 0xFFFFFFFF;
        cpu.fpr[1][0] = 0;
        return HleAction::return_to_lr;
    });
    auto& cpu = machine.main_context();
    cpu.pc = invoke;
    cpu.lr = kReturnA;
    cpu.gpr[5] = 0x12345678;
    cpu.fpr[1][0] = 0x4000000000000000ULL;
    const auto stop = machine.run(4, 1);
    test::require(stop.category == StopCategory::instruction_budget &&
                      arguments == std::vector<uint32_t>{17, 29},
                  "all synchronous callbacks finish before the HLE returns");
    test::require(cpu.pc == kReturnA + 16 && cpu.lr == kReturnA &&
                      cpu.gpr[3] == 0xE4 && cpu.gpr[5] == 0x12345678 &&
                      cpu.fpr[1][0] == 0x4000000000000000ULL &&
                      cpu.gpr[1] == image.stack_top - 0x20 &&
                      cpu.instruction_count == 4,
                  "callback batch restores caller registers and preserves instruction accounting");
}

void test_multiple_app_audio_callbacks_survive_movie_registration() {
    auto image = make_image();
    constexpr uint32_t second_callback = kCallback + 0x40;
    constexpr uint32_t deregister = 0xC0002030;
    constexpr uint32_t frame_register = 0xC0002034;
    constexpr std::array<uint32_t, 8> code{
        0x4E800020, 0, 0, 0, 0, 0, 0, 0};
    map_words(image, kCallback, code);
    map_words(image, second_callback, code);
    image.imports.emplace(kAudioRegister, nwii::runtime::ImportTarget{
        "sndcore2", "AXRegisterAppFrameCallback"});
    image.imports.emplace(deregister, nwii::runtime::ImportTarget{
        "sndcore2", "AXDeregisterAppFrameCallback"});
    image.imports.emplace(frame_register, nwii::runtime::ImportTarget{
        "sndcore2", "AXRegisterFrameCallback"});
    image.imports.emplace(kCallbackExit, nwii::runtime::ImportTarget{
        "coreinit", "OSExitThread"});
    Machine machine(image);
    const auto call = [&](uint32_t address, uint32_t callback) {
        CPUContext cpu;
        cpu.pc = address;
        cpu.lr = kReturnA;
        cpu.gpr[3] = callback;
        machine.executor().run(cpu, 1);
        return cpu.gpr[3];
    };
    test::require(call(kAudioRegister, kCallback) == 0 &&
                      call(kAudioRegister, second_callback) == 0,
                  "sound engine and movie register independent AX callbacks");
    machine.cafe_runtime().service_audio_frame();
    const auto engine_count = machine.cancel_pending_callbacks(kCallback);
    const auto movie_count = machine.cancel_pending_callbacks(second_callback);
    test::require(engine_count == 5 && movie_count == 5,
                  "each AX tick queues both app callbacks");
    test::require(call(deregister, second_callback) == 0 &&
                      call(deregister, second_callback) == uint32_t(-16) &&
                      call(kAudioRegister, 0) == uint32_t(-17),
                  "AX deregistration and null callback report expected errors");
    test::require(call(frame_register, second_callback) == 0 &&
                      call(frame_register, 0) == second_callback,
                  "AX frame callback returns previous registration separately");
    machine.cafe_runtime().service_audio_frame();
    test::require(machine.cancel_pending_callbacks(kCallback) != 0 &&
                      machine.cancel_pending_callbacks(second_callback) == 0,
                  "removing movie callback preserves sound engine registration");
    for (unsigned i = 1; i < 64; ++i) {
        test::require(call(kAudioRegister, kCallback) == 0,
                      "AX accepts 64 app registrations");
    }
    test::require(call(kAudioRegister, kCallback) == uint32_t(-15),
                  "AX reports a full callback registration table");
}

void test_vsync_wait_advances_one_sixtieth_second() {
    auto image = make_image();
    image.imports.emplace(
        kWaitForVsync,
        nwii::runtime::ImportTarget{"gx2", "GX2WaitForVsync"});
    Machine machine(image);
    machine.main_context().pc = kWaitForVsync;
    machine.main_context().lr = kReturnA;

    const auto stop = machine.run(2, 1);

    test::require(
        stop.category == StopCategory::instruction_budget &&
            machine.coreinit().ticks() == abi::kBusClockSpeed / 60 + 2,
        "GX2WaitForVsync advances one 60 Hz host frame");
}

void test_machine_binds_owned_filesystem_handlers() {
    auto image = make_image();
    image.imports.emplace(
        kCodeA,
        nwii::runtime::ImportTarget{"coreinit", "FSInit"});
    Machine machine(image, std::filesystem::current_path(), std::nullopt);
    CPUContext cpu;
    cpu.pc = kCodeA;
    cpu.lr = kReturnA;
    const auto stop = machine.executor().run(cpu, 1);
    test::require(stop.category == StopCategory::instruction_budget &&
                      cpu.pc == kReturnA + 4,
                  "Machine binds owned filesystem state into its router");
}

void test_machine_binds_owned_proc_ui_handlers() {
    auto image = make_image();
    image.imports.emplace(
        kCodeA, nwii::runtime::ImportTarget{"proc_ui", "ProcUIInit"});
    Machine machine(image);
    CPUContext cpu;
    cpu.pc = kCodeA;
    cpu.lr = kReturnA;
    cpu.gpr[3] = kCodeB;
    const auto stop = machine.executor().run(cpu, 1);
    test::require(stop.category == StopCategory::instruction_budget &&
                      cpu.pc == kReturnA + 4,
                  "Machine binds owned ProcUI state into its router");
}

void corrupting_native_thunk(CPUContext& cpu, GuestMemory& memory) {
    (void)memory;
    cpu.gpr[3] = 0xDEADBEEF;
    cpu.instruction_count += 1;
    cpu.pc = cpu.lr;
}

void test_machine_patches_wwhd_yaz0_decompressor() {
    auto image = make_image();
    constexpr uint32_t kDecoder = 0x0275F480;
    constexpr uint32_t kStream = 0x10100000;
    constexpr uint32_t kOutput = 0x10200000;
    // Yaz0 header (decoded size 35 at +0x04, payload at +0x10) followed by
    // literals 'A' 'B' 'C', a distance-3 length-9 back-reference, and a
    // distance-1 long-form run of 23 bytes.
    constexpr std::array<uint8_t, 26> stream{
        'Y',  'a', 'z', '0', 0,    0,    0,    35,   0,    0,
        0,    0,   0,   0,   0,    0,    0xE0, 'A',  'B',  'C',
        0x70, 0x02, 0x00, 0x00, 0x05, 0x00};
    image.memory.map(kStream, 32, {true, false, false}, stream);
    image.memory.map(kOutput, 64, {true, true, false});
    Machine machine(image);
    // A recompiled block at the decoder address must lose to the patch.
    machine.executor().register_native(kDecoder, 4,
                                       &corrupting_native_thunk);
    CPUContext cpu;
    cpu.pc = kDecoder;
    cpu.lr = kReturnA;
    cpu.gpr[3] = kOutput;
    cpu.gpr[4] = kStream;

    const auto stop = machine.executor().run(cpu, 40);

    bool bytes_match = true;
    const char* expected = "ABCABCABCABC";
    for (uint32_t index = 0; index < 12; ++index) {
        bytes_match = bytes_match &&
                      image.memory.read8(kOutput + index, cpu.pc) ==
                          static_cast<uint8_t>(expected[index]);
    }
    for (uint32_t index = 12; index < 35; ++index) {
        bytes_match =
            bytes_match && image.memory.read8(kOutput + index, cpu.pc) == 'C';
    }
    test::require(
        stop.category == StopCategory::instruction_budget &&
            bytes_match && cpu.gpr[3] == 35 &&
            image.memory.read8(kOutput + 35, cpu.pc) == 0 &&
            cpu.pc >= kReturnA,
        "Machine patches the WWHD Yaz0 decompressor with a native decoder");
}

// The decoder is portable; only the address it sits at is per-game. A profile
// that names a different address must get the hook there and nowhere else.
void test_hooks_land_at_the_address_the_profile_names() {
    auto image = make_image();
    constexpr uint32_t kDecoder = 0x02001000;
    constexpr uint32_t kStream = 0x10100000;
    constexpr uint32_t kOutput = 0x10200000;
    constexpr std::array<uint8_t, 26> stream{
        'Y',  'a', 'z', '0', 0,    0,    0,    35,   0,    0,
        0,    0,   0,   0,   0,    0,    0xE0, 'A',  'B',  'C',
        0x70, 0x02, 0x00, 0x00, 0x05, 0x00};
    image.memory.map(kStream, 32, {true, false, false}, stream);
    image.memory.map(kOutput, 64, {true, true, false});
    const std::map<uint32_t, std::string> hooks{{kDecoder, "Yaz0Decode"}};
    Machine machine(image, {}, std::nullopt, std::nullopt, hooks);

    CPUContext cpu;
    cpu.pc = kDecoder;
    cpu.lr = kReturnA;
    cpu.gpr[3] = kOutput;
    cpu.gpr[4] = kStream;
    const auto stop = machine.executor().run(cpu, 40);
    test::require(stop.category == StopCategory::instruction_budget &&
                      cpu.gpr[3] == 35 &&
                      image.memory.read8(kOutput, cpu.pc) == 'A',
                  "a profile hook fires at its own address");

    // And the address the built-in WWHD profile uses is now unhooked.
    auto bare = make_image();
    Machine empty(bare, {}, std::nullopt, std::nullopt,
                  std::map<uint32_t, std::string>{});
    test::require(!empty.executor().is_patched(0x0275F480u),
                  "an empty hook table leaves the WWHD address alone");
}

void test_an_unknown_hook_name_is_rejected_at_construction() {
    auto image = make_image();
    const std::map<uint32_t, std::string> hooks{{0x02000000u, "NoSuchHook"}};
    test::require_throws(
        [&] {
            Machine machine(image, {}, std::nullopt, std::nullopt, hooks);
        },
        "unknown HLE hook",
        "a misspelled hook name fails the build, not the boot");
}


// ---- Lz11Loop: an inlined LZ11 loop replaced at a mid-function address ----
// Synthetic stream: header (4 bytes, skipped), flags 0x10 = 3 literals then a
// back-reference, 'A' 'B' 'C', then (len 6, disp 3) -> "ABCABCABC".
constexpr uint32_t kLzHook = 0x02001000;
constexpr uint32_t kLzStream = 0x10100000;
constexpr uint32_t kLzOutput = 0x10200000;
constexpr const char* kLzSpec =
    "Lz11Loop(src=r4,skip=4,cur=r30,dst=r29,len=r31,exit=02000200)";

void map_code(ExecutionImage& image, uint32_t address,
              const std::vector<uint32_t>& words) {
    std::vector<uint8_t> bytes;
    for (const uint32_t w : words) {
        for (int shift = 24; shift >= 0; shift -= 8) {
            bytes.push_back(static_cast<uint8_t>(w >> shift));
        }
    }
    image.memory.map(address, static_cast<uint32_t>(bytes.size()),
                     {true, false, true}, bytes);
}

uint32_t branch_to(uint32_t from, uint32_t to) {
    return 0x48000000u | ((to - from) & 0x03FFFFFCu);
}

// Guest stand-in for the loop: writes "ABCABCABC" (or a wrong 9th byte),
// leaves r29 = end, r30 = stream end, r31 = 0 and branches to the exit.
std::vector<uint32_t> lz_guest_loop(bool wrong) {
    std::vector<uint32_t> code;
    for (uint32_t i = 0; i < 9; ++i) {
        const uint32_t ch = (wrong && i == 8) ? 'X' : "ABC"[i % 3];
        code.push_back(0x38A00000u | ch);                // li r5, ch
        code.push_back(0x98BD0000u | i);                 // stb r5, i(r29)
    }
    code.push_back(0x3BBD0009u);                         // addi r29, r29, 9
    code.push_back(0x3BE00000u);                         // li r31, 0
    code.push_back(0x3BC4000Au);                         // addi r30, r4, 10 (stream end)
    const uint32_t at = kLzHook + static_cast<uint32_t>(code.size()) * 4;
    code.push_back(branch_to(at, kReturnA));             // b exit
    return code;
}

ExecutionImage make_lz_image(bool wrong_guest) {
    auto image = make_image();
    // A trailing literal 'D' (10th byte) is only read when len is 10.
    constexpr std::array<uint8_t, 11> stream{0x11, 9, 0, 0, 0x10, 'A', 'B', 'C', 0x50, 0x02, 'D'};
    image.memory.map(kLzStream, 0x1000, {true, true, false}, stream);
    image.memory.map(kLzOutput, 0x1000, {true, true, false});
    map_code(image, kLzHook, lz_guest_loop(wrong_guest));
    return image;
}

CPUContext lz_cpu() {
    CPUContext cpu;
    cpu.pc = kLzHook;
    cpu.lr = kReturnB;
    cpu.gpr[1] = 0x4FFF0000;
    cpu.gpr[4] = kLzStream;
    cpu.gpr[29] = kLzOutput + 0x100;
    cpu.gpr[31] = 9;
    return cpu;
}

bool lz_output_ok(ExecutionImage& image, uint32_t at) {
    const char* want = "ABCABCABC";
    for (uint32_t i = 0; i < 9; ++i) {
        if (image.memory.read8(at + i, 0) != static_cast<uint8_t>(want[i])) {
            return false;
        }
    }
    return image.memory.read8(at + 9, 0) == 0;  // nothing past the output
}

void test_lz11_loop_hook_native() {
    setenv("NWIIU_HLE_LZ11", "1", 1);
    nwii::runtime::reset_lz11_hook_stats();
    auto image = make_lz_image(true);  // the guest loop would write a wrong byte
    const std::map<uint32_t, std::string> hooks{{kLzHook, kLzSpec}};
    Machine machine(image, {}, std::nullopt, std::nullopt, hooks);
    auto cpu = lz_cpu();
    const auto stop = machine.executor().run(cpu, 20);
    const auto stats = nwii::runtime::lz11_hook_stats();
    test::require(stop.category == StopCategory::instruction_budget &&
                      lz_output_ok(image, kLzOutput + 0x100) &&
                      cpu.gpr[29] == kLzOutput + 0x109 &&
                      cpu.gpr[30] == kLzStream + 10 && cpu.gpr[31] == 0 &&
                      cpu.pc >= kReturnA && cpu.pc < kReturnA + 0x20 &&
                      stats.native == 1 && stats.bytes == 9,
                  "Lz11Loop=1 decodes natively and resumes at the exit");
    test::require(!machine.executor().is_patched(kReturnA),
                  "Lz11Loop=1 installs no exit checkpoint");
    unsetenv("NWIIU_HLE_LZ11");
}

void test_lz11_loop_hook_off_installs_nothing() {
    unsetenv("NWIIU_HLE_LZ11");
    auto image = make_lz_image(false);
    const std::map<uint32_t, std::string> hooks{{kLzHook, kLzSpec}};
    Machine machine(image, {}, std::nullopt, std::nullopt, hooks);
    test::require(!machine.executor().is_patched(kLzHook),
                  "Lz11Loop with NWIIU_HLE_LZ11 unset is not installed");
    auto cpu = lz_cpu();
    machine.executor().run(cpu, 40);
    test::require(lz_output_ok(image, kLzOutput + 0x100),
                  "Lz11Loop off: the guest loop runs unchanged");
}

// The generator asks which addresses a profile entry can patch to place its
// is_patched tests. The answer must not depend on the runtime gate: a module
// generated with NWIIU_HLE_LZ11 unset still has to honour =verify later.
void test_native_hook_addresses_gate_independent() {
    for (const char* mode : {"", "1", "verify"}) {
        if (*mode == '\0') {
            unsetenv("NWIIU_HLE_LZ11");
        } else {
            setenv("NWIIU_HLE_LZ11", mode, 1);
        }
        test::require(nwii::runtime::native_hook_addresses(kLzHook, kLzSpec) ==
                          std::vector<uint32_t>{kLzHook, kReturnA},
                      "Lz11Loop covers its hook and its verify exit in every mode");
    }
    unsetenv("NWIIU_HLE_LZ11");
    test::require(nwii::runtime::native_hook_addresses(0x02000000u, "Yaz0Decode") ==
                      std::vector<uint32_t>{0x02000000u},
                  "a plain hook covers its own address");
    test::require_throws(
        [] { nwii::runtime::native_hook_addresses(0x02000000u, "NoSuchHook"); },
        "unknown HLE hook", "unknown hook names fail at generation time");
    test::require_throws(
        [] { nwii::runtime::native_hook_addresses(0x02000000u, "Yaz0Decode(x=1)"); },
        "takes no parameters", "parameters on a plain hook fail");
}

// End to end: a module whose generator did not know the hook refuses it at
// startup instead of silently running recompiled code through it.
void test_uncovered_profile_hook_refused() {
    setenv("NWIIU_HLE_LZ11", "1", 1);
    auto image = make_lz_image(false);
    const std::map<uint32_t, std::string> hooks{{kLzHook, kLzSpec}};
    Machine machine(image, {}, std::nullopt, std::nullopt, hooks);
    const std::vector<uint32_t> stale{0x02000000u};
    test::require_throws(
        [&] { machine.executor().declare_patch_coverage(stale); }, "not covered",
        "a hook the generated code does not test for is refused");
    const auto covered = nwii::runtime::native_hook_addresses(kLzHook, kLzSpec);
    auto fresh = make_lz_image(false);
    Machine ok(fresh, {}, std::nullopt, std::nullopt, hooks);
    ok.executor().declare_patch_coverage(covered);
    test::require(ok.executor().is_patched(kLzHook),
                  "a covered hook stays installed after the declaration");
    unsetenv("NWIIU_HLE_LZ11");
}

void test_lz11_loop_hook_verify(bool wrong_guest) {
    setenv("NWIIU_HLE_LZ11", "verify", 1);
    nwii::runtime::reset_lz11_hook_stats();
    auto image = make_lz_image(wrong_guest);
    const std::map<uint32_t, std::string> hooks{{kLzHook, kLzSpec}};
    Machine machine(image, {}, std::nullopt, std::nullopt, hooks);
    test::require(machine.executor().is_patched(kReturnA),
                  "Lz11Loop=verify installs the exit checkpoint");
    auto cpu = lz_cpu();
    machine.executor().run(cpu, 60);
    const auto stats = nwii::runtime::lz11_hook_stats();
    test::require(stats.calls == 1 && stats.verified == 1 && stats.native == 0 &&
                      cpu.pc >= kReturnA,
                  "Lz11Loop=verify runs the guest loop and checks at the exit");
    test::require(stats.mismatches == (wrong_guest ? 1u : 0u),
                  wrong_guest ? "Lz11Loop=verify reports a differing guest byte"
                              : "Lz11Loop=verify: matching guest output, 0 mismatches");
    unsetenv("NWIIU_HLE_LZ11");
}

void test_lz11_loop_hook_in_place_streams() {
    setenv("NWIIU_HLE_LZ11", "1", 1);
    {
        // Output starts at the stream's tokens: the writer trails the reader,
        // so the snapshot decode is exact and runs natively.
        nwii::runtime::reset_lz11_hook_stats();
        auto image = make_lz_image(true);
        const std::map<uint32_t, std::string> hooks{{kLzHook, kLzSpec}};
        Machine machine(image, {}, std::nullopt, std::nullopt, hooks);
        auto cpu = lz_cpu();
        cpu.gpr[29] = kLzStream + 4;
        machine.executor().run(cpu, 20);
        const auto stats = nwii::runtime::lz11_hook_stats();
        bool ok = true;
        for (uint32_t i = 0; i < 9; ++i) {
            ok = ok && image.memory.read8(kLzStream + 4 + i, 0) == "ABC"[i % 3];
        }
        test::require(ok && stats.native == 1 && stats.declined == 0 &&
                          cpu.gpr[30] == kLzStream + 10,
                      "Lz11Loop decodes an in-place stream the writer never overtakes");
    }
    {
        // Output one byte past the tokens and len 10: the back-reference
        // writes over the trailing literal before it is read. Guest order
        // matters, so the hook hands the call to the guest loop.
        nwii::runtime::reset_lz11_hook_stats();
        auto image = make_lz_image(false);
        const std::map<uint32_t, std::string> hooks{{kLzHook, kLzSpec}};
        Machine machine(image, {}, std::nullopt, std::nullopt, hooks);
        auto cpu = lz_cpu();
        cpu.gpr[29] = kLzStream + 5;
        cpu.gpr[31] = 10;
        machine.executor().run(cpu, 60);
        const auto stats = nwii::runtime::lz11_hook_stats();
        test::require(stats.declined == 1 && stats.native == 0 &&
                          cpu.gpr[29] == kLzStream + 5 + 9 && cpu.pc >= kReturnA,
                      "Lz11Loop declines an overtaken in-place stream; the guest loop runs");
    }
    unsetenv("NWIIU_HLE_LZ11");
}


void test_lz11_loop_hook_async_chunked() {
    // Large decodes go to a worker; the guest thread yields at the hook until
    // the output is written in chunks (forced here: async from 1 byte, 4-byte chunks).
    setenv("NWIIU_HLE_LZ11", "1", 1);
    setenv("NWIIU_HLE_LZ11_ASYNC_MIN", "1", 1);
    setenv("NWIIU_HLE_LZ11_CHUNK", "4", 1);
    nwii::runtime::reset_lz11_hook_stats();
    auto image = make_lz_image(true);
    const std::map<uint32_t, std::string> hooks{{kLzHook, kLzSpec}};
    Machine machine(image, {}, std::nullopt, std::nullopt, hooks);
    auto cpu = lz_cpu();
    int yields = 0;
    // Bounded by time, not by a loop count: on a loaded machine (ctest -j beside
    // builds) the worker can need longer than 5000 x 200 us.
    const auto chunk_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (cpu.pc == kLzHook && std::chrono::steady_clock::now() < chunk_deadline) {
        // run() takes an absolute instruction endpoint; a yield spends it all.
        machine.executor().run(cpu, cpu.instruction_count + 20);
        if (cpu.pc == kLzHook) {
            ++yields;
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    }
    const auto stats = nwii::runtime::lz11_hook_stats();
    std::fprintf(stderr, "async: out=%d r29=%08X r30=%08X r31=%u pc=%08X native=%llu calls=%llu yields=%d\n",
                 lz_output_ok(image, kLzOutput + 0x100) ? 1 : 0, cpu.gpr[29], cpu.gpr[30],
                 cpu.gpr[31], cpu.pc, static_cast<unsigned long long>(stats.native),
                 static_cast<unsigned long long>(stats.calls), yields);
    test::require(lz_output_ok(image, kLzOutput + 0x100) &&
                      cpu.gpr[29] == kLzOutput + 0x109 &&
                      cpu.gpr[30] == kLzStream + 10 && cpu.gpr[31] == 0 &&
                      cpu.pc >= kReturnA && stats.native == 1 && stats.calls == 1 &&
                      yields >= 3,
                  "Lz11Loop async: worker decode, chunked writes, then the exit");
    unsetenv("NWIIU_HLE_LZ11");
    unsetenv("NWIIU_HLE_LZ11_ASYNC_MIN");
    unsetenv("NWIIU_HLE_LZ11_CHUNK");
}

void test_lz11_jobs_are_scoped_and_joined() {
    using nwii::runtime::Executor;
    setenv("NWIIU_HLE_LZ11", "1", 1);
    setenv("NWIIU_HLE_LZ11_ASYNC_MIN", "1", 1);
    auto first = make_lz_image(false);
    auto second = make_lz_image(false);
    second.memory.write8(kLzStream + 5, 'Z', 0);
    const auto install = [&](nwii::runtime::NativeHookSession& owner, Executor& executor) {
        for (const auto& [at, thunk] : owner.patches(kLzHook, kLzSpec))
            executor.register_patch(at, thunk);
    };
    {
        nwii::runtime::NativeHookSession a(first.memory), b(second.memory);
        Executor ea(first), eb(second);
        install(a, ea); install(b, eb);
        auto ca = lz_cpu(), cb = lz_cpu();  // identical guest addresses and stacks
        ea.run(ca, 20); eb.run(cb, 20);
        test::require(a.pending_jobs() == 1 && b.pending_jobs() == 1,
                      "identical guest hook keys belong to independent address spaces");
        // Bounded by time (was 5000 yields: under ctest -j on a loaded box the
        // worker sometimes had not finished, a spurious FAIL).
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (cb.pc == kLzHook && std::chrono::steady_clock::now() < deadline) {
            eb.run(cb, cb.instruction_count + 20);
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
        test::require(second.memory.read8(kLzOutput + 0x100, 0) == 'Z' &&
                          b.pending_jobs() == 0 && a.pending_jobs() == 1,
                      "one machine completes its own decode while the other job is abandoned");
    }  // joins the abandoned first worker without another guest dispatch
    test::require(first.memory.read8(kLzOutput + 0x100, 0) == 0,
                  "teardown does not publish abandoned decode output");
    first.memory.write8(kLzStream + 5, 'Q', 0);
    {
        nwii::runtime::NativeHookSession fresh(first.memory);
        Executor executor(first);
        install(fresh, executor);
        auto cpu = lz_cpu();
        const auto fresh_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (cpu.pc == kLzHook && std::chrono::steady_clock::now() < fresh_deadline) {
            executor.run(cpu, cpu.instruction_count + 20);
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
        test::require(first.memory.read8(kLzOutput + 0x100, 0) == 'Q' &&
                          fresh.pending_jobs() == 0,
                      "a new session at the same memory address cannot reuse an abandoned job");
    }
    unsetenv("NWIIU_HLE_LZ11");
    unsetenv("NWIIU_HLE_LZ11_ASYNC_MIN");
}

void test_lz11_loop_hook_bad_parameters() {
    for (const char* spec :
         {"Lz11Loop(src=r4,skip=4,cur=r30,dst=r29,len=r31)",
          "Lz11Loop(src=r4,skip=4,cur=r30,dst=r29,len=r31,exit=02000202)",
          "Lz11Loop(src=r40,skip=4,cur=r30,dst=r29,len=r31,exit=02000200)",
          "Lz11Loop(src=r4,skip=4,cur=r30,dst=r29,len=r31,exit=02000200,x=1)",
          "Lz11Loop(src=r4,skip=4,cur=r30,dst=r29,len=r31,exit=02000200",
          "Yaz0Decode(x=1)"}) {
        auto image = make_image();  // a Machine maps into its image: one each
        const std::map<uint32_t, std::string> hooks{{kLzHook, spec}};
        test::require_throws(
            [&] {
                Machine machine(image, {}, std::nullopt, std::nullopt, hooks);
            },
            "HLE hook", "malformed hook parameters fail at construction");
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--host-sleep") {
        test_host_sleep_allows_another_core_to_enter_hle();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--host-contention-park") {
        test_host_hle_contention_preserves_progress(true);
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--host-contention-yield") {
        test_host_hle_contention_preserves_progress(false);
        return 0;
    }
    test_lz11_loop_hook_native();
    test_lz11_loop_hook_off_installs_nothing();
    test_native_hook_addresses_gate_independent();
    test_uncovered_profile_hook_refused();
    test_lz11_loop_hook_verify(false);
    test_lz11_loop_hook_verify(true);
    test_lz11_loop_hook_in_place_streams();
    test_lz11_loop_hook_async_chunked();
    test_lz11_jobs_are_scoped_and_joined();
    test_lz11_loop_hook_bad_parameters();
    test_quantum_global_budget_ticks_and_fifo();
    test_save_root_exported_for_prewarm();
    test_priority_selection();
    test_starve_guard();
    test_cross_core_affinity_scheduling();
    test_pinned_core_excludes_other_threads();
    test_deadlock_does_not_spin();
    test_mutex_block_unlock_retry_and_lr_return();
    test_contended_try_lock_does_not_enqueue_or_preempt();
    test_sleep_ticks_timed_wake_and_handoff();
    test_message_queue_send_wakes_blocked_receiver();
    test_message_wake_runs_lower_priority_thread_on_other_core();
    test_time_observes_current_slice_progress();
    test_audio_callback_runs_without_consuming_guest_thread();
    test_aux_audio_frame_pipeline();
    test_multiple_app_audio_callbacks_survive_movie_registration();
    test_synchronous_callbacks_preserve_caller_and_complete_batch();
    test_vsync_wait_advances_one_sixtieth_second();
    test_machine_binds_owned_filesystem_handlers();
    test_machine_binds_owned_proc_ui_handlers();
    test_machine_patches_wwhd_yaz0_decompressor();
    test_hooks_land_at_the_address_the_profile_names();
    test_an_unknown_hook_name_is_rejected_at_construction();
}

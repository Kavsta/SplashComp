// pmharden: these tests use assert(); keep it live in Release (-DNDEBUG) builds.
#undef NDEBUG
// tphd-hle: handlers for the imports Twilight Princess HD needs that no other
// title used (coreinit sync/thread/time, FS async, SAVE, KPAD/VPAD, nfp,
// olv, act, zlib, sysapp, curl). Synthetic data only.
#include "runtime/cafe_abi.h"
#include "runtime/cafe_coreinit.h"
#include "runtime/machine.h"
#include "test_support.h"

#include <zlib.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {
using nwii::runtime::CPUContext;
using nwii::runtime::ExecutionImage;
using nwii::runtime::ExecutionStop;
using nwii::runtime::ImportTarget;
using nwii::runtime::Machine;
using nwii::runtime::StopCategory;
namespace abi = nwii::runtime::abi;

constexpr uint32_t kReturn = 0x02000000;
constexpr uint32_t kData = 0x10000000;
constexpr uint32_t kDataSize = 0x40000;
constexpr uint32_t kImportBase = 0xC0001000;
constexpr uint32_t kFakeSp = kData + 0x3F000;

using Names = std::vector<std::pair<std::string, std::string>>;

struct Rig {
    ExecutionImage image;
    std::map<std::string, uint32_t> address;
    std::unique_ptr<Machine> machine;

    explicit Rig(const Names& imports,
                 const std::filesystem::path& title = {},
                 const std::optional<std::filesystem::path>& save =
                     std::nullopt) {
        image.stack_base = 0x4FF00000;
        image.stack_top = 0x50000000;
        image.memory.map(kReturn, 0x20, {true, false, true},
                         {reinterpret_cast<const uint8_t*>(
                              "\x60\0\0\0\x60\0\0\0\x60\0\0\0\x60\0\0\0"
                              "\x60\0\0\0\x60\0\0\0\x60\0\0\0\x60\0\0\0"),
                          0x20});
        image.memory.map(kData, kDataSize, {true, true, false});
        uint32_t next = kImportBase;
        for (const auto& [module, symbol] : imports) {
            address[symbol] = next;
            image.imports.emplace(next, ImportTarget{module, symbol});
            next += 4;
        }
        machine = std::make_unique<Machine>(image, title, save);
    }

    uint32_t at(const std::string& name) const { return address.at(name); }

    ExecutionStop call(const std::string& name,
                       std::array<uint32_t, 8> args = {}) {
        auto& cpu = machine->main_context();
        cpu.running = true;
        cpu.pc = at(name);
        cpu.lr = kReturn;
        for (size_t i = 0; i < args.size(); ++i) {
            cpu.gpr[i + 3] = args[i];
        }
        return machine->run(1, 1);
    }
    uint32_t r3() { return machine->main_context().gpr[3]; }
    uint32_t r4() { return machine->main_context().gpr[4]; }
    uint32_t rd(uint32_t a) { return image.memory.read32(a, 0); }
    void wr(uint32_t a, uint32_t v) { image.memory.write32(a, v, 0); }
    void str(uint32_t a, const std::string& s) {
        for (size_t i = 0; i <= s.size(); ++i) {
            image.memory.write8(a + static_cast<uint32_t>(i),
                                i < s.size() ? static_cast<uint8_t>(s[i]) : 0,
                                0);
        }
    }
    uint32_t state_of(uint32_t thread) {
        return image.memory.read8(thread + abi::kOsThreadStateOffset, 0);
    }
    // A second thread parked on `wait_object`, about to run `import`.
    uint32_t peer(const std::string& import, std::array<uint32_t, 4> args,
                  int priority = 17) {
        CPUContext cpu;
        cpu.pc = at(import);
        cpu.lr = kReturn;
        for (size_t i = 0; i < args.size(); ++i) {
            cpu.gpr[i + 3] = args[i];
        }
        const uint32_t thread = machine->add_thread(cpu, priority);
        machine->set_thread_affinity(thread, 1);
        machine->block_thread(thread, 0xDEAD0000);
        return thread;
    }
    // Start the main thread on `import` (no argument reset, no run).
    void arm_main(const std::string& name, std::array<uint32_t, 4> args) {
        auto& cpu = machine->main_context();
        cpu.running = true;
        cpu.pc = at(name);
        cpu.lr = kReturn;
        for (size_t i = 0; i < args.size(); ++i) {
            cpu.gpr[i + 3] = args[i];
        }
    }
};

// ---------------------------------------------------------------- coverage
const Names kAllNew = {
    {"coreinit", "FSCloseFileAsync"}, {"coreinit", "FSGetAsyncResult"},
    {"coreinit", "FSGetErrorCodeForViewer"}, {"coreinit", "FSOpenFileAsync"},
    {"coreinit", "FSReadFileWithPosAsync"}, {"coreinit", "LCAlloc"},
    {"coreinit", "LCDealloc"}, {"coreinit", "LCDisableDMA"},
    {"coreinit", "LCEnableDMA"}, {"coreinit", "OSCancelThread"},
    {"coreinit", "OSCheckActiveThreads"}, {"coreinit", "OSContinueThread"},
    {"coreinit", "OSCreateAlarmEx"}, {"coreinit", "OSDetachThread"},
    {"coreinit", "OSGetConsoleType"}, {"coreinit", "OSGetCurrentContext"},
    {"coreinit", "OSGetShutdownReason"}, {"coreinit", "OSGetStackPointer"},
    {"coreinit", "OSInitCond"}, {"coreinit", "OSInitMessageQueueEx"},
    {"coreinit", "OSInitSemaphore"}, {"coreinit", "OSIsHomeButtonMenuEnabled"},
    {"coreinit", "OSSetThreadPriority"}, {"coreinit", "OSSignalCond"},
    {"coreinit", "OSSignalSemaphore"}, {"coreinit", "OSSleepThread"},
    {"coreinit", "OSSuspendThread"}, {"coreinit", "OSTicksToCalendarTime"},
    {"coreinit", "OSWaitCond"}, {"coreinit", "OSWaitSemaphore"},
    {"coreinit", "__PPCHalt"}, {"nlibcurl", "curl_global_init"},
    {"nn_act", "GetUuid__Q2_2nn3actFP7ACTUuid"},
    {"nn_nfp", "CreateApplicationArea__Q2_2nn3nfpFRCQ3_2nn3nfp25ApplicationAreaCreateInfo"},
    {"nn_nfp", "Finalize__Q2_2nn3nfpFv"}, {"nn_nfp", "Flush__Q2_2nn3nfpFv"},
    {"nn_nfp", "GetAmiiboSettingsResult__Q2_2nn3nfpFPQ3_2nn3nfp20AmiiboSettingsResultRC15SysArgDataBlock"},
    {"nn_nfp", "GetErrorCode__Q2_2nn3nfpFRCQ2_2nn6Result"},
    {"nn_nfp", "GetNfpCommonInfo__Q2_2nn3nfpFPQ3_2nn3nfp10CommonInfo"},
    {"nn_nfp", "GetNfpRegisterInfo__Q2_2nn3nfpFPQ3_2nn3nfp12RegisterInfo"},
    {"nn_nfp", "GetTagInfo__Q2_2nn3nfpFPQ3_2nn3nfp7TagInfo"},
    {"nn_nfp", "InitializeAmiiboSettingsArgsIn__Q2_2nn3nfpFPQ3_2nn3nfp20AmiiboSettingsArgsIn"},
    {"nn_nfp", "InitializeCreateInfo__Q2_2nn3nfpFPQ3_2nn3nfp25ApplicationAreaCreateInfo"},
    {"nn_nfp", "Initialize__Q2_2nn3nfpFv"}, {"nn_nfp", "Mount__Q2_2nn3nfpFv"},
    {"nn_nfp", "OpenApplicationArea__Q2_2nn3nfpFUi"},
    {"nn_nfp", "ReadApplicationArea__Q2_2nn3nfpFPvUi"},
    {"nn_nfp", "SetActivateEvent__Q2_2nn3nfpFP7OSEvent"},
    {"nn_nfp", "SetDeactivateEvent__Q2_2nn3nfpFP7OSEvent"},
    {"nn_nfp", "StartDetection__Q2_2nn3nfpFv"},
    {"nn_nfp", "StopDetection__Q2_2nn3nfpFv"},
    {"nn_nfp", "SwitchToAmiiboSettings__Q2_2nn3nfpFRCQ3_2nn3nfp20AmiiboSettingsArgsInPCcUi"},
    {"nn_nfp", "Unmount__Q2_2nn3nfpFv"},
    {"nn_nfp", "WriteApplicationArea__Q2_2nn3nfpFPCvUiRCQ3_2nn3nfp5TagId"},
    {"nn_olv", "AddCommonData__Q3_2nn3olv15UploadParamBaseFUiPCUcT1"},
    {"nn_olv", "GetDataTypeNum__Q3_2nn3olv15UploadParamBaseCFUi"},
    {"nn_olv", "SetWork__Q3_2nn3olv28UploadPostDataByPostAppParamFPUcUi"},
    {"nn_olv", "__dt__Q3_2nn3olv28UploadPostDataByPostAppParamFv"},
    {"nn_save", "SAVERemove"}, {"nn_save", "SAVERollbackQuota"},
    {"padscore", "KPADDisableDPD"}, {"padscore", "KPADDisableMpls"},
    {"padscore", "KPADEnableDPD"}, {"padscore", "KPADEnableMpls"},
    {"padscore", "KPADInit"}, {"padscore", "KPADSetConnectCallback"},
    {"padscore", "KPADShutdown"}, {"sysapp", "SYSGetArguments"},
    {"sysapp", "SYSSwitchToEManual"}, {"vpad", "VPADEnableGyroZeroPlay"},
    {"vpad", "VPADSetButtonProcMode"}, {"vpad", "VPADSetGyroZeroPlayParam"},
    {"zlib125", "inflate"}, {"zlib125", "inflateEnd"},
    {"zlib125", "inflateInit2_"},
};

void test_every_new_import_is_bound() {
    for (const auto& [module, symbol] : kAllNew) {
        Rig rig({{module, symbol}});
        const auto stop = rig.call(symbol);
        test::require(stop.category != StopCategory::missing_hle, symbol);
    }
}

// --------------------------------------------------------------- semaphores
void test_semaphore_counts_blocks_and_wakes() {
    constexpr uint32_t sem = kData + 0x100;
    Rig rig({{"coreinit", "OSInitSemaphore"}, {"coreinit", "OSWaitSemaphore"},
             {"coreinit", "OSSignalSemaphore"}});
    rig.call("OSInitSemaphore", {sem, 1});
    test::require(rig.rd(sem) == 0x73456D41 && rig.rd(sem + 8) == 1,
                  "OSInitSemaphore writes tag and count");
    rig.call("OSWaitSemaphore", {sem});
    test::require(rig.r3() == 1 && rig.rd(sem + 8) == 0,
                  "wait takes the count and returns the previous one");

    const uint32_t peer = rig.peer("OSSignalSemaphore", {sem});
    rig.arm_main("OSWaitSemaphore", {sem});
    rig.machine->run(1, 1);
    test::require(rig.state_of(rig.machine->main_thread_address()) ==
                      abi::kThreadWaiting,
                  "wait on a zero semaphore blocks");
    rig.machine->wake_thread(peer);
    for (int i = 0; i < 4; ++i) {
        rig.machine->run(1, 1);
    }
    test::require(rig.machine->main_context().pc != rig.at("OSWaitSemaphore") &&
                      rig.rd(sem + 8) == 0,
                  "signal wakes the waiter, which consumes the count");
}

void test_semaphore_rejects_uninitialised_object() {
    Rig rig({{"coreinit", "OSWaitSemaphore"}});
    const auto stop = rig.call("OSWaitSemaphore", {kData + 0x200});
    test::require(stop.category == StopCategory::guest_fault,
                  "wait on an object that is not a semaphore faults");
}

// ----------------------------------------------------------- condition vars
void test_cond_releases_and_relocks_mutex() {
    constexpr uint32_t mutex = kData + 0x300;
    constexpr uint32_t cond = kData + 0x400;
    Rig rig({{"coreinit", "OSInitMutex"}, {"coreinit", "OSLockMutex"},
             {"coreinit", "OSInitCond"}, {"coreinit", "OSWaitCond"},
             {"coreinit", "OSSignalCond"}});
    rig.call("OSInitMutex", {mutex});
    rig.call("OSInitCond", {cond});
    test::require(rig.rd(cond) == 0x634E6456, "OSInitCond writes the tag");
    rig.call("OSLockMutex", {mutex});
    rig.call("OSLockMutex", {mutex});
    test::require(rig.rd(mutex + abi::kMutexRecursionOffset) == 2,
                  "mutex held twice");

    const uint32_t peer = rig.peer("OSSignalCond", {cond});
    rig.arm_main("OSWaitCond", {cond, mutex});
    rig.machine->run(1, 1);
    test::require(rig.state_of(rig.machine->main_thread_address()) ==
                          abi::kThreadWaiting &&
                      rig.rd(mutex + abi::kMutexOwnerOffset) == 0,
                  "OSWaitCond releases the mutex and blocks");
    rig.machine->wake_thread(peer);
    for (int i = 0; i < 4; ++i) {
        rig.machine->run(1, 1);
    }
    test::require(
        rig.machine->main_context().pc != rig.at("OSWaitCond") &&
            rig.rd(mutex + abi::kMutexOwnerOffset) ==
                rig.machine->main_thread_address() &&
            rig.rd(mutex + abi::kMutexRecursionOffset) == 2,
        "after the signal the waiter owns the mutex again with recursion 2");
}

void test_cond_wait_needs_the_mutex() {
    constexpr uint32_t mutex = kData + 0x300;
    constexpr uint32_t cond = kData + 0x400;
    Rig rig({{"coreinit", "OSInitMutex"}, {"coreinit", "OSInitCond"},
             {"coreinit", "OSWaitCond"}});
    rig.call("OSInitMutex", {mutex});
    rig.call("OSInitCond", {cond});
    test::require(rig.call("OSWaitCond", {cond, mutex}).category ==
                      StopCategory::guest_fault,
                  "OSWaitCond without owning the mutex faults");
}

// --------------------------------------------------------- thread sleep/wake
void test_sleep_and_wakeup_thread() {
    constexpr uint32_t queue = kData + 0x500;
    Rig rig({{"coreinit", "OSInitThreadQueue"}, {"coreinit", "OSSleepThread"},
             {"coreinit", "OSWakeupThread"}});
    rig.call("OSInitThreadQueue", {queue});
    const uint32_t peer = rig.peer("OSWakeupThread", {queue});
    rig.arm_main("OSSleepThread", {queue});
    rig.machine->run(1, 1);
    test::require(rig.state_of(rig.machine->main_thread_address()) ==
                      abi::kThreadWaiting,
                  "OSSleepThread blocks");
    rig.machine->wake_thread(peer);
    for (int i = 0; i < 4; ++i) {
        rig.machine->run(1, 1);
    }
    test::require(rig.machine->main_context().pc != rig.at("OSSleepThread"),
                  "OSWakeupThread releases the sleeper");
}

// ------------------------------------------------------------ thread control
void test_suspend_continue_priority_cancel_detach() {
    constexpr uint32_t stack = kData + 0x8000;
    Rig rig({{"coreinit", "OSCreateThread"}, {"coreinit", "OSExitThread"},
             {"coreinit", "OSResumeThread"}, {"coreinit", "OSSuspendThread"},
             {"coreinit", "OSContinueThread"}, {"coreinit", "OSSetThreadPriority"},
             {"coreinit", "OSCancelThread"}, {"coreinit", "OSDetachThread"},
             {"coreinit", "OSCheckActiveThreads"}});
    constexpr uint32_t thread = kData + 0x6000;
    constexpr uint32_t entry = kReturn;
    rig.call("OSCreateThread", {thread, entry, 0, 0, stack + 0x1000, 0x1000, 20, 2});
    test::require(rig.r3() == 1, "thread created");
    const uint32_t before = [&] { rig.call("OSCheckActiveThreads"); return rig.r3(); }();

    rig.call("OSResumeThread", {thread});
    // Suspend a ready thread: old count 0, counter 1.
    rig.call("OSSuspendThread", {thread});
    test::require(rig.r3() == 0 &&
                      rig.rd(thread + abi::kOsThreadSuspendOffset) == 1,
                  "OSSuspendThread returns the old count and raises it");
    rig.call("OSSuspendThread", {thread});
    test::require(rig.r3() == 1 &&
                      rig.rd(thread + abi::kOsThreadSuspendOffset) == 2,
                  "suspensions nest");
    rig.call("OSContinueThread", {thread});
    test::require(rig.rd(thread + abi::kOsThreadSuspendOffset) == 0,
                  "OSContinueThread drops every suspension");

    rig.call("OSSetThreadPriority", {thread, 18});
    test::require(rig.r3() == 1 &&
                      rig.rd(thread + abi::kOsThreadBasePriorityOffset) ==
                          18 + 64,
                  "OSSetThreadPriority stores the typed base priority");
    rig.call("OSSetThreadPriority", {thread, 32});
    test::require(rig.r3() == 0, "priority above 31 is refused");

    rig.call("OSDetachThread", {thread});
    test::require((rig.image.memory.read8(thread + abi::kOsThreadAttrOffset, 0) &
                   8) != 0,
                  "OSDetachThread sets the detached bit");

    rig.call("OSCancelThread", {thread});
    test::require(rig.state_of(thread) == abi::kThreadMoribund &&
                      rig.rd(thread + abi::kOsThreadExitValueOffset) ==
                          0xFFFFFFFFu,
                  "OSCancelThread ends another thread with exit value -1");
    rig.call("OSCheckActiveThreads");
    test::require(rig.r3() + 1 == before,
                  "OSCheckActiveThreads no longer counts it");
}

void test_self_suspend_stops_the_thread() {
    Rig rig({{"coreinit", "OSSuspendThread"}});
    const uint32_t self = rig.machine->main_thread_address();
    rig.call("OSSuspendThread", {self});
    test::require(rig.rd(self + abi::kOsThreadSuspendOffset) == 1 &&
                      rig.machine->main_context().pc == kReturn,
                  "a thread suspending itself yields with pc at its return");
}

// ----------------------------------------------------------------- misc core
void test_ticks_to_calendar_time() {
    constexpr uint32_t out = kData + 0x600;
    constexpr uint64_t tps = abi::kBusClockSpeed / 4;
    Rig rig({{"coreinit", "OSTicksToCalendarTime"}});
    const auto convert = [&](uint64_t ticks) {
        rig.call("OSTicksToCalendarTime",
                 {static_cast<uint32_t>(ticks >> 32),
                  static_cast<uint32_t>(ticks), out});
    };
    convert(0);
    test::require(rig.rd(out + 0x00) == 0 && rig.rd(out + 0x0C) == 1 &&
                      rig.rd(out + 0x10) == 0 && rig.rd(out + 0x14) == 2000 &&
                      rig.rd(out + 0x18) == 6 && rig.rd(out + 0x1C) == 0,
                  "tick 0 is Saturday 2000-01-01");
    // 2024-02-29 12:34:56.5 (a Thursday, day 8825 since 2000-01-01).
    const uint64_t seconds = 8825ull * 86400 + 12 * 3600 + 34 * 60 + 56;
    convert(seconds * tps + tps / 2);
    test::require(rig.rd(out + 0x00) == 56 && rig.rd(out + 0x04) == 34 &&
                      rig.rd(out + 0x08) == 12 && rig.rd(out + 0x0C) == 29 &&
                      rig.rd(out + 0x10) == 1 && rig.rd(out + 0x14) == 2024 &&
                      rig.rd(out + 0x18) == 4 && rig.rd(out + 0x1C) == 59 &&
                      rig.rd(out + 0x20) == 500,
                  "leap-day date, weekday, yday and milliseconds");
    // Last second of 2000 (a leap year): yday 365.
    convert((366ull * 86400 - 1) * tps);
    test::require(rig.rd(out + 0x14) == 2000 && rig.rd(out + 0x10) == 11 &&
                      rig.rd(out + 0x0C) == 31 && rig.rd(out + 0x1C) == 365 &&
                      rig.rd(out + 0x08) == 23,
                  "year 2000 is a leap year");
    // Before the epoch: one second before 2000-01-01.
    convert(static_cast<uint64_t>(-static_cast<int64_t>(tps)));
    test::require(rig.rd(out + 0x14) == 1999 && rig.rd(out + 0x10) == 11 &&
                      rig.rd(out + 0x0C) == 31 && rig.rd(out + 0x00) == 59,
                  "negative ticks fall back into 1999");
}

void test_small_queries_and_locked_cache() {
    Rig rig({{"coreinit", "OSGetConsoleType"}, {"coreinit", "OSGetShutdownReason"},
             {"coreinit", "OSIsHomeButtonMenuEnabled"},
             {"coreinit", "OSEnableHomeButtonMenu"},
             {"coreinit", "OSGetStackPointer"}, {"coreinit", "OSGetCurrentContext"},
             {"coreinit", "LCAlloc"}, {"coreinit", "LCDealloc"},
             {"coreinit", "OSCreateAlarmEx"}, {"coreinit", "OSInitMessageQueueEx"},
             {"coreinit", "OSSendMessage"}, {"coreinit", "OSReceiveMessage"}});
    rig.call("OSGetConsoleType");
    test::require(rig.r3() != 0, "console type is non-zero");
    rig.call("OSGetShutdownReason");
    test::require(rig.r3() == 0, "no shutdown requested");
    rig.call("OSEnableHomeButtonMenu", {0});
    rig.call("OSIsHomeButtonMenuEnabled");
    test::require(rig.r3() == 0, "home button menu flag reads back off");
    rig.call("OSEnableHomeButtonMenu", {1});
    rig.call("OSIsHomeButtonMenuEnabled");
    test::require(rig.r3() == 1, "and on");
    rig.machine->main_context().gpr[1] = 0x1234560;
    rig.call("OSGetStackPointer");
    test::require(rig.r3() == 0x1234560, "OSGetStackPointer returns r1");
    rig.call("OSGetCurrentContext");
    test::require(rig.r3() == rig.machine->main_thread_address(),
                  "current context is the running thread");

    rig.call("LCAlloc", {0x4000});
    const uint32_t block = rig.r3();
    test::require(block != 0 && (block & 31) == 0, "LCAlloc hands out 16 KB");
    rig.call("LCAlloc", {0x100});
    test::require(rig.r3() == 0, "the locked cache is single-owner");
    rig.call("LCDealloc");
    rig.call("LCAlloc", {0x4001});
    test::require(rig.r3() == 0, "more than 16 KB is refused");
    rig.call("LCAlloc", {0x100});
    test::require(rig.r3() == block, "freed block can be allocated again");

    constexpr uint32_t alarm = kData + 0x700;
    rig.call("OSCreateAlarmEx", {alarm, 0x1234});
    test::require(rig.rd(alarm) == abi::kOsAlarmTag && rig.rd(alarm + 4) == 0x1234,
                  "OSCreateAlarmEx stores the name");

    constexpr uint32_t queue = kData + 0x800;
    constexpr uint32_t slots = kData + 0x900;
    rig.call("OSInitMessageQueueEx", {queue, slots, 4, 0x5678});
    test::require(rig.rd(queue) == abi::kOsMessageQueueTag &&
                      rig.rd(queue + abi::kMessageQueueNameOffset) == 0x5678 &&
                      rig.rd(queue + abi::kMessageQueueSizeOffset) == 4,
                  "OSInitMessageQueueEx is OSInitMessageQueue plus a name");
    constexpr uint32_t message = kData + 0x980;
    rig.wr(message, 0xCAFE);
    rig.call("OSSendMessage", {queue, message, 0});
    test::require(rig.r3() == 1, "the queue it built is usable");
}

// --------------------------------------------------------------- FS + SAVE
struct Dirs {
    test::TempDir tree;
    std::filesystem::path title, save;
    Dirs() {
        title = tree.path() / "title";
        save = tree.path() / "save";
        std::filesystem::create_directories(title / "content");
        std::filesystem::create_directories(save);
        std::ofstream(title / "content" / "data.bin", std::ios::binary) << "0123456789ABCDEF";
    }
};

const Names kFsNames = {
    {"coreinit", "FSInit"}, {"coreinit", "FSAddClient"},
    {"coreinit", "FSInitCmdBlock"}, {"coreinit", "FSOpenFileAsync"},
    {"coreinit", "FSCloseFileAsync"}, {"coreinit", "FSReadFileWithPosAsync"},
    {"coreinit", "FSGetAsyncResult"}, {"coreinit", "OSInitMessageQueue"},
    {"coreinit", "OSReceiveMessage"}, {"coreinit", "FSGetErrorCodeForViewer"},
    {"nn_save", "SAVEInit"}, {"nn_save", "SAVEInitSaveDir"},
    {"nn_save", "SAVEOpenFile"}, {"nn_save", "SAVERemove"},
    {"nn_save", "SAVERollbackQuota"}, {"coreinit", "FSCloseFile"},
};

void test_fs_async_posts_results_to_the_queue() {
    Dirs dirs;
    Rig rig(kFsNames, dirs.title, dirs.save);
    constexpr uint32_t client = kData + 0x10000;
    constexpr uint32_t block = kData + 0x12000;
    constexpr uint32_t path = kData + 0x14000;
    constexpr uint32_t mode = kData + 0x14100;
    constexpr uint32_t handle_out = kData + 0x14200;
    constexpr uint32_t buffer = kData + 0x14300;
    constexpr uint32_t async_data = kData + 0x14400;
    constexpr uint32_t queue = kData + 0x14500;
    constexpr uint32_t slots = kData + 0x14600;
    constexpr uint32_t msg = kData + 0x14700;
    rig.call("FSInit");
    rig.call("FSAddClient", {client, 0});
    rig.call("FSInitCmdBlock", {block});
    rig.call("OSInitMessageQueue", {queue, slots, 4});
    rig.wr(async_data, 0);       // no callback
    rig.wr(async_data + 4, 0);   // param
    rig.wr(async_data + 8, queue);
    rig.str(path, "/vol/content/data.bin");
    rig.str(mode, "r");

    rig.call("FSOpenFileAsync",
             {client, block, path, mode, handle_out, 0xFFFFFFFF, async_data});
    test::require(rig.r3() == 0, "FSOpenFileAsync queues OK");
    const uint32_t handle = rig.rd(handle_out);
    test::require(handle != 0, "open produced a handle");
    rig.call("OSReceiveMessage", {queue, msg, 0});
    test::require(rig.r3() == 1, "a completion message is on the queue");
    rig.call("FSGetAsyncResult", {msg});
    const uint32_t result = rig.r3();
    test::require(result == block + 0x900 && rig.rd(result + 0x24) == 0 &&
                      rig.rd(result + 0x1C) == client &&
                      rig.rd(result + 0x20) == block &&
                      rig.rd(result + 0x08) == queue,
                  "FSGetAsyncResult returns the record: status 0, client, block");

    // Read 4 x 2 bytes at position 5: args r3..r10, then errMask at sp+8 and
    // FSAsyncData* at sp+0xC.
    rig.wr(kFakeSp + 8, 0xFFFFFFFF);
    rig.wr(kFakeSp + 0xC, async_data);
    rig.machine->main_context().gpr[1] = kFakeSp;
    rig.call("FSReadFileWithPosAsync",
             {client, block, buffer, 2, 4, 5, handle, 0});
    test::require(rig.r3() == 0, "FSReadFileWithPosAsync queues OK");
    rig.call("OSReceiveMessage", {queue, msg, 0});
    rig.call("FSGetAsyncResult", {msg});
    test::require(rig.rd(rig.r3() + 0x24) == 4,
                  "the read result is the element count");
    std::string got;
    for (uint32_t i = 0; i < 8; ++i) {
        got.push_back(static_cast<char>(rig.image.memory.read8(buffer + i, 0)));
    }
    test::require(got == "56789ABC", "the file bytes arrived");

    rig.call("FSCloseFileAsync", {client, block, handle, 0xFFFFFFFF, async_data});
    rig.call("OSReceiveMessage", {queue, msg, 0});
    rig.call("FSGetAsyncResult", {msg});
    test::require(rig.rd(rig.r3() + 0x24) == 0, "close completes with status 0");
    rig.call("FSGetErrorCodeForViewer", {client, block});
    test::require(rig.r3() == 0, "no viewer error code");
}

void test_fs_async_failure_and_callback_paths() {
    Dirs dirs;
    Rig rig(kFsNames, dirs.title, dirs.save);
    constexpr uint32_t client = kData + 0x10000;
    constexpr uint32_t block = kData + 0x12000;
    constexpr uint32_t path = kData + 0x14000;
    constexpr uint32_t mode = kData + 0x14100;
    constexpr uint32_t handle_out = kData + 0x14200;
    constexpr uint32_t async_data = kData + 0x14400;
    constexpr uint32_t queue = kData + 0x14500;
    constexpr uint32_t slots = kData + 0x14600;
    constexpr uint32_t msg = kData + 0x14700;
    rig.call("FSInit");
    rig.call("FSAddClient", {client, 0});
    rig.call("FSInitCmdBlock", {block});
    rig.call("OSInitMessageQueue", {queue, slots, 4});
    rig.wr(async_data, 0);
    rig.wr(async_data + 4, 0);
    rig.wr(async_data + 8, queue);
    rig.str(path, "/vol/content/missing.bin");
    rig.str(mode, "r");
    rig.call("FSOpenFileAsync",
             {client, block, path, mode, handle_out, 0xFFFFFFFF, async_data});
    rig.call("OSReceiveMessage", {queue, msg, 0});
    rig.call("FSGetAsyncResult", {msg});
    test::require(static_cast<int32_t>(rig.rd(rig.r3() + 0x24)) == -6,
                  "opening a missing file reports not-found in the result");

    rig.wr(async_data, 0x02001000);  // a callback and no queue
    rig.wr(async_data + 8, 0);
    const auto stop = rig.call("FSOpenFileAsync",
        {client, block, path, mode, handle_out, 0xFFFFFFFF, async_data});
    test::require(stop.category == StopCategory::guest_fault,
                  "a callback completion is refused loudly, not dropped");
}

void test_save_remove_and_rollback() {
    Dirs dirs;
    Rig rig(kFsNames, dirs.title, dirs.save);
    constexpr uint32_t client = kData + 0x10000;
    constexpr uint32_t block = kData + 0x12000;
    constexpr uint32_t path = kData + 0x14000;
    rig.call("FSInit");
    rig.call("FSAddClient", {client, 0});
    rig.call("FSInitCmdBlock", {block});
    rig.call("SAVEInit");
    rig.call("SAVEInitSaveDir", {3});
    const auto file = dirs.save / "slot-3" / "slot.sav";
    std::ofstream(file, std::ios::binary) << "x";
    test::require(std::filesystem::exists(file), "test file exists");
    rig.str(path, "slot.sav");
    rig.call("SAVERemove", {client, block, 3, path, 0xFFFFFFFF});
    test::require(rig.r3() == 0 && !std::filesystem::exists(file),
                  "SAVERemove deletes the save file");
    rig.call("SAVERemove", {client, block, 3, path, 0xFFFFFFFF});
    test::require(static_cast<int32_t>(rig.r3()) == -6,
                  "removing it again reports not-found");
    rig.str(path, "../escape");
    rig.call("SAVERemove", {client, block, 3, path, 0xFFFFFFFF});
    test::require(rig.r3() != 0, "a path leaving the slot is refused");
    rig.str(path, "");
    rig.call("SAVERemove", {client, block, 3, path, 0xFFFFFFFF});
    test::require(rig.r3() != 0 && std::filesystem::exists(dirs.save / "slot-3"),
                  "the slot root itself is never removed");
    rig.call("SAVERollbackQuota", {client, block, 3, 0xFFFFFFFF});
    test::require(rig.r3() == 0, "SAVERollbackQuota succeeds on a valid slot");
}

// ------------------------------------------------------- padscore/vpad/misc
void test_kpad_and_vpad_setters_record_state() {
    Rig rig({{"padscore", "KPADInit"}, {"padscore", "KPADShutdown"},
             {"padscore", "KPADEnableDPD"}, {"padscore", "KPADDisableDPD"},
             {"padscore", "KPADEnableMpls"}, {"padscore", "KPADDisableMpls"},
             {"padscore", "KPADSetConnectCallback"},
             {"vpad", "VPADEnableGyroZeroPlay"},
             {"vpad", "VPADSetGyroZeroPlayParam"},
             {"vpad", "VPADSetButtonProcMode"}});
    const auto& pad = rig.machine->cafe_runtime().padscore().state();
    rig.call("KPADInit");
    test::require(pad.kpad_initialized && pad.kpad_ring_count == 0,
                  "KPADInit registers no ring buffer");
    rig.call("KPADEnableDPD", {2});
    rig.call("KPADEnableMpls", {1});
    test::require(pad.kpad_dpd[2] && !pad.kpad_dpd[0] && pad.kpad_mpls[1],
                  "per-channel feature enables");
    rig.call("KPADDisableDPD", {2});
    rig.call("KPADDisableMpls", {1});
    rig.call("KPADEnableDPD", {9});  // out of range: ignored
    test::require(!pad.kpad_dpd[2] && !pad.kpad_mpls[1], "and disables");
    rig.call("KPADSetConnectCallback", {0, 0x02001234});
    test::require(rig.r3() == 0 && pad.kpad_connect_callback[0] == 0x02001234,
                  "connect callback is recorded");
    rig.call("KPADSetConnectCallback", {0, 0x02005678});
    test::require(rig.r3() == 0x02001234, "the previous callback is returned");
    rig.call("KPADShutdown");
    test::require(!pad.kpad_initialized, "KPADShutdown clears the flag");

    const auto& misc = rig.machine->misc().state();
    rig.call("VPADEnableGyroZeroPlay", {0, 1});
    rig.call("VPADSetGyroZeroPlayParam", {0, 0xABCD});
    rig.call("VPADSetButtonProcMode", {0, 2});
    rig.call("VPADSetButtonProcMode", {5, 2});  // no such channel
    test::require(misc.vpad[0].gyro_zero_play &&
                      misc.vpad[0].gyro_zero_play_param == 0xABCD &&
                      misc.vpad[0].button_proc_mode == 2 &&
                      misc.vpad[1].button_proc_mode == 0,
                  "VPAD gyro and button-mode setters are recorded per channel");
}

void test_sysapp_and_curl_report_unavailable() {
    Rig rig({{"sysapp", "SYSGetArguments"}, {"sysapp", "SYSSwitchToEManual"},
             {"nlibcurl", "curl_global_init"}});
    rig.call("SYSGetArguments", {kData});
    test::require(rig.r3() == 0xFFFFFFFF && rig.rd(kData) == 0,
                  "no system arguments, buffer untouched");
    rig.call("SYSSwitchToEManual");
    test::require(rig.r3() == 0xFFFFFFFF &&
                      rig.machine->misc().state().emanual_requests == 1,
                  "e-manual switch fails");
    rig.call("curl_global_init", {3});
    test::require(rig.r3() == 0 &&
                      rig.machine->misc().state().curl_global_init_calls == 1,
                  "curl_global_init returns CURLE_OK");
}

// -------------------------------------------------------- nfp / olv / act
void test_nfp_without_a_tag() {
    const std::string pre = "Q2_2nn3nfpF";
    (void)pre;
    constexpr auto init = "Initialize__Q2_2nn3nfpFv";
    constexpr auto start = "StartDetection__Q2_2nn3nfpFv";
    constexpr auto stop_det = "StopDetection__Q2_2nn3nfpFv";
    constexpr auto mount = "Mount__Q2_2nn3nfpFv";
    constexpr auto tag = "GetTagInfo__Q2_2nn3nfpFPQ3_2nn3nfp7TagInfo";
    constexpr auto act_ev = "SetActivateEvent__Q2_2nn3nfpFP7OSEvent";
    constexpr auto fin = "Finalize__Q2_2nn3nfpFv";
    constexpr auto code = "GetErrorCode__Q2_2nn3nfpFRCQ2_2nn6Result";
    Rig rig({{"nn_nfp", init}, {"nn_nfp", start}, {"nn_nfp", stop_det},
             {"nn_nfp", mount}, {"nn_nfp", tag}, {"nn_nfp", act_ev},
             {"nn_nfp", fin}, {"nn_nfp", code}});
    rig.call(start);
    test::require(rig.r3() == nwii::runtime::kNfpResultNotInitialized,
                  "StartDetection before Initialize fails");
    rig.call(init);
    test::require(rig.r3() == 0 && rig.machine->nfp().state().initialized,
                  "Initialize succeeds");
    rig.call(act_ev, {0x4000});
    test::require(rig.r3() == 0 && rig.machine->nfp().state().activate_event == 0x4000,
                  "activate event recorded");
    rig.call(start);
    test::require(rig.r3() == 0 && rig.machine->nfp().state().detecting,
                  "detection starts");
    rig.call(mount);
    test::require(rig.r3() == nwii::runtime::kNfpResultNoTag,
                  "Mount reports no tag");
    rig.call(tag, {kData});
    test::require(rig.r3() == nwii::runtime::kNfpResultNoTag,
                  "tag info reports no tag");
    rig.wr(kData + 0x40, nwii::runtime::kNfpResultNoTag);
    rig.call(code, {kData + 0x40});
    test::require(rig.r3() >= 1630000, "failure maps to an error-viewer code");
    rig.wr(kData + 0x40, 0);
    rig.call(code, {kData + 0x40});
    test::require(rig.r3() == 0, "success maps to 0");
    rig.call(stop_det);
    test::require(!rig.machine->nfp().state().detecting, "detection stops");
    rig.call(fin);
    test::require(!rig.machine->nfp().state().initialized, "Finalize resets");
}

void test_olv_upload_stubs_and_act_uuid() {
    constexpr auto add = "AddCommonData__Q3_2nn3olv15UploadParamBaseFUiPCUcT1";
    constexpr auto num = "GetDataTypeNum__Q3_2nn3olv15UploadParamBaseCFUi";
    constexpr auto dtor = "__dt__Q3_2nn3olv28UploadPostDataByPostAppParamFv";
    constexpr auto uuid = "GetUuid__Q2_2nn3actFP7ACTUuid";
    Rig rig({{"nn_olv", add}, {"nn_olv", num}, {"nn_olv", dtor},
             {"nn_act", uuid}});
    rig.call(add, {kData, 1, kData, 4});
    test::require(rig.r3() == 0, "AddCommonData accepts");
    rig.call(num, {kData, 1});
    test::require(rig.r3() == 0, "no data of any type");
    rig.call(dtor, {kData + 0x80, 3});
    test::require(rig.r3() == kData + 0x80, "destructor returns this");

    rig.call(uuid, {0});
    test::require(rig.r3() == nwii::runtime::kActResultInvalidPointer,
                  "null UUID pointer is an error");
    rig.call(uuid, {kData + 0x100});
    bool match = true;
    for (uint32_t i = 0; i < 16; ++i) {
        match &= rig.image.memory.read8(kData + 0x100 + i, 0) ==
                 nwii::runtime::kActDefaultUuid[i];
    }
    test::require(rig.r3() == 0 && match && rig.image.memory.read8(kData + 0x110, 0) == 0,
                  "GetUuid writes exactly 16 bytes");
}

// --------------------------------------------------------------------- zlib
void test_zlib_inflate_roundtrip_and_chunking() {
    Rig rig({{"zlib125", "inflateInit2_"}, {"zlib125", "inflate"},
             {"zlib125", "inflateEnd"}});
    std::vector<uint8_t> plain(20000);
    for (size_t i = 0; i < plain.size(); ++i) {
        plain[i] = static_cast<uint8_t>((i * 7) ^ (i >> 5));
    }
    std::vector<uint8_t> packed(compressBound(plain.size()));
    uLongf packed_size = packed.size();
    test::require(compress2(packed.data(), &packed_size, plain.data(),
                            plain.size(), 6) == Z_OK, "host deflate");
    constexpr uint32_t strm = kData + 0x20000;
    constexpr uint32_t in = kData + 0x21000;
    constexpr uint32_t out = kData + 0x28000;
    for (size_t i = 0; i < packed_size; ++i) {
        rig.image.memory.write8(in + static_cast<uint32_t>(i), packed[i], 0);
    }
    for (uint32_t i = 0; i < 0x38; i += 4) rig.wr(strm + i, 0xFFFFFFFF);
    rig.call("inflateInit2_", {strm, 15, kData, 0x38});
    test::require(rig.r3() == 0 && rig.rd(strm + 0x1C) != 0,
                  "inflateInit2_ returns Z_OK and sets state");
    rig.wr(strm + 0x00, in);
    rig.wr(strm + 0x04, static_cast<uint32_t>(packed_size));
    // Drain in 4000-byte output chunks.
    uint32_t produced = 0;
    int status = 0;
    for (int round = 0; round < 20 && status != 1; ++round) {
        rig.wr(strm + 0x0C, out + produced);
        rig.wr(strm + 0x10, 4000);
        rig.call("inflate", {strm, 0});
        status = static_cast<int32_t>(rig.r3());
        test::require(status == 0 || status == 1, "inflate makes progress");
        produced = rig.rd(strm + 0x14);
    }
    test::require(status == 1, "Z_STREAM_END reached");
    test::require(produced == plain.size() && rig.rd(strm + 0x08) == packed_size &&
                      rig.rd(strm + 0x04) == 0,
                  "totals and avail_in are exact");
    bool same = true;
    for (size_t i = 0; i < plain.size(); ++i) {
        same &= rig.image.memory.read8(out + static_cast<uint32_t>(i), 0) == plain[i];
    }
    test::require(same, "inflated bytes match");
    test::require(rig.rd(strm + 0x30) == adler32(adler32(0, nullptr, 0), plain.data(),
                                                  static_cast<uInt>(plain.size())),
                  "adler field is the checksum of the output");
    test::require(rig.machine->zlib_open_streams() == 1, "one live stream");
    rig.call("inflateEnd", {strm});
    test::require(rig.r3() == 0 && rig.rd(strm + 0x1C) == 0 &&
                      rig.machine->zlib_open_streams() == 0,
                  "inflateEnd frees it");
}

void test_zlib_rejects_bad_streams_and_data() {
    Rig rig({{"zlib125", "inflateInit2_"}, {"zlib125", "inflate"},
             {"zlib125", "inflateEnd"}});
    constexpr uint32_t strm = kData + 0x20000;
    rig.call("inflate", {strm, 0});
    test::require(static_cast<int32_t>(rig.r3()) == Z_STREAM_ERROR,
                  "inflate on an unknown stream is Z_STREAM_ERROR");
    rig.call("inflateEnd", {strm});
    test::require(static_cast<int32_t>(rig.r3()) == Z_STREAM_ERROR,
                  "inflateEnd on an unknown stream too");
    rig.call("inflateInit2_", {strm, 15, kData, 0x40});
    test::require(static_cast<int32_t>(rig.r3()) == Z_VERSION_ERROR,
                  "wrong z_stream size is Z_VERSION_ERROR");
    rig.call("inflateInit2_", {strm, 15, kData, 0x38});
    for (uint32_t i = 0; i < 8; ++i) {
        rig.image.memory.write8(kData + 0x21000 + i, 0xFF, 0);
    }
    rig.wr(strm + 0x00, kData + 0x21000);
    rig.wr(strm + 0x04, 8);
    rig.wr(strm + 0x0C, kData + 0x22000);
    rig.wr(strm + 0x10, 64);
    rig.call("inflate", {strm, 0});
    test::require(static_cast<int32_t>(rig.r3()) == Z_DATA_ERROR,
                  "garbage input is Z_DATA_ERROR");
}
} // namespace

int main() {
    test_every_new_import_is_bound();
    test_semaphore_counts_blocks_and_wakes();
    test_semaphore_rejects_uninitialised_object();
    test_cond_releases_and_relocks_mutex();
    test_cond_wait_needs_the_mutex();
    test_sleep_and_wakeup_thread();
    test_suspend_continue_priority_cancel_detach();
    test_self_suspend_stops_the_thread();
    test_ticks_to_calendar_time();
    test_small_queries_and_locked_cache();
    test_fs_async_posts_results_to_the_queue();
    test_fs_async_failure_and_callback_paths();
    test_save_remove_and_rollback();
    test_kpad_and_vpad_setters_record_state();
    test_sysapp_and_curl_report_unavailable();
    test_nfp_without_a_tag();
    test_olv_upload_stubs_and_act_uuid();
    test_zlib_inflate_roundtrip_and_chunking();
    test_zlib_rejects_bad_streams_and_data();
    return 0;
}

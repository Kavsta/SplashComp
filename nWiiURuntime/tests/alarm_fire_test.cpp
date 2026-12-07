// tphd 2026-12-07 NWIIU_ALARM_FIRE: OSSetAlarm / OSSetPeriodicAlarm arm a
// timer the scheduler fires; without the gate alarms are only stored (the
// Color Splash / WWHD behaviour). ctest runs this twice: alarm_fire_test (gate
// on via ENVIRONMENT) and alarm_fire_off_test (gate unset).
#include "runtime/cafe_abi.h"
#include "runtime/cafe_coreinit.h"
#include "runtime/machine.h"
#include "test_support.h"

#include <array>
#include <cstdint>
#include <cstdlib>

namespace {
using nwii::runtime::CafeCoreinit;
using nwii::runtime::ExecutionImage;
using nwii::runtime::Machine;
namespace abi = nwii::runtime::abi;

constexpr uint32_t kReturn = 0x02000000;
constexpr uint32_t kData = 0x10000000;
constexpr uint32_t kImportBase = 0xC0001000;
constexpr uint32_t kCreate = kImportBase;
constexpr uint32_t kPeriodic = kImportBase + 4;
constexpr uint32_t kOneShot = kImportBase + 8;
constexpr uint32_t kCancel = kImportBase + 12;
constexpr uint32_t kCallback = 0x02000010;

ExecutionImage make_image() {
    ExecutionImage image;
    image.stack_base = 0x4FF00000;
    image.stack_top = 0x50000000;
    image.memory.map(kReturn, 0x20, {true, false, true},
                     {reinterpret_cast<const uint8_t*>(
                          "\x60\0\0\0\x60\0\0\0\x60\0\0\0\x60\0\0\0"
                          "\x4E\x80\0\x20\x60\0\0\0\x60\0\0\0\x60\0\0\0"),
                      0x20});
    image.memory.map(kData, 0x1000, {true, true, false});
    image.imports.emplace(kCreate,
                          nwii::runtime::ImportTarget{"coreinit", "OSCreateAlarm"});
    image.imports.emplace(
        kPeriodic, nwii::runtime::ImportTarget{"coreinit", "OSSetPeriodicAlarm"});
    image.imports.emplace(kOneShot,
                          nwii::runtime::ImportTarget{"coreinit", "OSSetAlarm"});
    image.imports.emplace(kCancel,
                          nwii::runtime::ImportTarget{"coreinit", "OSCancelAlarm"});
    image.imports.emplace(kImportBase + 16,
                          nwii::runtime::ImportTarget{"coreinit", "OSExitThread"});
    return image;
}

void invoke(Machine& machine, uint32_t address, std::array<uint32_t, 8> args) {
    auto& cpu = machine.main_context();
    cpu.running = true;
    cpu.pc = address;
    cpu.lr = kReturn;
    for (size_t index = 0; index < args.size(); ++index) {
        cpu.gpr[index + 3] = args[index];
    }
    machine.run(1, 1);
}

void test_alarms(bool on) {
    auto image = make_image();
    Machine machine(image);
    auto& coreinit = machine.coreinit();
    const uint32_t periodic = kData, oneshot = kData + 0x100;
    invoke(machine, kCreate, {periodic});
    invoke(machine, kCreate, {oneshot});
    // OSSetPeriodicAlarm(alarm, u64 start=1000, u64 period=500, callback):
    // 64-bit arguments take aligned register pairs r5:r6 and r7:r8.
    invoke(machine, kPeriodic, {periodic, 0, 0, 1000, 0, 500, kCallback});
    // OSSetAlarm(alarm, u64 delay=0x10000 in r5:r6, callback r7), relative
    // to guest time now
    const uint64_t now = machine.current_time_ticks();
    invoke(machine, kOneShot, {oneshot, 0, 0, 0x10000, kCallback});
    if (!on) {
        test::require(coreinit.armed_alarm_count() == 0 &&
                          coreinit.take_due_alarms(~uint64_t{0}).empty(),
                      "without NWIIU_ALARM_FIRE alarms are stored, never armed");
        test::require(image.memory.read32(periodic + abi::kAlarmCallbackOffset, 0) ==
                          kCallback,
                      "the guest alarm still records its callback");
        return;
    }
    test::require(coreinit.armed_alarm_count() == 2, "both alarms armed");
    test::require(coreinit.next_alarm_tick() == uint64_t{1000},
                  "earliest alarm is the periodic start");
    test::require(coreinit.take_due_alarms(999).empty(), "nothing due early");
    auto due = coreinit.take_due_alarms(1000);
    test::require(due.size() == 1 && due[0].alarm == periodic &&
                      due[0].callback == kCallback,
                  "periodic alarm fires at its start");
    test::require(coreinit.next_alarm_tick() == uint64_t{1500},
                  "periodic alarm re-arms one period later");
    due = coreinit.take_due_alarms(1500 + 10 * 500);
    test::require(due.size() == 1, "a late periodic alarm fires once, no burst");
    test::require(image.memory.read64(periodic + abi::kAlarmNextFireOffset, 0) ==
                      1500 + 11 * 500,
                  "missed periods are skipped and mirrored to the guest alarm");
    due = coreinit.take_due_alarms(now + 0x10000 + 64);
    bool oneshot_fired = false;
    for (const auto& d : due) oneshot_fired |= d.alarm == oneshot;
    test::require(oneshot_fired && coreinit.armed_alarm_count() == 1 &&
                      image.memory.read32(oneshot + abi::kAlarmStateOffset, 0) == 0,
                  "one-shot alarm fires once and disarms");
    invoke(machine, kCancel, {periodic});
    test::require(coreinit.armed_alarm_count() == 0 &&
                      !coreinit.next_alarm_tick().has_value(),
                  "OSCancelAlarm disarms");
}
} // namespace

int main() {
    const char* gate = std::getenv("NWIIU_ALARM_FIRE");
    test_alarms(gate != nullptr && gate[0] == '1');
    return 0;
}

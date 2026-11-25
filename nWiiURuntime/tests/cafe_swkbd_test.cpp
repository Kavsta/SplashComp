#include "runtime/cafe_swkbd.h"
#include "runtime/machine.h"
#include "test_support.h"

#include <array>
#include <cstdint>
#include <string>

namespace {
using nwii::runtime::CafeSwkbd;
using nwii::runtime::ExecutionImage;
using nwii::runtime::GuestMemory;
using nwii::runtime::Machine;
using nwii::runtime::StopCategory;

constexpr uint32_t kData = 0x10000000;
constexpr uint32_t kArg = kData;              // KeyboardArg (0xC0 bytes)
constexpr uint32_t kBuf = kData + 0x200;      // text buffer
constexpr uint32_t kInfo = kData + 0x300;     // ControllerInfo
constexpr uint32_t kVpad = kData + 0x340;     // VPADStatus
constexpr uint32_t kOut = kData + 0x400;
constexpr uint32_t kReturn = 0x02000000;
constexpr uint32_t kImportBase = 0xC0001000;

GuestMemory make_memory() {
    GuestMemory memory;
    memory.map(kData, 0x1000, {true, true, false});
    return memory;
}

void setup_arg(GuestMemory& m, uint32_t buffer, uint32_t size,
               uint32_t limit = 0xFFFFFFFF) {
    m.write32(kArg + 0xAC, buffer, 0);
    m.write32(kArg + 0xB0, size, 0);
    m.write32(kArg + 0xB4, limit, 0);
}

void press(GuestMemory& m, uint32_t trigger) {
    m.write32(kInfo, kVpad, 0);
    m.write32(kVpad + 4, trigger, 0);
}

void calls(CafeSwkbd& k, GuestMemory& m, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) k.calc(m, kInfo, 0);
}

CafeSwkbd make(bool enabled, const char* text) {
    return CafeSwkbd(CafeSwkbd::Config{enabled, text, false});
}

std::string units(GuestMemory& m, uint32_t at, uint32_t max) {
    std::string out;
    for (uint32_t i = 0; i < max; ++i) {
        const uint16_t u = m.read16(at + i * 2, 0);
        if (u == 0) break;
        out.push_back(static_cast<char>(u));
    }
    return out;
}

void test_disabled() {
    auto m = make_memory();
    setup_arg(m, kBuf, 9);
    m.write16(kBuf, 0x1234, 0);
    auto k = make(false, "Link");
    test::require(!k.hint_printed(), "hint not printed yet");
    test::require(k.appear_keyboard(m, kArg, 0) == 0, "disabled appear = 0");
    test::require(k.state_keyboard() == 0 && k.hint_printed(),
                  "disabled: state 0 and hint set");
    test::require(m.read16(kBuf, 0) == 0x1234, "disabled leaves buffer");
    test::require(k.decide_ok(m, kOut, 0) == 0, "disabled ok = 0");
}

void test_enabled_text_and_states() {
    auto m = make_memory();
    setup_arg(m, kBuf, 9);
    auto k = make(true, "Link");
    test::require(k.appear_keyboard(m, kArg, 0) == 1, "appear = 1");
    const uint8_t want[10] = {0, 0x4C, 0, 0x69, 0, 0x6E, 0, 0x6B, 0, 0};
    for (uint32_t i = 0; i < 10; ++i)
        test::require(m.read8(kBuf + i, 0) == want[i], "UTF-16BE Link + NUL");
    test::require(k.state_keyboard() == 1, "state appearing");
    press(m, 0);
    calls(k, m, CafeSwkbd::kAppearCalcs - 1);
    test::require(k.state_keyboard() == 1, "still appearing");
    calls(k, m, 1);
    test::require(k.state_keyboard() == 2, "displayed after 8 calcs");
}

void test_truncation() {
    {
        auto m = make_memory();
        setup_arg(m, kBuf, 9);
        m.write16(kBuf + 18, 0xBEEF, 0); // canary right after 9 units
        auto k = make(true, "ABCDEFGHIJKL");
        k.appear_keyboard(m, kArg, 0);
        test::require(units(m, kBuf, 20) == "ABCDEFGH" &&
                          m.read16(kBuf + 16, 0) == 0 &&
                          m.read16(kBuf + 18, 0) == 0xBEEF,
                      "size 9 -> 8 units + NUL, canary intact");
    }
    {
        auto m = make_memory();
        setup_arg(m, kBuf, 9, 4);
        auto k = make(true, "ABCDEFGHIJKL");
        k.appear_keyboard(m, kArg, 0);
        test::require(units(m, kBuf, 20) == "ABCD", "limit 4 -> 4 units");
    }
    for (uint32_t size : {0u, 1u}) {
        auto m = make_memory();
        setup_arg(m, kBuf, size);
        m.write16(kBuf, 0x7777, 0);
        auto k = make(true, "Link");
        test::require(k.appear_keyboard(m, kArg, 0) == 1 &&
                          m.read16(kBuf, 0) == 0x7777,
                      "size 0/1 -> no write");
    }
    {
        auto m = make_memory();
        setup_arg(m, 0, 9);
        auto k = make(true, "Link");
        test::require(k.appear_keyboard(m, kArg, 0) == 1, "null buffer ok");
        auto k2 = make(true, "Link");
        test::require(k2.appear_keyboard(m, 0, 0) == 1, "null arg ok");
        setup_arg(m, 0x30000000, 9); // unmapped
        auto k3 = make(true, "Link");
        test::require(k3.appear_keyboard(m, kArg, 0) == 1, "unmapped buffer ok");
    }
}

void test_buttons_ok() {
    auto m = make_memory();
    setup_arg(m, kBuf, 9);
    auto k = make(true, "Link");
    k.appear_keyboard(m, kArg, 0);
    press(m, CafeSwkbd::kButtonA);
    k.calc(m, kInfo, 0); // state 1: fade-in swallows the press
    test::require(k.decide_ok(m, 0, 0) == 0, "A during appearing ignored");
    calls(k, m, 7); // now state 2 (A presses above counted as fade calls)
    test::require(k.state_keyboard() == 2, "displayed");
    k.calc(m, kInfo, 0);
    m.write8(kOut, 0xEE, 0);
    test::require(k.decide_ok(m, 0, 0) == 1, "ok with NULL out");
    test::require(k.decide_ok(m, kOut, 0) == 1 && m.read8(kOut, 0) == 1,
                  "ok writes 1 to out");
    test::require(k.decide_cancel(m, kOut, 0) == 0 && m.read8(kOut, 0) == 0,
                  "cancel stays 0");

    auto e = make(true, "");
    setup_arg(m, kBuf, 9);
    e.appear_keyboard(m, kArg, 0);
    press(m, 0);
    calls(e, m, 8);
    press(m, CafeSwkbd::kButtonA);
    e.calc(m, kInfo, 0);
    test::require(e.decide_ok(m, 0, 0) == 0, "empty text refuses OK");
}

void test_edit_keys() {
    auto m = make_memory();
    setup_arg(m, kBuf, 5);
    auto k = make(true, "Hi");
    k.appear_keyboard(m, kArg, 0);
    press(m, 0);
    calls(k, m, 8);
    press(m, CafeSwkbd::kButtonB);
    k.calc(m, kInfo, 0);
    test::require(units(m, kBuf, 8) == "H" && m.read16(kBuf + 2, 0) == 0,
                  "B deletes one unit");
    press(m, CafeSwkbd::kButtonUp);
    k.calc(m, kInfo, 0);
    test::require(units(m, kBuf, 8) == "I", "UP cycles H->I");
    press(m, CafeSwkbd::kButtonDown);
    k.calc(m, kInfo, 0);
    k.calc(m, kInfo, 0);
    test::require(units(m, kBuf, 8) == "G", "DOWN twice -> G");
    press(m, CafeSwkbd::kButtonRight);
    for (int i = 0; i < 6; ++i) k.calc(m, kInfo, 0);
    test::require(units(m, kBuf, 8) == "GAAA" && k.text() == "GAAA",
                  "RIGHT appends up to cap size-1");
}

void test_disappear_and_reappear() {
    auto m = make_memory();
    setup_arg(m, kBuf, 9);
    auto k = make(true, "Link");
    k.appear_keyboard(m, kArg, 0);
    press(m, 0);
    calls(k, m, 8);
    press(m, CafeSwkbd::kButtonA);
    k.calc(m, kInfo, 0);
    test::require(k.decide_ok(m, 0, 0) == 1, "ok set");
    test::require(k.disappear_keyboard() == 1 && k.state_keyboard() == 0 &&
                      k.decide_ok(m, 0, 0) == 0,
                  "disappear clears state and flags");
    k.appear_keyboard(m, kArg, 0);
    test::require(k.state_keyboard() == 1 && k.decide_ok(m, 0, 0) == 0,
                  "second appear starts clean");
}

void test_calc_null_inputs() {
    auto m = make_memory();
    setup_arg(m, kBuf, 9);
    auto k = make(true, "Link");
    k.calc(m, 0, 0); // before appear
    k.appear_keyboard(m, kArg, 0);
    k.calc(m, 0, 0);
    m.write32(kInfo, 0, 0);
    k.calc(m, kInfo, 0);
    m.write32(kInfo, 0x30000000, 0); // unmapped VPAD pointer
    k.calc(m, kInfo, 0);
    k.calc(m, 0x30000000, 0);
    test::require(k.state_keyboard() == 1 || k.state_keyboard() == 2,
                  "calc with null/unmapped input does not fault");
}

ExecutionImage make_image() {
    ExecutionImage image;
    image.stack_base = 0x4FF00000;
    image.stack_top = 0x50000000;
    image.memory.map(kReturn, 0x20, {true, false, true},
                     {reinterpret_cast<const uint8_t*>(
                          "\x60\0\0\0\x60\0\0\0\x60\0\0\0\x60\0\0\0"
                          "\x60\0\0\0\x60\0\0\0\x60\0\0\0\x60\0\0\0"),
                      0x20});
    return image;
}

nwii::runtime::ExecutionStop invoke(Machine& machine, uint32_t address,
                                    std::array<uint32_t, 8> args = {}) {
    auto& cpu = machine.main_context();
    cpu.running = true;
    cpu.pc = address;
    cpu.lr = kReturn;
    for (size_t i = 0; i < args.size(); ++i) cpu.gpr[i + 3] = args[i];
    return machine.run(1, 1);
}

void write_string(ExecutionImage& image, uint32_t at, const char* s) {
    uint32_t i = 0;
    do {
        image.memory.write8(at + i, static_cast<uint8_t>(s[i]), 0);
    } while (s[i++] != 0);
}

uint32_t find_export(ExecutionImage& image, Machine& machine, uint32_t handle,
                     const char* name) {
    write_string(image, kData + 0x100, name);
    invoke(machine, kImportBase + 4, {handle, 0, kData + 0x100, kData + 0x80});
    return image.memory.read32(kData + 0x80, 0);
}

void test_machine_exports() {
    auto image = make_image();
    image.imports.emplace(kImportBase, nwii::runtime::ImportTarget{
                                           "coreinit", "OSDynLoad_Acquire"});
    image.imports.emplace(
        kImportBase + 4,
        nwii::runtime::ImportTarget{"coreinit", "OSDynLoad_FindExport"});
    image.memory.map(kData, 0x1000, {true, true, false});
    write_string(image, kData, "swkbd.rpl");
    Machine machine(image);
    invoke(machine, kImportBase, {kData, kData + 0x20});
    const uint32_t swkbd = image.memory.read32(kData + 0x20, 0);
    const uint32_t appear = find_export(
        image, machine, swkbd,
        "SwkbdAppearKeyboard__3RplFRCQ3_2nn5swkbd11KeyboardArg");
    const uint32_t state =
        find_export(image, machine, swkbd, "SwkbdGetStateKeyboard__3RplFv");
    const uint32_t other =
        find_export(image, machine, swkbd, "SwkbdSomethingElse__3RplFv");
    test::require(appear != 0 && state != 0 && appear != state,
                  "swkbd exports map to distinct non-zero stubs");
    // Gate is off in the test process: calls return 0, no fault.
    const auto a = invoke(machine, appear, {0});
    test::require(a.category == StopCategory::instruction_budget &&
                      machine.main_context().gpr[3] == 0,
                  "AppearKeyboard returns 0 with the gate off");
    invoke(machine, state, {});
    test::require(machine.main_context().gpr[3] == 0,
                  "GetStateKeyboard returns 0 with the gate off");
    invoke(machine, other, {});
    test::require(machine.main_context().gpr[3] == 0,
                  "unknown swkbd export stub returns 0");
    // erreula names still map to the shared return-0 stub.
    write_string(image, kData, "erreula.rpl");
    invoke(machine, kImportBase, {kData, kData + 0x20});
    const uint32_t erreula = image.memory.read32(kData + 0x20, 0);
    const uint32_t e = find_export(image, machine, erreula,
                                   "ErrEulaAppearError__3RplFRCQ3_2nn7erreula9AppearArg");
    invoke(machine, e, {});
    test::require(e != 0 && machine.main_context().gpr[3] == 0,
                  "erreula export still returns 0");
}
} // namespace

int main() {
    test_disabled();
    test_enabled_text_and_states();
    test_truncation();
    test_buttons_ok();
    test_edit_keys();
    test_disappear_and_reappear();
    test_calc_null_inputs();
    test_machine_exports();
    return 0;
}

#include "runtime/cafe_runtime.h"
#include "runtime/executor.h"
#include "test_support.h"

#include <atomic>
#include <thread>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace {
using nwii::runtime::CPUContext;
using nwii::runtime::CafeRuntime;
using nwii::runtime::ExecutionImage;
using nwii::runtime::HleAction;
using nwii::runtime::Executor;
using nwii::runtime::GuestMemory;
using nwii::runtime::StopCategory;

constexpr uint32_t kReturn = 0x02000000;
constexpr uint32_t kData = 0x10000000;
constexpr uint32_t kCapturedA = 0xC0001000;
constexpr uint32_t kCapturedB = 0xC0001004;
constexpr uint32_t kModuleMismatch = 0xC0001008;
constexpr uint32_t kSymbolMismatch = 0xC000100C;
constexpr uint32_t kMissing = 0xC0001010;
constexpr uint32_t kFault = 0xC0001014;
constexpr uint32_t kExit = 0xC0001018;
constexpr uint32_t kAxInit = 0xC000101C;
constexpr uint32_t kAxSetDefaultMixerSelect = 0xC0001020;
constexpr uint32_t kAxSetDeviceLinearUpsampler = 0xC0001024;
constexpr uint32_t kAxGetDeviceFinalMixCallback = 0xC0001028;
constexpr uint32_t kVpadRead = 0xC000102C;
constexpr uint32_t kVpadCalibrateTouch = 0xC0001030;
constexpr uint32_t kAxUserBegin = 0xC0001034;
constexpr uint32_t kAxUserEnd = 0xC0001038;
constexpr uint32_t kAxUserIsProtected = 0xC000103C;

ExecutionImage make_image() {
    ExecutionImage image;
    image.memory.map(kData, 0x200, {true, true, false});
    image.memory.map(kReturn, 4, {true, false, true},
                     {reinterpret_cast<const uint8_t*>("\x48\0\0\0"), 4});
    image.imports.emplace(kCapturedA,
                          nwii::runtime::ImportTarget{"coreinit", "Captured"});
    image.imports.emplace(kCapturedB,
                          nwii::runtime::ImportTarget{"coreinit", "Captured"});
    image.imports.emplace(
        kModuleMismatch,
        nwii::runtime::ImportTarget{"other", "Captured"});
    image.imports.emplace(
        kSymbolMismatch,
        nwii::runtime::ImportTarget{"coreinit", "Other"});
    image.imports.emplace(kMissing,
                          nwii::runtime::ImportTarget{"coreinit", "Missing"});
    image.imports.emplace(kFault,
                          nwii::runtime::ImportTarget{"coreinit", "Fault"});
    image.imports.emplace(kExit,
                          nwii::runtime::ImportTarget{"coreinit", "Exit"});
    image.imports.emplace(kAxInit,
                          nwii::runtime::ImportTarget{"snd_core", "AXInit"});
    image.imports.emplace(
        kAxSetDefaultMixerSelect,
        nwii::runtime::ImportTarget{"snd_core", "AXSetDefaultMixerSelect"});
    image.imports.emplace(
        kAxSetDeviceLinearUpsampler,
        nwii::runtime::ImportTarget{"snd_core", "AXSetDeviceLinearUpsampler"});
    image.imports.emplace(
        kAxGetDeviceFinalMixCallback,
        nwii::runtime::ImportTarget{"snd_core",
                                    "AXGetDeviceFinalMixCallback"});
    image.imports.emplace(kVpadRead,
                          nwii::runtime::ImportTarget{"vpad", "VPADRead"});
    image.imports.emplace(
        kVpadCalibrateTouch,
        nwii::runtime::ImportTarget{"vpad", "VPADGetTPCalibratedPoint"});
    image.imports.emplace(
        kAxUserBegin,
        nwii::runtime::ImportTarget{"snd_core", "AXUserBegin"});
    image.imports.emplace(
        kAxUserEnd,
        nwii::runtime::ImportTarget{"snd_core", "AXUserEnd"});
    image.imports.emplace(
        kAxUserIsProtected,
        nwii::runtime::ImportTarget{"snd_core", "AXUserIsProtected"});
    return image;
}

void test_lzma_dictionary_streams() {
    // Independent raw LZMA1 and LZMA2 streams produced with Python's lzma.
    constexpr uint8_t lzma1[] = {
        0x00, 0x21, 0x9b, 0xc9, 0x87, 0x21, 0xe0, 0xf3, 0xef, 0xd5,
        0x6a, 0xe2, 0x34, 0x64, 0x99, 0xf2, 0x56, 0x2f, 0x27, 0x31,
        0xf3, 0x97, 0x2a, 0x1e, 0x22, 0x75, 0x09, 0x9a, 0x69, 0x37,
        0x1a, 0x28, 0x7f, 0x02, 0x26, 0x90, 0xd3, 0xc9, 0xab, 0xc7,
        0xf8, 0x87, 0xa0, 0xe5, 0xff, 0xff, 0xfb, 0x62, 0xfc, 0x00,
    };
    constexpr uint8_t lzma2[] = {
        0xe0, 0x00, 0x6e, 0x00, 0x2c, 0x5d, 0x00, 0x21, 0x9b, 0xc9,
        0x87, 0x21, 0xe0, 0xf3, 0xef, 0xd5, 0x6a, 0xe2, 0x34, 0x64,
        0x99, 0xf2, 0x56, 0x2f, 0x27, 0x31, 0xf3, 0x97, 0x2a, 0x1e,
        0x22, 0x75, 0x09, 0x9a, 0x69, 0x37, 0x1a, 0x28, 0x7f, 0x02,
        0x26, 0x90, 0xd3, 0xc9, 0xab, 0xc7, 0xf8, 0x7d, 0xc5, 0x00,
        0x00, 0x00,
    };
    constexpr std::string_view phrase = "Color Splash: decode a split stream. ";
    constexpr uint8_t props[] = {0x5d, 0x00, 0x10, 0x00, 0x00};
    constexpr uint32_t kProps = kData + 0x90;
    constexpr uint32_t kInput = kData + 0xa0;
    constexpr uint32_t kInputSize = kData + 0xe0;
    constexpr uint32_t kStatus = kData + 0xe4;
    constexpr uint32_t kOutput = kData + 0x100;
    constexpr uint32_t output_size = 3 * phrase.size();
    constexpr uint32_t kAllocate = 0xc0001100;
    constexpr uint32_t kInit = kAllocate + 4;
    constexpr uint32_t kDecode = kAllocate + 8;
    constexpr uint32_t kFree = kAllocate + 12;
    for (bool second : {false, true}) {
        auto image = make_image();
        const std::string prefix = second ? "Lzma2Dec_" : "LzmaDec_";
        image.imports.emplace(kAllocate, nwii::runtime::ImportTarget{"lzma920", prefix + "AllocateProbs"});
        image.imports.emplace(kInit, nwii::runtime::ImportTarget{"lzma920", prefix + "Init"});
        image.imports.emplace(kDecode, nwii::runtime::ImportTarget{"lzma920", prefix + "DecodeToDic"});
        image.imports.emplace(kFree, nwii::runtime::ImportTarget{"lzma920", "LzmaDec_FreeProbs"});
        CafeRuntime cafe(image);
        Executor executor(image);
        cafe.register_imports(executor);
        auto call = [&](uint32_t pc, std::array<uint32_t, 6> args) {
            CPUContext cpu{};
            cpu.pc = pc;
            cpu.lr = kReturn;
            std::copy(args.begin(), args.end(), cpu.gpr.begin() + 3);
            const auto stop = executor.run(cpu, 1);
            test::require(stop.category == StopCategory::instruction_budget && cpu.pc == kReturn,
                          "decoder returns through the guest import ABI");
            return cpu.gpr[3];
        };

        auto& memory = image.memory;
        const auto input = second ? std::span<const uint8_t>(lzma2) : std::span<const uint8_t>(lzma1);
        memory.write_bytes(kProps, props, 0);
        memory.write_bytes(kInput, input, 0);
        test::require(call(kAllocate, {kData, second ? 255u : kProps, 0}) == 4,
                      "bad decoder properties are rejected");
        test::require(call(kAllocate, {kData, second ? 0u : kProps, sizeof(props)}) == 0,
                      "decoder accepts the fixture properties");
        memory.write32(kData + 20, kOutput, 0);
        memory.write32(kData + 40, output_size, 0);
        call(kInit, {kData});

        constexpr uint32_t first_chunk = 3;
        memory.write32(kInputSize, first_chunk, 0);
        test::require(call(kDecode, {kData, output_size, kInput, kInputSize, 1, kStatus}) == 0 &&
                      memory.read32(kInputSize, 0) == first_chunk &&
                      memory.read32(kStatus, 0) == 3 && memory.read32(kData + 36, 0) == 0,
                      "partial stream reports bytes consumed and needs more input");
        memory.write32(kInputSize, input.size() - first_chunk, 0);
        test::require(call(kDecode, {kData, output_size, kInput + first_chunk, kInputSize, 1, kStatus}) == 0 &&
                      memory.read32(kInputSize, 0) == input.size() - first_chunk &&
                      memory.read32(kStatus, 0) == 1 && memory.read32(kData + 36, 0) == output_size,
                      "final chunk consumes the stream and publishes the dictionary position");
        std::array<uint8_t, output_size> output{};
        memory.read_bytes(kOutput, output, 0);
        for (size_t i = 0; i != output.size(); ++i) {
            test::require(output[i] == phrase[i % phrase.size()], "decompressed guest dictionary bytes");
        }
        call(kFree, {kData});
        test::require(call(kDecode, {kData, output_size, kInput, kInputSize, 1, kStatus}) == 5,
                      "FreeProbs removes even the embedded LZMA2 decoder");
    }
}

void test_exact_routing_and_captured_state() {
    auto image = make_image();
    CafeRuntime cafe(image);
    uint32_t calls{};
    cafe.register_handler("coreinit", "Captured",
                          [&](CPUContext& cpu, GuestMemory&) {
                              ++calls;
                              cpu.gpr[3] = 0x12345678;
                              return HleAction::return_to_lr;
                          });
    Executor executor(image);
    cafe.register_imports(executor);

    CPUContext cpu;
    cpu.pc = kCapturedA;
    cpu.lr = kReturn;
    auto stop = executor.run(cpu, 1);
    test::require(calls == 1 && cpu.gpr[3] == 0x12345678,
                  "captured stateful handler");
    test::require(cpu.pc == kReturn &&
                      stop.category == StopCategory::instruction_budget &&
                      stop.instruction_count == 1 && stop.history_size == 1 &&
                      stop.history[0] == kReturn,
                  "HLE returns through LR without tracing import");

    cpu.pc = kCapturedB;
    cpu.lr = kReturn;
    stop = executor.run(cpu, 2);
    test::require(calls == 2 && cpu.pc == kReturn &&
                      stop.category == StopCategory::instruction_budget,
                  "same implementation binds every distinct import address");
}

void require_missing(Executor& executor, uint32_t address,
                     const char* module, const char* symbol,
                     const char* message) {
    CPUContext cpu;
    cpu.pc = address;
    const auto stop = executor.run(cpu, 1);
    test::require(stop.category == StopCategory::missing_hle &&
                      stop.module == module && stop.symbol == symbol &&
                      stop.instruction_count == 0 && stop.history_size == 0,
                  message);
}

void test_exact_mismatches_and_missing_import() {
    auto image = make_image();
    CafeRuntime cafe(image);
    cafe.register_handler("coreinit", "Captured",
                          [](CPUContext&, GuestMemory&) {
                              return HleAction::return_to_lr;
                          });
    Executor executor(image);
    cafe.register_imports(executor);

    require_missing(executor, kModuleMismatch, "other", "Captured",
                    "module mismatch remains exact missing_hle");
    require_missing(executor, kSymbolMismatch, "coreinit", "Other",
                    "symbol mismatch remains exact missing_hle");
    require_missing(executor, kMissing, "coreinit", "Missing",
                    "unmatched import remains exact missing_hle");
}

void test_duplicate_registration_rejected() {
    auto image = make_image();
    CafeRuntime cafe(image);
    cafe.register_handler("coreinit", "Captured",
                          [](CPUContext&, GuestMemory&) {
                              return HleAction::return_to_lr;
                          });
    test::require_throws(
        [&] {
            cafe.register_handler("coreinit", "Captured",
                                  [](CPUContext&, GuestMemory&) {
                                      return HleAction::return_to_lr;
                                  });
        },
        "already registered", "duplicate implementation pair rejected");

    Executor executor(image);
    executor.register_hle(kCapturedA, [](CPUContext&, GuestMemory&) {
        return HleAction::return_to_lr;
    });
    test::require_throws(
        [&] {
            executor.register_hle(kCapturedA,
                                  [](CPUContext&, GuestMemory&) {
                                      return HleAction::return_to_lr;
                                  });
        },
        "already registered", "duplicate HLE address rejected");
}

void test_fault_and_exit_preserved() {
    auto image = make_image();
    CafeRuntime cafe(image);
    cafe.register_handler("coreinit", "Fault",
                          [](CPUContext& cpu, GuestMemory& memory) {
                              memory.read32(0x30000000, cpu.pc);
                              return HleAction::return_to_lr;
                          });
    cafe.register_handler("coreinit", "Exit",
                          [](CPUContext& cpu, GuestMemory&) {
                              cpu.gpr[3] = 0x55;
                              return HleAction::exit;
                          });
    Executor executor(image);
    cafe.register_imports(executor);

    CPUContext fault_cpu;
    fault_cpu.pc = kFault;
    fault_cpu.lr = kReturn;
    const auto fault = executor.run(fault_cpu, 1);
    test::require(fault.category == StopCategory::guest_fault &&
                      fault.pc == kFault && fault.fault_address == 0x30000000 &&
                      fault.instruction_count == 0 &&
                      fault_cpu.pc == kFault,
                  "handler GuestFault converts without LR return");

    CPUContext exit_cpu;
    exit_cpu.pc = kExit;
    exit_cpu.lr = kReturn;
    const auto exit = executor.run(exit_cpu, 1);
    test::require(exit.category == StopCategory::guest_exit &&
                      exit_cpu.gpr[3] == 0x55 && exit_cpu.pc == kExit &&
                      exit.instruction_count == 0,
                  "guest exit stops without LR return");
}
void test_ax_init_returns_to_guest() {
    auto image = make_image();
    CafeRuntime cafe(image);
    Executor executor(image);
    cafe.register_imports(executor);

    CPUContext cpu;
    cpu.pc = kAxInit;
    cpu.lr = kReturn;
    cpu.gpr[3] = 0x12345678;
    auto stop = executor.run(cpu, 1);
    test::require(stop.category == StopCategory::instruction_budget &&
                      cpu.pc == kReturn && cpu.gpr[3] == 0x12345678,
                  "AXInit returns as a void audio initialization call");

    cpu.pc = kAxSetDefaultMixerSelect;
    cpu.lr = kReturn;
    cpu.gpr[3] = 0;
    stop = executor.run(cpu, 2);
    test::require(stop.category == StopCategory::instruction_budget &&
                      cpu.pc == kReturn && cpu.gpr[3] == 0,
                  "AXSetDefaultMixerSelect returns AX_RESULT_SUCCESS");

    cpu.pc = kAxSetDeviceLinearUpsampler;
    cpu.lr = kReturn;
    cpu.gpr[3] = 0;
    cpu.gpr[4] = 0;
    cpu.gpr[5] = 0;
    stop = executor.run(cpu, 3);
    test::require(stop.category == StopCategory::instruction_budget &&
                      cpu.pc == kReturn && cpu.gpr[3] == 0,
                  "AXSetDeviceLinearUpsampler returns AX_RESULT_SUCCESS");

    image.memory.write32(kData, 0xA5A5A5A5, 0);
    cpu.pc = kAxGetDeviceFinalMixCallback;
    cpu.lr = kReturn;
    cpu.gpr[3] = 0;
    cpu.gpr[4] = kData;
    stop = executor.run(cpu, 4);
    test::require(stop.category == StopCategory::instruction_budget &&
                      cpu.gpr[3] == 0 && image.memory.read32(kData, 0) == 0,
                  "AXGetDeviceFinalMixCallback returns no muted callback");
}

void test_ax_user_protection_tracks_nesting() {
    auto image = make_image();
    CafeRuntime cafe(image);
    Executor executor(image);
    cafe.register_imports(executor);
    CPUContext cpu;
    cpu.lr = kReturn;

    cpu.pc = kAxUserIsProtected;
    executor.run(cpu, 1);
    test::require(cpu.gpr[3] == 0, "AX starts unprotected");
    cpu.pc = kAxUserBegin;
    executor.run(cpu, 2);
    cpu.pc = kAxUserBegin;
    executor.run(cpu, 3);
    test::require(cpu.gpr[3] == 1, "AXUserBegin returns prior nesting");
    cpu.pc = kAxUserIsProtected;
    executor.run(cpu, 4);
    test::require(cpu.gpr[3] == 1, "AX reports nested protection");
    cpu.pc = kAxUserEnd;
    executor.run(cpu, 5);
    cpu.pc = kAxUserEnd;
    executor.run(cpu, 6);
    cpu.pc = kAxUserIsProtected;
    executor.run(cpu, 7);
    test::require(cpu.gpr[3] == 0, "AX protection clears after paired ends");
}

void test_vpad_read_reports_disconnected_controller() {
    auto image = make_image();
    image.memory.write32(kData, 0xDEADBEEF, 0);
    image.memory.write32(kData + 0xA8, 0xDEADBEEF, 0);
    CafeRuntime cafe(image);
    Executor executor(image);
    cafe.register_imports(executor);
    CPUContext cpu;
    cpu.pc = kVpadRead;
    cpu.lr = kReturn;
    cpu.gpr[3] = 0;
    cpu.gpr[4] = kData;
    cpu.gpr[5] = 16;
    cpu.gpr[6] = kData + 0x100;

    // Cemu vpad.cpp: channel 0 always reports one (idle) sample with error 0;
    // other channels report VPAD_READ_ERR_NO_CONTROLLER (-2) and no samples.
    auto stop = executor.run(cpu, 1);
    test::require(stop.category == StopCategory::instruction_budget &&
                      cpu.pc == kReturn && cpu.gpr[3] == 1 &&
                      image.memory.read32(kData, 0) == 0 &&
                      image.memory.read32(kData + 0xA8, 0) == 0 &&
                      image.memory.read32(kData + 0x100, 0) == 0,
                  "VPADRead channel 0 clears one sample (pad 0 connected)");
    cpu.pc = kVpadRead;
    cpu.lr = kReturn;
    cpu.gpr[3] = 1;
    cpu.gpr[4] = kData;
    cpu.gpr[5] = 16;
    cpu.gpr[6] = kData + 0x100;
    stop = executor.run(cpu, 2);
    test::require(cpu.gpr[3] == 0 &&
                      image.memory.read32(kData + 0x100, 0) == 0xFFFFFFFE,
                  "VPADRead channel 1 reports no controller");
}

void test_vpad_read_reports_host_button_transitions() {
    auto image = make_image();
    CafeRuntime cafe(image);
    Executor executor(image);
    cafe.register_imports(executor);
    CPUContext cpu;
    cpu.lr = kReturn;
    cpu.gpr[3] = 0;
    cpu.gpr[4] = kData;
    cpu.gpr[5] = 1;
    cpu.gpr[6] = kData + 0x100;

    cafe.set_vpad_buttons(1u << 15);
    cpu.pc = kVpadRead;
    auto stop = executor.run(cpu, 1);
    test::require(stop.category == StopCategory::instruction_budget &&
                      cpu.gpr[3] == 1 &&
                      image.memory.read32(kData, 0) == (1u << 15) &&
                      image.memory.read32(kData + 4, 0) == (1u << 15) &&
                      image.memory.read32(kData + 8, 0) == 0 &&
                      image.memory.read16(kData + 0x58, 0) == 3 &&
                      image.memory.read16(kData + 0x60, 0) == 3 &&
                      image.memory.read16(kData + 0x68, 0) == 3 &&
                      image.memory.read32(kData + 0x100, 0) == 0,
                  "VPADRead exposes a newly pressed host A button");

    cpu.pc = kVpadRead;
    cpu.gpr[3] = 0;
    stop = executor.run(cpu, 2);
    test::require(stop.category == StopCategory::instruction_budget &&
                      image.memory.read32(kData, 0) == (1u << 15) &&
                      image.memory.read32(kData + 4, 0) == 0,
                  "VPAD trigger is reported once");

    cafe.set_vpad_buttons(0);
    cpu.gpr[3] = 0;
    cpu.pc = kVpadRead;
    stop = executor.run(cpu, 3);
    test::require(stop.category == StopCategory::instruction_budget &&
                      image.memory.read32(kData, 0) == 0 &&
                      image.memory.read32(kData + 8, 0) == (1u << 15),
                  "VPADRead exposes a released host A button");
}

void test_vpad_read_reports_live_sticks_and_release() {
    auto image = make_image();
    constexpr uint32_t swap_import = 0xC0001040;
    image.imports.emplace(swap_import,
        nwii::runtime::ImportTarget{"gx2", "GX2SwapScanBuffers"});
    CafeRuntime cafe(image);
    Executor executor(image);
    cafe.register_imports(executor);
    const auto read = [&] {
        CPUContext cpu;
        cpu.pc = kVpadRead;
        cpu.lr = kReturn;
        cpu.gpr[3] = 0;
        cpu.gpr[4] = kData;
        cpu.gpr[5] = 1;
        test::require(executor.run(cpu, 1).category == StopCategory::instruction_budget,
                      "live-stick VPADRead succeeds");
    };
    const auto axis = [&](uint32_t offset) {
        return std::bit_cast<float>(image.memory.read32(kData + offset, 0));
    };
    cafe.set_vpad_buttons(0x8000);
    cafe.set_vpad_sticks(1, 1, -0.5f, 0.25f);
    read();
    test::require(axis(0x0C) == 0.5f && axis(0x10) == -1.0f &&
                      axis(0x14) == -0.5f && axis(0x18) == 0.25f,
                  "an active scripted stick overrides only that live stick");
    CPUContext swap;
    swap.pc = swap_import;
    swap.lr = kReturn;
    test::require(executor.run(swap, 1).category == StopCategory::instruction_budget,
                  "live-stick fixture advances past the scripted stick interval");
    read();
    test::require(std::abs(axis(0x0C) - 0.70710678f) < 0.000001f &&
                      std::abs(axis(0x10) - 0.70710678f) < 0.000001f &&
                      axis(0x14) == -0.5f && axis(0x18) == 0.25f &&
                      image.memory.read32(kData, 0) == 0x8000,
                  "live sticks reach VPAD without a script and normalize diagonals");
    cafe.set_vpad_sticks(0, 0);
    read();
    test::require(axis(0x0C) == 0 && axis(0x10) == 0 &&
                      axis(0x14) == 0 && axis(0x18) == 0,
                  "releasing keyboard directions centers both live sticks");
}

void test_vpad_touch_preserves_edges_and_latest_drag_point() {
    auto image = make_image();
    CafeRuntime cafe(image);
    Executor executor(image);
    cafe.register_imports(executor);
    const auto expect_sample = [&](uint16_t x, uint16_t y, bool down) {
        CPUContext cpu;
        cpu.pc = kVpadRead;
        cpu.lr = kReturn;
        cpu.gpr[3] = 0;
        cpu.gpr[4] = kData;
        cpu.gpr[5] = 1;
        test::require(executor.run(cpu, 1).category == StopCategory::instruction_budget &&
                          cpu.gpr[3] == 1,
                      "VPADRead returns a touch sample");
        for (const auto offset : {0x52u, 0x5Au, 0x62u}) {
            const uint32_t data = kData + offset;
            test::require(image.memory.read16(data, 0) == x &&
                              image.memory.read16(data + 2, 0) == y &&
                              image.memory.read16(data + 4, 0) == (down ? 1 : 0) &&
                              image.memory.read16(data + 6, 0) == (down ? 0 : 3),
                          "VPADRead carries position, contact and validity to each touch slot");
        }
    };
    cafe.queue_vpad_touch(100, 400, true, false);
    cafe.queue_vpad_touch(100, 400, false, false);
    expect_sample(100, 400, true);
    expect_sample(100, 400, false);

    cafe.queue_vpad_touch(200, 600, true, false);
    cafe.queue_vpad_touch(210, 650, true, true);
    cafe.queue_vpad_touch(220, 700, true, true);
    cafe.queue_vpad_touch(230, 720, false, false);
    expect_sample(200, 600, true);
    expect_sample(220, 700, true);
    expect_sample(230, 720, false);

    cafe.queue_vpad_touch(120, 400, true, false);
    expect_sample(120, 400, true);
    expect_sample(120, 400, true);
    cafe.queue_vpad_touch(130, 450, true, true);
    cafe.cancel_vpad_touch();
    expect_sample(120, 400, false);

    nwii::runtime::VpadInput hardware;
    hardware.touch = {3300, 2700, true};
    cafe.set_vpad_input(hardware);
    expect_sample(3300, 2700, true);
    cafe.queue_vpad_touch(200, 600, true, false);
    cafe.queue_vpad_touch(220, 700, true, true);
    cafe.queue_vpad_touch(230, 720, false, false);
    expect_sample(200, 600, true);
    expect_sample(220, 700, true);
    expect_sample(230, 720, false);
    expect_sample(3300, 2700, true);

    cafe.set_vpad_input({});
    expect_sample(3300, 2700, false);
}

void test_vpad_touch_ring_overflow_cancel_and_threads() {
    auto image = make_image();
    CafeRuntime cafe(image);
    Executor executor(image);
    cafe.register_imports(executor);
    const auto read_x = [&]() {
        CPUContext cpu;
        cpu.pc = kVpadRead;
        cpu.lr = kReturn;
        cpu.gpr[3] = 0;
        cpu.gpr[4] = kData;
        cpu.gpr[5] = 1;
        executor.run(cpu, 1);
        return image.memory.read16(kData + 0x52, 0);
    };
    // Idle polls keep the held sample (lock-free path).
    test::require(read_x() == 0 && read_x() == 0, "idle poll reads the neutral sample");
    // Ninth distinct event overflows: the backlog drops, the newest is kept.
    for (uint16_t i = 1; i <= 9; ++i) {
        cafe.queue_vpad_touch(i, 10, i % 2 != 0, false);
    }
    test::require(read_x() == 9, "overflowing the ring resumes with the newest event");
    test::require(read_x() == 9, "drained ring holds the last sample");
    // Cancel drops queued events, a later event still wins over the cancel.
    cafe.queue_vpad_touch(50, 10, true, false);
    cafe.cancel_vpad_touch();
    cafe.queue_vpad_touch(60, 10, true, false);
    test::require(read_x() == 60, "an event queued after cancel is delivered");
    // Producer and consumer on different threads: positions never go backwards
    // and the final state is the last event (no crash, no torn queue).
    std::atomic<bool> done{false};
    std::thread producer([&] {
        for (uint16_t i = 100; i < 3100; ++i) {
            cafe.queue_vpad_touch(i, 10, true, i % 3 == 0);
            if (i % 7 == 0) cafe.cancel_vpad_touch();
        }
        done = true;
    });
    uint16_t last = 0;
    bool monotonic = true;
    while (!done) {
        const uint16_t x = read_x();
        if (x >= 100 && x < last) monotonic = false;
        if (x >= 100) last = x;
    }
    producer.join();
    cafe.queue_vpad_touch(4000, 10, true, false);
    test::require(monotonic, "concurrent touch positions never go backwards");
    uint16_t got = 0;
    for (int i = 0; i < 16 && got != 4000; ++i) got = read_x();  // drain any backlog (FIFO)
    test::require(got == 4000, "final event is delivered after the race");
}

void test_vpad_touch_calibration_matches_drc_resolution() {
    auto image = make_image();
    image.memory.write16(kData + 0x80, 4095, 0);
    image.memory.write16(kData + 0x82, 0, 0);
    image.memory.write16(kData + 0x84, 1, 0);
    image.memory.write16(kData + 0x86, 0, 0);
    CafeRuntime cafe(image);
    Executor executor(image);
    cafe.register_imports(executor);
    CPUContext cpu;
    cpu.pc = kVpadCalibrateTouch;
    cpu.lr = kReturn;
    cpu.gpr[3] = 0;
    cpu.gpr[4] = kData;
    cpu.gpr[5] = kData + 0x80;

    const auto stop = executor.run(cpu, 1);
    test::require(stop.category == StopCategory::instruction_budget &&
                      cpu.pc == kReturn &&
                      image.memory.read16(kData, 0) == 1279 &&
                      image.memory.read16(kData + 2, 0) == 720 &&
                      image.memory.read16(kData + 4, 0) == 1 &&
                      image.memory.read16(kData + 6, 0) == 0,
                  "VPAD touch calibration scales to 1280x720");
}

void test_final_mix_capture_interleaves_guest_stereo() {
    auto image = make_image();
    image.memory.map(0x0101D000, 0x3000, {true, true, false});
    CafeRuntime cafe(image);
    image.memory.write32(0x0101D100, 0xFFFF8000, 0);
    image.memory.write32(0x0101D100 + 144 * 4, 0x00007FFF, 0);

    cafe.capture_audio_frame(0x0101D000);
    std::array<int16_t, CafeRuntime::kAudioFrameSamples> samples{};
    test::require(
        cafe.pop_audio_frame(samples) && samples[0] == INT16_MIN &&
            samples[1] == INT16_MAX &&
            image.memory.read32(0x0101D100, 0) == 0 &&
            image.memory.read32(0x0101D100 + 144 * 4, 0) == 0 &&
            !cafe.pop_audio_frame(samples),
        "AX final mix capture interleaves stereo and clears guest buffers");
}

void test_ax_voice_mixes_pcm16_into_final_output() {
    for (bool bulk : {false, true}) {
    constexpr uint32_t acquire = 0xC0001040;
    constexpr uint32_t set_offsets = 0xC0001044;
    constexpr uint32_t set_mix = 0xC0001048;
    constexpr uint32_t set_ve = 0xC000104C;
    constexpr uint32_t set_state = 0xC0001050;
    auto image = make_image();
    image.memory.map(0x01000000, 0x20000, {true, true, false});
    image.imports.emplace(
        acquire, nwii::runtime::ImportTarget{"snd_core", "AXAcquireVoiceEx"});
    image.imports.emplace(
        set_offsets,
        nwii::runtime::ImportTarget{"snd_core", "AXSetVoiceOffsets"});
    image.imports.emplace(
        set_mix,
        nwii::runtime::ImportTarget{"snd_core", "AXSetVoiceDeviceMix"});
    image.imports.emplace(set_ve,
                          nwii::runtime::ImportTarget{"snd_core",
                                                      "AXSetVoiceVe"});
    image.imports.emplace(
        set_state,
        nwii::runtime::ImportTarget{"snd_core", "AXSetVoiceState"});
    CafeRuntime cafe(image);
    cafe.set_audio_bulk(bulk);
    Executor executor(image);
    cafe.register_imports(executor);
    CPUContext cpu;
    cpu.lr = kReturn;
    const auto call = [&](uint32_t function,
                          std::initializer_list<uint32_t> arguments) {
        std::fill(cpu.gpr.begin() + 3, cpu.gpr.end(), 0);
        std::copy(arguments.begin(), arguments.end(), cpu.gpr.begin() + 3);
        cpu.pc = function;
        const auto stop = executor.run(cpu, cpu.instruction_count + 1);
        test::require(stop.category == StopCategory::instruction_budget,
                      "AX voice call returns");
        return cpu.gpr[3];
    };

    image.memory.write16(kData, 1000, 0);
    image.memory.write16(kData + 2, static_cast<uint16_t>(-1000), 0);
    image.memory.write16(kData + 4, 2000, 0);
    image.memory.write16(kData + 6, static_cast<uint16_t>(-2000), 0);
    constexpr uint32_t offsets = kData + 0x100;
    image.memory.write16(offsets, 0x0A, 0);
    image.memory.write32(offsets + 8, 3, 0);
    image.memory.write32(offsets + 0x10, kData, 0);
    constexpr uint32_t mix = kData + 0x120;
    image.memory.write16(mix, 0x8000, 0);
    image.memory.write16(mix + 0x10, 0x8000, 0);
    constexpr uint32_t ve = kData + 0x190;
    image.memory.write16(ve, 0x8000, 0);

    const uint32_t voice = call(acquire, {31, 0, 0});
    test::require(voice != 0, "AXAcquireVoiceEx returns a voice");
    call(set_offsets, {voice, offsets});
    call(set_mix, {voice, 0, 0, mix});
    call(set_ve, {voice, ve});
    call(set_state, {voice, 1});
    cafe.prepare_audio_frame(0x0101D000);
    cafe.capture_audio_frame(0x0101D000);

    std::array<int16_t, CafeRuntime::kAudioFrameSamples> samples{};
    test::require(cafe.pop_audio_frame(samples) && samples[0] == 1000 &&
                      samples[1] == 1000 && samples[2] == -1000 &&
                      samples[3] == -1000,
                  "AX PCM16 voice is mixed to host stereo");
    }
}


// Queue another allocation while the current stream block is still playing,
// then update its end/next-loop addresses after the handoff, as Color Splash
// does. Covers PCM16 sample, PCM8 byte and ADPCM nibble address units.
void test_ax_streaming_loop_preserves_current_buffer() {
    for (uint16_t format : {uint16_t{10}, uint16_t{25}, uint16_t{0}}) {
        auto image = make_image();
        image.memory.map(0x01000000, 0x20000, {true, true, false});
        constexpr uint32_t a = kData + 0x1000, b = kData + 0x2000;
        image.memory.map(a, 0x2000, {true, true, false});
        constexpr uint32_t api = 0xC0001100;
        const char* names[] = {"AXAcquireVoiceEx", "AXSetVoiceOffsets",
            "AXSetVoiceDeviceMix", "AXSetVoiceVe", "AXSetVoiceState",
            "AXSetVoiceLoopOffsetEx", "AXSetVoiceEndOffsetEx",
            "AXGetVoiceCurrentOffsetEx", "AXGetVoiceLoopCount", "AXSetVoiceSamplesAddr",
            "AXGetVoiceOffsets", "AXSetVoiceEndOffset", "AXSetVoiceLoopOffset"};
        for (uint32_t i = 0; i < std::size(names); ++i)
            image.imports.emplace(api + i * 4, nwii::runtime::ImportTarget{"snd_core", names[i]});
        CafeRuntime cafe(image); Executor executor(image); cafe.register_imports(executor);
        CPUContext cpu; cpu.lr = kReturn;
        const auto call = [&](uint32_t index, std::initializer_list<uint32_t> arguments) {
            std::fill(cpu.gpr.begin() + 3, cpu.gpr.end(), 0);
            std::copy(arguments.begin(), arguments.end(), cpu.gpr.begin() + 3);
            cpu.pc = api + index * 4;
            const auto stop = executor.run(cpu, cpu.instruction_count + 1);
            if (stop.category != StopCategory::instruction_budget)
                std::fprintf(stderr, "stream API index=%u format=%u reason=%s\n", index, format, stop.reason.c_str());
            test::require(stop.category == StopCategory::instruction_budget,
                "streaming AX API returns");
            return cpu.gpr[3];
        };
        const uint32_t start = format == 0 ? 2 : 0, end = format == 0 ? 447 : 391;
        const int16_t av = format == 10 ? 1000 : format == 25 ? 256 : 1;
        const int16_t bv = av * 2;
        for (uint32_t i = 0; i < 392; ++i) {
            if (format == 10) {
                image.memory.write16(a + i * 2, av, 0); image.memory.write16(b + i * 2, bv, 0);
            } else if (format == 25) {
                image.memory.write8(a + i, 1, 0); image.memory.write8(b + i, 2, 0);
            }
        }
        if (format == 0) for (uint32_t i = 0; i < 28 * 8; ++i) {
            image.memory.write8(a + i, i % 8 == 0 ? 0 : 0x11, 0);
            image.memory.write8(b + i, i % 8 == 0 ? 0 : 0x22, 0);
        }
        constexpr uint32_t offsets = kData, mix = kData + 0x40, ve = kData + 0xB0;
        image.memory.write16(offsets, format, 0); image.memory.write16(offsets + 2, 1, 0);
        image.memory.write32(offsets + 4, start, 0); image.memory.write32(offsets + 8, end, 0);
        image.memory.write32(offsets + 12, start, 0); image.memory.write32(offsets + 16, a, 0);
        image.memory.write16(mix, 0x8000, 0); image.memory.write16(ve, 0x8000, 0);
        const uint32_t voice = call(0, {31, 0, 0});
        call(1, {voice, offsets}); call(2, {voice, 0, 0, mix}); call(3, {voice, ve}); call(4, {voice, 1});
        const auto frame = [&] {
            cafe.prepare_audio_frame(0x0101D000); cafe.capture_audio_frame(0x0101D000);
            std::array<int16_t, CafeRuntime::kAudioFrameSamples> out{};
            test::require(cafe.pop_audio_frame(out), "stream frame captured"); return out;
        };
        const auto check = [&](const auto& out, uint32_t boundary, int16_t first, int16_t second) {
            for (uint32_t i = 0; i < 144; ++i)
                test::require(out[i * 2] == (i < boundary ? first : second) && out[i * 2 + 1] == 0,
                    "queued loop starts exactly at the old buffer end, without early switching or stale prefix");
        };
        check(frame(), 144, av, av);
        call(5, {voice, start, b});
        const uint32_t delta = format == 0 ? (b - a) * 2 : format == 10 ? (b - a) / 2 : b - a;
        const uint32_t position = format == 0 ? 166 : 144;
        test::require(call(7, {voice, b}) == position - delta,
            "current-offset Ex supports a supplied base ahead of the current block");
        // Same physical endpoint expressed using another allocation as reference.
        call(6, {voice, end - delta, b});
        call(10, {voice, kData + 0xC0});
        test::require(image.memory.read32(kData + 0xD0, 0) == a &&
            image.memory.read32(kData + 0xC4, 0) == start + delta &&
            image.memory.read32(kData + 0xC8, 0) == end &&
            image.memory.read32(kData + 0xCC, 0) == position &&
            image.memory.read32(voice + 0x44, 0) == a,
            "Ex setters preserve the API base and report independently addressed offsets");
        check(frame(), 144, av, av);
        check(frame(), 104, av, bv);
        test::require(call(7, {voice, b}) == (format == 0 ? 46u : 40u),
            "current-offset Ex reports position relative to supplied sample base");
        test::require(call(8, {voice}) == 1, "only one actual loop occurred");
        call(6, {voice, end, b}); call(12, {voice, start});
        call(9, {voice, b}); // A metadata base update must preserve playback addresses.
        check(frame(), 144, bv, bv); check(frame(), 144, bv, bv);
        check(frame(), 64, bv, av);
        test::require(call(8, {voice}) == 2, "stream can loop back to a lower allocation");
    }
}

} // namespace

// wwhd8: NWIIU_PAD_SCRIPT "LS:<x>:<y>" lines drive the VPAD left stick (the
// script is parsed once per process, so main() writes it before any VPADRead).
void test_vpad_scripted_left_stick() {
    auto image = make_image();
    CafeRuntime cafe(image);
    Executor executor(image);
    cafe.register_imports(executor);
    CPUContext cpu;
    cpu.lr = kReturn;
    cpu.gpr[3] = 0;
    cpu.gpr[4] = kData;
    cpu.gpr[5] = 1;
    cpu.gpr[6] = kData + 0x100;
    cpu.pc = kVpadRead;
    executor.run(cpu, 1);
    test::require(image.memory.read32(kData + 0x0C, 0) == 0x3F000000u &&
                      image.memory.read32(kData + 0x10, 0) == 0xBF800000u,
                  "scripted LS:0.5:-1 sets lStick (0.5, -1.0), no buttons");
    test::require(image.memory.read32(kData, 0) == 0,
                  "stick line does not press buttons; later button line not yet active");
}

void test_vpad_script_only(bool active) {
    auto image = make_image();
    CafeRuntime cafe(image);
    Executor executor(image);
    cafe.register_imports(executor);
    cafe.set_vpad_buttons(0x4000);
    cafe.set_vpad_sticks(1.f, 1.f, -1.f, 1.f);
    cafe.queue_vpad_touch(100, 400, true, false);
    CPUContext cpu;
    cpu.lr = kReturn;
    cpu.pc = kVpadRead;
    cpu.gpr[3] = 0;
    cpu.gpr[4] = kData;
    cpu.gpr[5] = 1;
    cpu.gpr[6] = kData + 0x100;
    executor.run(cpu, 1);
    test::require(image.memory.read32(kData, 0) == (active ? 0x8000u : 0u),
                  "script-only input excludes live buttons and preserves scripted buttons");
    test::require(image.memory.read32(kData + 0x0C, 0) == (active ? 0x3F000000u : 0u) &&
                      image.memory.read32(kData + 0x10, 0) == (active ? 0xBF800000u : 0u) &&
                      image.memory.read32(kData + 0x14, 0) == 0 &&
                      image.memory.read32(kData + 0x18, 0) == 0,
                  "script-only input excludes live sticks, including outside script intervals");
    test::require(image.memory.read16(kData + 0x56, 0) == 0 &&
                      image.memory.read16(kData + 0x58, 0) == 3,
                  "script-only input excludes live touch");
}

int main(int argc, char** argv) {
    const bool script_only = argc == 2;
    const bool active = script_only && std::string_view(argv[1]) == "--script-only-active";
    const char* script_path = script_only ?
        (active ? "cafe_runtime_script_active.tmp" : "cafe_runtime_script_idle.tmp") :
        "cafe_runtime_pad_script.tmp";
    {
        std::FILE* f = std::fopen(script_path, "w");
        std::fputs(script_only ? (active ? "0 LS:0.5:-1.0 1\n0 A 1\n" :
                                         "7 LS:0.5:-1.0 1\n7 A 1\n") :
                               "0 LS:0.5:-1.0 1\n7 A 4\n", f);
        std::fclose(f);
        setenv("NWIIU_PAD_SCRIPT", script_path, 1);
    }
    if (script_only) {
        setenv("NWIIU_PAD_SCRIPT_ONLY", "1", 1);
        test_vpad_script_only(active);
        return 0;
    }
    test_exact_routing_and_captured_state();
    test_lzma_dictionary_streams();
    test_exact_mismatches_and_missing_import();
    test_duplicate_registration_rejected();
    test_fault_and_exit_preserved();
    test_ax_init_returns_to_guest();
    test_ax_user_protection_tracks_nesting();
    test_vpad_read_reports_disconnected_controller();
    test_vpad_read_reports_host_button_transitions();
    test_vpad_read_reports_live_sticks_and_release();
    test_vpad_scripted_left_stick();
    test_vpad_touch_preserves_edges_and_latest_drag_point();
    test_vpad_touch_ring_overflow_cancel_and_threads();
    test_vpad_touch_calibration_matches_drc_resolution();
    test_final_mix_capture_interleaves_guest_stereo();
    test_ax_voice_mixes_pcm16_into_final_output();
    test_ax_streaming_loop_preserves_current_buffer();
}

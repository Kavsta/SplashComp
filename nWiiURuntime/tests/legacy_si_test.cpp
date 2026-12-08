// tphd-render 2026-12-08 NWIIU_SI_MODEL: the legacy GameCube serial interface
// behind coreinit __OSReadRegister32Ex / __OSWriteRegister32Ex (interface 6).
// Twilight Princess HD's own SDK PAD library polls SISR; with every read = 0
// all four GameCube ports looked connected and the game drew its JUTProcBar
// debug meter (port 3 = debug pad). ctest runs this twice: legacy_si_test (gate
// on via ENVIRONMENT) and legacy_si_off_test (gate unset: reads stay 0, the
// Color Splash / WWHD behaviour).
#include "runtime/cafe_coreinit.h"
#include "runtime/legacy_si.h"
#include "runtime/machine.h"
#include "test_support.h"

#include <array>
#include <cstdint>
#include <cstdlib>

namespace {
using nwii::runtime::ExecutionImage;
using nwii::runtime::Machine;
namespace si = nwii::runtime::legacy_si;

constexpr uint32_t kReturn = 0x02000000;
constexpr uint32_t kImportBase = 0xC0001000;
constexpr uint32_t kRead = kImportBase;
constexpr uint32_t kWrite = kImportBase + 4;
// SDK PAD library values: SIPOLL with EN for channels 0..3 (bits 7..4),
// SISR NOREP bits of channels 0..3.
constexpr uint32_t kPollAllChannels = 0x00F0;
constexpr uint32_t kNorepAll = (1u << 27) | (1u << 19) | (1u << 11) | (1u << 3);

void test_bit_layout() {
    test::require(si::norep_bit(0) == 0x08000000u && si::norep_bit(1) == 0x00080000u &&
                      si::norep_bit(2) == 0x00000800u && si::norep_bit(3) == 0x00000008u &&
                      si::norep_bit(4) == 0,
                  "SISR NOREPn = bits 27/19/11/3 (Cemu HwReg SISR)");
    test::require(si::poll_enabled(0x80, 0) && !si::poll_enabled(0x80, 1) &&
                      si::poll_enabled(0x10, 3) && !si::poll_enabled(0x0F, 0) &&
                      !si::poll_enabled(0xFF, 4),
                  "SIPOLL EN bits 7..4 = channels 0..3, VBCPY bits ignored");
    // The guest's per-channel test (Twilight Princess HD 0x02C35570..): (SISR >>
    // (24 - 8 * chan)) & 8 = NOREP of that channel.
    for (uint32_t c = 0; c < 4; ++c) {
        test::require(((si::norep_bit(c) >> (24 - 8 * c)) & 8u) == 8u,
                      "NOREPn lands on bit 3 of the channel byte the PAD library reads");
    }
    test::require(si::out_buffer_channel(0) == 0 && si::out_buffer_channel(3) == 1 &&
                      si::out_buffer_channel(9) == 3 && si::out_buffer_channel(1) == -1 &&
                      si::out_buffer_channel(12) == -1,
                  "SIxCOUTBUF at words 0/3/6/9");
    test::require(si::si_model_enabled("1") && !si::si_model_enabled("0") &&
                      !si::si_model_enabled("") && !si::si_model_enabled(nullptr),
                  "NWIIU_SI_MODEL parses like the other gates");
}

void test_model() {
    si::SiModel m;
    test::require(m.read(si::kRegStatus) == 0, "nothing polled: no channel reports");
    m.write(si::kRegPoll, 0x00A0 | 0x3);  // channels 0 and 2, VBCPY bits set
    test::require(m.read(si::kRegPoll) == 0xA3, "SIPOLL reads back");
    test::require(m.read(si::kRegStatus) == (si::norep_bit(0) | si::norep_bit(2)),
                  "polled channels report no response, the others nothing");
    m.write(si::kRegStatus, si::norep_bit(0));
    test::require(m.read(si::kRegStatus) == (si::norep_bit(0) | si::norep_bit(2)),
                  "clearing NOREP of a still-polled channel latches again on read (Cemu)");
    m.write(si::kRegPoll, 0);
    test::require(m.read(si::kRegStatus) == (si::norep_bit(0) | si::norep_bit(2)),
                  "a latched NOREP stays until the guest clears it");
    m.write(si::kRegStatus, si::norep_bit(0) | si::norep_bit(2) | 0x80000000u);
    test::require(m.read(si::kRegStatus) == 0, "cleared latches of unpolled channels stay 0");
    test::require(m.read(si::kRegComCsr) == 0, "SICOMCSR reads 0: TSTART never stays set");
    m.write(si::kRegComCsr, 0x80000001u);
    test::require(m.read(si::kRegComCsr) == 0, "a transfer start completes at once");
    m.write(3, 0x00400300u);
    test::require(m.read(3) == 0x00400300u && m.read(0) == 0,
                  "SI1COUTBUF keeps its command, SI0COUTBUF untouched");
    test::require(m.read(4) == 0 && m.read(5) == 0 && m.read(15) == 0,
                  "input buffers and SIEXILK read 0");
}

ExecutionImage make_image() {
    ExecutionImage image;
    image.stack_base = 0x4FF00000;
    image.stack_top = 0x50000000;
    image.memory.map(kReturn, 0x20, {true, false, true},
                     {reinterpret_cast<const uint8_t*>(
                          "\x60\0\0\0\x60\0\0\0\x60\0\0\0\x60\0\0\0"
                          "\x4E\x80\0\x20\x60\0\0\0\x60\0\0\0\x60\0\0\0"),
                      0x20});
    image.imports.emplace(
        kRead, nwii::runtime::ImportTarget{"coreinit", "__OSReadRegister32Ex"});
    image.imports.emplace(
        kWrite, nwii::runtime::ImportTarget{"coreinit", "__OSWriteRegister32Ex"});
    return image;
}

uint32_t invoke(Machine& machine, uint32_t address, uint32_t r3, uint32_t r4,
                uint32_t r5 = 0) {
    auto& cpu = machine.main_context();
    cpu.running = true;
    cpu.pc = address;
    cpu.lr = kReturn;
    cpu.gpr[3] = r3;
    cpu.gpr[4] = r4;
    cpu.gpr[5] = r5;
    machine.run(1, 1);
    return cpu.gpr[3];
}

void test_handlers(bool on) {
    auto image = make_image();
    Machine machine(image);
    // the SDK PAD library: enable polling of all four ports, then read SISR
    invoke(machine, kWrite, si::kInterfaceSi, si::kRegPoll, kPollAllChannels);
    const uint32_t sisr = invoke(machine, kRead, si::kInterfaceSi, si::kRegStatus);
    const uint32_t comcsr = invoke(machine, kRead, si::kInterfaceSi, si::kRegComCsr);
    // interface 3 (ACR / VI) is not modelled either way
    invoke(machine, kWrite, 3, 2, 0x1234);
    const uint32_t vi = invoke(machine, kRead, 3, 2);
    test::require(comcsr == 0 && vi == 0, "SICOMCSR and other interfaces read 0");
    if (!on) {
        test::require(sisr == 0,
                      "without NWIIU_SI_MODEL every register reads 0 (ports look connected)");
        return;
    }
    test::require(sisr == kNorepAll,
                  "NWIIU_SI_MODEL: every polled GameCube port reports no controller");
    invoke(machine, kWrite, si::kInterfaceSi, si::kRegPoll, 0);
    invoke(machine, kWrite, si::kInterfaceSi, si::kRegStatus, kNorepAll);
    test::require(invoke(machine, kRead, si::kInterfaceSi, si::kRegStatus) == 0,
                  "polling off + NOREP cleared: SISR reads 0");
    test::require(invoke(machine, kRead, 7, si::kRegStatus) == 0,
                  "only interface 6 is the serial interface");
}
}  // namespace

int main() {
    test_bit_layout();
    test_model();
    const char* gate = std::getenv("NWIIU_SI_MODEL");
    test_handlers(gate != nullptr && gate[0] == '1');
    return 0;
}

// NWIIU_STUB_MISSING_HLE (tphd 2026-12-07): bring-up aid. Off, a call to an
// import without a handler stops with missing_hle; on, it returns 0 in r3
// through LR so one run lists every missing import a title reaches.
#include "runtime/cafe_runtime.h"
#include "runtime/executor.h"
#include "test_support.h"

#include <cstdint>
#include <cstdlib>

namespace {
using nwii::runtime::CPUContext;
using nwii::runtime::CafeRuntime;
using nwii::runtime::ExecutionImage;
using nwii::runtime::Executor;
using nwii::runtime::StopCategory;

constexpr uint32_t kReturn = 0x02000000;
constexpr uint32_t kImport = 0xC0000000;

ExecutionImage make_image() {
    ExecutionImage image;
    const uint8_t blr[4] = {0x4E, 0x80, 0x00, 0x20};
    image.memory.map(kReturn, 4, {true, false, true}, blr);
    image.imports.emplace(
        kImport, nwii::runtime::ImportTarget{"nn_unknown", "NoSuchImport"});
    return image;
}

StopCategory call_missing(ExecutionImage& image, CPUContext& cpu) {
    CafeRuntime cafe(image);
    Executor executor(image);
    cafe.register_imports(executor);
    cpu.pc = kImport;
    cpu.lr = kReturn;
    cpu.gpr[3] = 0x1234;
    return executor.run(cpu, cpu.instruction_count + 1).category;
}

void test_missing_import_stops_by_default() {
    unsetenv("NWIIU_STUB_MISSING_HLE");
    auto image = make_image();
    CPUContext cpu;
    test::require(call_missing(image, cpu) == StopCategory::missing_hle,
                  "missing import stops without the bring-up stub");
}

void test_stub_returns_zero_through_lr() {
    setenv("NWIIU_STUB_MISSING_HLE", "1", 1);
    auto image = make_image();
    CPUContext cpu;
    const auto category = call_missing(image, cpu);
    test::require(category == StopCategory::instruction_budget &&
                      cpu.pc == kReturn && cpu.gpr[3] == 0,
                  "stubbed missing import returns 0 through LR");
    setenv("NWIIU_STUB_MISSING_HLE", "0", 1);
    auto off = make_image();
    CPUContext off_cpu;
    test::require(call_missing(off, off_cpu) == StopCategory::missing_hle,
                  "NWIIU_STUB_MISSING_HLE=0 keeps the stop");
    unsetenv("NWIIU_STUB_MISSING_HLE");
}
} // namespace

int main() {
    test_missing_import_stops_by_default();
    test_stub_returns_zero_through_lr();
}

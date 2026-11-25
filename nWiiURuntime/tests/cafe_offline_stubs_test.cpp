// Offline stubs reached by Wind Waker HD during boot (synthetic images only).
#include "runtime/cafe_runtime.h"
#include "runtime/executor.h"
#include "test_support.h"

#include <cstdint>
#include <iterator>
#include <string_view>

namespace {
using nwii::runtime::CPUContext;
using nwii::runtime::CafeRuntime;
using nwii::runtime::ExecutionImage;
using nwii::runtime::Executor;
using nwii::runtime::StopCategory;

constexpr uint32_t kReturn = 0x02000000;
constexpr uint32_t kData = 0x10000000;
constexpr uint32_t kBase = 0xC0000000;

struct Stub {
    const char* module;
    const char* symbol;
};
constexpr Stub kStubs[] = {
    {"snd_core", "AXSetDeviceUpsampleStage"},
    {"sndcore2", "AXSetDeviceUpsampleStage"},
    {"vpadbase", "VPADBASEGetHeadphoneStatus"},
    {"padscore", "WPADControlMotor"},
    {"padscore", "WPADGetBatteryLevel"},
    {"padscore", "WPADProbe"},
    {"coreinit", "ENVGetEnvironmentVariable"},
    {"coreinit", "OSDynLoad_Release"},
    {"sysapp", "SYSLaunchAccount"},
    {"sysapp", "SYSLaunchSettings"},
    {"nn_act", "GetPrincipalId__Q2_2nn3actFv"},
    {"nn_olv", "Cancel__Q2_2nn3olvFv"},
    {"nn_olv", "SetFlags__Q3_2nn3olv25DownloadPostDataListParamFUi"},
    {"nn_olv", "UploadPostDataByPostApp__Q2_2nn3olvFPCQ3_2nn3olv28"
               "UploadPostDataByPostAppParam"},
};

uint32_t import_address(size_t index) {
    return kBase + static_cast<uint32_t>(index) * 8;
}

void run_import(Executor& executor, CPUContext& cpu, uint32_t import) {
    cpu.pc = import;
    cpu.lr = kReturn;
    const auto stop = executor.run(cpu, cpu.instruction_count + 1);
    test::require(stop.category == StopCategory::instruction_budget &&
                      cpu.pc == kReturn,
                  "stub returns through LR");
}

void test_offline_stubs() {
    ExecutionImage image;
    const uint8_t blr[4] = {0x4E, 0x80, 0x00, 0x20};
    image.memory.map(kReturn, 4, {true, false, true}, blr);
    image.memory.map(kData, 0x100, {true, true, false});
    for (size_t i = 0; i < std::size(kStubs); ++i) {
        image.imports.emplace(
            import_address(i),
            nwii::runtime::ImportTarget{kStubs[i].module, kStubs[i].symbol});
    }
    CafeRuntime cafe(image);
    Executor executor(image);
    cafe.register_imports(executor);
    CPUContext cpu;

    auto call = [&](const char* symbol) {
        for (size_t i = 0; i < std::size(kStubs); ++i) {
            if (std::string_view(kStubs[i].symbol) == symbol) {
                run_import(executor, cpu, import_address(i));
                return;
            }
        }
        test::require(false, "stub under test is in the table");
    };

    cpu.gpr[3] = 7;
    call("AXSetDeviceUpsampleStage");
    test::require(cpu.gpr[3] == 0, "snd_core upsample stage is registered");

    cpu.gpr[3] = 1;
    call("VPADBASEGetHeadphoneStatus");
    test::require(cpu.gpr[3] == 0, "no headphones");

    cpu.gpr[3] = 0;
    cpu.gpr[4] = kData;
    call("WPADProbe");
    test::require(cpu.gpr[3] == 0xFFFFFFFFu &&
                      image.memory.read32(kData, 0) == 0xFFu,
                  "WPADProbe reports no controller");

    image.memory.write8(kData + 0x10, 'x', 0);
    cpu.gpr[3] = kData + 0x40;
    cpu.gpr[4] = kData + 0x10;
    cpu.gpr[5] = 8;
    call("ENVGetEnvironmentVariable");
    test::require(cpu.gpr[3] == 0 && image.memory.read8(kData + 0x10, 0) == 0,
                  "environment is empty and the buffer is terminated");

    cpu.gpr[3] = 5;
    call("SetFlags__Q3_2nn3olv25DownloadPostDataListParamFUi");
    test::require(cpu.gpr[3] == 0, "olv setters are inert");

    call("UploadPostDataByPostApp__Q2_2nn3olvFPCQ3_2nn3olv28"
         "UploadPostDataByPostAppParam");
    test::require(cpu.gpr[3] != 0, "olv uploads fail offline");

    call("GetPrincipalId__Q2_2nn3actFv");
    test::require(cpu.gpr[3] == 0, "no principal id");
}
} // namespace

int main() { test_offline_stubs(); }

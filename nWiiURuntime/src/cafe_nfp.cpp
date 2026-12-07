#include "runtime/cafe_nfp.h"

#include "runtime/cafe_runtime.h"
#include "runtime/execution_image.h"
#include "runtime/memory.h"

namespace nwii::runtime {

CafeNfp::CafeNfp(ExecutionImage& image) : memory_(image.memory) {}

void CafeNfp::register_handlers(CafeRuntime& runtime) {
    const auto result = [](CPUContext& cpu, uint32_t value) {
        cpu.gpr[3] = value;
        return HleAction::return_to_lr;
    };
    runtime.register_handler(
        "nn_nfp", "Initialize__Q2_2nn3nfpFv",
        [this, result](CPUContext& cpu, GuestMemory&) {
            state_.initialized = true;
            return result(cpu, kNfpResultSuccess);
        });
    runtime.register_handler(
        "nn_nfp", "Finalize__Q2_2nn3nfpFv",
        [this, result](CPUContext& cpu, GuestMemory&) {
            state_ = NfpState{};
            return result(cpu, kNfpResultSuccess);
        });
    // The events are OSEvent* the title waits on; they are recorded and never
    // signalled (no tag is ever presented).
    runtime.register_handler(
        "nn_nfp", "SetActivateEvent__Q2_2nn3nfpFP7OSEvent",
        [this, result](CPUContext& cpu, GuestMemory&) {
            if (!state_.initialized) {
                return result(cpu, kNfpResultNotInitialized);
            }
            state_.activate_event = cpu.gpr[3];
            return result(cpu, kNfpResultSuccess);
        });
    runtime.register_handler(
        "nn_nfp", "SetDeactivateEvent__Q2_2nn3nfpFP7OSEvent",
        [this, result](CPUContext& cpu, GuestMemory&) {
            if (!state_.initialized) {
                return result(cpu, kNfpResultNotInitialized);
            }
            state_.deactivate_event = cpu.gpr[3];
            return result(cpu, kNfpResultSuccess);
        });
    runtime.register_handler(
        "nn_nfp", "StartDetection__Q2_2nn3nfpFv",
        [this, result](CPUContext& cpu, GuestMemory&) {
            if (!state_.initialized) {
                return result(cpu, kNfpResultNotInitialized);
            }
            state_.detecting = true;
            return result(cpu, kNfpResultSuccess);
        });
    runtime.register_handler(
        "nn_nfp", "StopDetection__Q2_2nn3nfpFv",
        [this, result](CPUContext& cpu, GuestMemory&) {
            if (!state_.initialized) {
                return result(cpu, kNfpResultNotInitialized);
            }
            state_.detecting = false;
            return result(cpu, kNfpResultSuccess);
        });
    // Unmount is the cleanup path after a tag leaves; with nothing mounted it
    // is harmless, so it succeeds once the library is initialised.
    runtime.register_handler(
        "nn_nfp", "Unmount__Q2_2nn3nfpFv",
        [this, result](CPUContext& cpu, GuestMemory&) {
            return result(cpu, state_.initialized ? kNfpResultSuccess
                                                  : kNfpResultNotInitialized);
        });
    // Everything that needs a mounted tag.
    for (const char* symbol :
         {"Mount__Q2_2nn3nfpFv", "Flush__Q2_2nn3nfpFv",
          "GetTagInfo__Q2_2nn3nfpFPQ3_2nn3nfp7TagInfo",
          "GetNfpCommonInfo__Q2_2nn3nfpFPQ3_2nn3nfp10CommonInfo",
          "GetNfpRegisterInfo__Q2_2nn3nfpFPQ3_2nn3nfp12RegisterInfo",
          "OpenApplicationArea__Q2_2nn3nfpFUi",
          "ReadApplicationArea__Q2_2nn3nfpFPvUi",
          "WriteApplicationArea__Q2_2nn3nfpFPCvUiRCQ3_2nn3nfp5TagId",
          "CreateApplicationArea__Q2_2nn3nfpFRCQ3_2nn3nfp25ApplicationAreaCreateInfo"}) {
        runtime.register_handler(
            "nn_nfp", symbol, [this, result](CPUContext& cpu, GuestMemory&) {
                return result(cpu, state_.initialized ? kNfpResultNoTag
                                                      : kNfpResultNotInitialized);
            });
    }
    // The amiibo settings applet cannot be launched here, and with no system
    // arguments there is no result to read back.
    runtime.register_handler(
        "nn_nfp",
        "SwitchToAmiiboSettings__Q2_2nn3nfpFRCQ3_2nn3nfp20AmiiboSettingsArgsInPCcUi",
        [result](CPUContext& cpu, GuestMemory&) {
            return result(cpu, kNfpResultInvalidState);
        });
    runtime.register_handler(
        "nn_nfp",
        "GetAmiiboSettingsResult__Q2_2nn3nfpFPQ3_2nn3nfp20AmiiboSettingsResultRC15SysArgDataBlock",
        [result](CPUContext& cpu, GuestMemory&) {
            return result(cpu, kNfpResultInvalidState);
        });
    // The two InitializeXxx helpers zero-fill a title-owned struct whose size
    // is not known here; the title fills every field it uses afterwards, so
    // they are deliberate no-ops.
    for (const char* symbol :
         {"InitializeCreateInfo__Q2_2nn3nfpFPQ3_2nn3nfp25ApplicationAreaCreateInfo",
          "InitializeAmiiboSettingsArgsIn__Q2_2nn3nfpFPQ3_2nn3nfp20AmiiboSettingsArgsIn"}) {
        runtime.register_handler(
            "nn_nfp", symbol, [](CPUContext&, GuestMemory&) {
                return HleAction::return_to_lr;
            });
    }
    // GetErrorCode(const nn::Result&): 0 for success, else a stable code in
    // the amiibo error-viewer range (163-xxxx).
    runtime.register_handler(
        "nn_nfp", "GetErrorCode__Q2_2nn3nfpFRCQ2_2nn6Result",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t value = memory_.read32(cpu.gpr[3], cpu.pc);
            cpu.gpr[3] = static_cast<int32_t>(value) >= 0
                             ? 0
                             : 1630000 + (value & 0xFFF);
            return HleAction::return_to_lr;
        });
}
} // namespace nwii::runtime

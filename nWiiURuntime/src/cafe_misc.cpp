#include "runtime/cafe_misc.h"

#include "runtime/cafe_runtime.h"

namespace nwii::runtime {

void CafeMisc::register_handlers(CafeRuntime& runtime) {
    // sysapp. A normal launch carries no system arguments and the HOME-menu
    // e-manual cannot be opened from this runtime; both report failure so the
    // title carries on instead of waiting for a process switch that never
    // comes.
    runtime.register_handler(
        "sysapp", "SYSGetArguments", [](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = kSysNotAvailable;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "sysapp", "SYSSwitchToEManual", [this](CPUContext& cpu, GuestMemory&) {
            ++state_.emanual_requests;
            cpu.gpr[3] = kSysNotAvailable;
            return HleAction::return_to_lr;
        });

    // nlibcurl: initialising the library succeeds (CURLE_OK); no network
    // transfer is ever possible, so the easy-handle calls are not provided.
    runtime.register_handler(
        "nlibcurl", "curl_global_init", [this](CPUContext& cpu, GuestMemory&) {
            ++state_.curl_global_init_calls;
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });

    // vpad settings: recorded per channel (0 = GamePad, 1 = second pad).
    const auto channel = [this](uint32_t index) -> MiscState::VpadChannel* {
        return index < state_.vpad.size() ? &state_.vpad[index] : nullptr;
    };
    runtime.register_handler(
        "vpad", "VPADEnableGyroZeroPlay",
        [this, channel](CPUContext& cpu, GuestMemory&) {
            if (auto* pad = channel(cpu.gpr[3])) {
                pad->gyro_zero_play = (cpu.gpr[4] & 0xFF) != 0;
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "vpad", "VPADSetGyroZeroPlayParam",
        [this, channel](CPUContext& cpu, GuestMemory&) {
            if (auto* pad = channel(cpu.gpr[3])) {
                pad->gyro_zero_play_param = cpu.gpr[4];
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "vpad", "VPADSetButtonProcMode",
        [this, channel](CPUContext& cpu, GuestMemory&) {
            if (auto* pad = channel(cpu.gpr[3])) {
                pad->button_proc_mode = cpu.gpr[4];
            }
            return HleAction::return_to_lr;
        });
}
} // namespace nwii::runtime

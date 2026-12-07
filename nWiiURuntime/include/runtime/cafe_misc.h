#pragma once

#include <array>
#include <cstdint>

namespace nwii::runtime {
class CafeRuntime;

// Small stateless-ish services of the "everything else" kind a title can pull
// in: sysapp (system arguments, e-manual), nlibcurl (global init) and the vpad
// gyro/button-processing setters. Observable settings are recorded so tests
// (and a future input layer) can read them back.
struct MiscState {
    struct VpadChannel {
        bool gyro_zero_play{};
        uint32_t gyro_zero_play_param{};  // guest pointer, recorded only
        uint32_t button_proc_mode{};
        bool operator==(const VpadChannel&) const = default;
    };
    std::array<VpadChannel, 2> vpad{};
    uint32_t curl_global_init_calls{};
    uint32_t emanual_requests{};

    bool operator==(const MiscState&) const = default;
};

// SYSGetArguments / SYSSwitchToEManual failure result (-1): the title was not
// launched with system arguments, and the e-manual cannot be opened.
inline constexpr uint32_t kSysNotAvailable = 0xFFFFFFFF;

class CafeMisc {
public:
    CafeMisc() = default;
    CafeMisc(const CafeMisc&) = delete;
    CafeMisc& operator=(const CafeMisc&) = delete;
    CafeMisc(CafeMisc&&) = delete;
    CafeMisc& operator=(CafeMisc&&) = delete;

    void register_handlers(CafeRuntime& runtime);
    const MiscState& state() const { return state_; }

private:
    MiscState state_;
};
} // namespace nwii::runtime

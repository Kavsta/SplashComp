#pragma once

// wwhd3 NWIIU_TV_SCAN_MODE: the TV scan mode GX2GetSystemTVScanMode reports.
// GX2TVScanMode (GX2 SDK / wut gx2/enum.h): 0 none, 1 576i, 2 480i, 3 480p,
// 4 720p, 6 1080i, 7 1080p. The runtime always answered 3 (480p, although its
// comment said 720p); Wind Waker HD then renders its TV picture at 1280x720,
// where Cemu (which reports 1080p) gets 1920x1080. Default stays 3 so titles
// validated on it (Color Splash shipped lists) keep their render sizes.
//   NWIIU_TV_SCAN_MODE=480p|720p|1080i|1080p|<0..7>   (anything else = 3)

#include <cstdint>
#include <cstdlib>
#include <string_view>

namespace nwii::runtime {

inline constexpr uint32_t kTvScanModeLegacy = 3;

inline uint32_t tv_scan_mode_from(const char* value) {
    if (value == nullptr || value[0] == '\0') {
        return kTvScanModeLegacy;
    }
    const std::string_view v(value);
    if (v == "480p") return 3;
    if (v == "720p") return 4;
    if (v == "1080i") return 6;
    if (v == "1080p") return 7;
    if (v.size() == 1 && v[0] >= '0' && v[0] <= '7' && v[0] != '5') {
        return static_cast<uint32_t>(v[0] - '0');
    }
    return kTvScanModeLegacy;
}

}  // namespace nwii::runtime

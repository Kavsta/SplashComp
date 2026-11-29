#pragma once
#include "runtime/env_cache.h"
#include <chrono>
#include <cstdint>
namespace nwii::runtime::hle_time_profile {
inline bool enabled() {
    static const bool on = NWII_CACHED_GETENV("NWIIU_HLE_TIME_PROFILE") != nullptr;
    return on;
}
inline uint64_t now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
inline thread_local uint64_t held_ns{}, acquired_ns{};
inline thread_local bool holding{};
inline void acquired() {
    if (enabled()) { acquired_ns = now(); holding = true; }
}
inline void released() {
    if (enabled() && holding) { held_ns += now() - acquired_ns; holding = false; }
}
inline uint64_t ownership_time() {
    return held_ns + (holding ? now() - acquired_ns : 0);
}
} // namespace nwii::runtime::hle_time_profile

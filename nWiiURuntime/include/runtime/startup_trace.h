#pragma once

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace nwii::runtime::startup_trace {
using Clock = std::chrono::steady_clock;
inline bool enabled() {
    static const bool on = std::getenv("NWIIU_STARTUP_TRACE") != nullptr;
    return on;
}
inline double elapsed_ms() {
    static const auto origin = Clock::now();
    return std::chrono::duration<double, std::milli>(Clock::now() - origin).count();
}
// Emitted separately from FS_TRACE so profiling does not require verbose logs.
struct Operation {
    const std::string& name;
    Clock::time_point begin{};
    explicit Operation(const std::string& value) : name(value) {
        if (enabled()) { (void)elapsed_ms(); begin = Clock::now(); }
    }
    ~Operation() {
        if (!enabled()) return;
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
        if (ms >= 1.0 || name == "FSOpenFile") {
            std::fprintf(stderr, "STARTUP-FS t_ms=%.3f op=%s duration_ms=%.3f\n",
                         elapsed_ms(), name.c_str(), ms);
        }
    }
};
}

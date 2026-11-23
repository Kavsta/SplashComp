#pragma once

#include <cstdlib>

// getenv() walks environ under a process-wide lock. The runtime's diagnostic
// switches were read with it on per-block and per-store hot paths, which cost
// most of the single-thread CPU time and serialises host threads. The
// environment is not modified after start-up, so each literal name is read
// once per call site (thread-safe static initialisation).
#define NWII_CACHED_GETENV(name)                                               \
    ([]() -> const char* {                                                     \
        static const char* const nwii_cached_env_value = std::getenv(name);    \
        return nwii_cached_env_value;                                          \
    }())

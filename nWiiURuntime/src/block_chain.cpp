#include "runtime/block_chain.h"

#include <cstdlib>

namespace nwii::runtime {
namespace {
bool env_on(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr && value[0] != '\0' &&
           !(value[0] == '0' && value[1] == '\0');
}
bool env_set(const char* name) { return std::getenv(name) != nullptr; }
} // namespace

bool dispatch_diagnostics_enabled() {
    static const bool any =
        env_set("NWIIU_DISPATCH_RING") || env_set("NWIIU_WATCH_RANGE") ||
        env_set("NWIIU_OPEN_TRACE") || env_set("NWIIU_OPEN_PROFILE") ||
        env_on("NWIIU_PC_SAMPLE");
    return any;
}

bool g_block_chain =
    env_on("NWIIU_BLOCK_CHAIN") && !dispatch_diagnostics_enabled();

void set_block_chain(bool enabled) { g_block_chain = enabled; }
} // namespace nwii::runtime

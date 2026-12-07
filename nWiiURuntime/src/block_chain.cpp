#include "runtime/block_chain.h"
#include "runtime/block_chain_env.h"

#include "runtime/env_profile.h"

#include <cstdlib>

namespace nwii::runtime {
namespace {
bool value_on(const char* value) {
    return value != nullptr && value[0] != '\0' &&
           !(value[0] == '0' && value[1] == '\0');
}
bool env_on(const char* name) { return value_on(std::getenv(name)); }
bool env_set(const char* name) { return std::getenv(name) != nullptr; }
} // namespace

bool dispatch_diagnostics_enabled() {
    static const bool any =
        env_set("NWIIU_DISPATCH_RING") || env_set("NWIIU_WATCH_RANGE") ||
        env_set("NWIIU_OPEN_TRACE") || env_set("NWIIU_OPEN_PROFILE") ||
        env_on("NWIIU_PC_SAMPLE");
    return any;
}

bool block_chain_wanted(const char* block_chain, const char* profile) {
    if (block_chain != nullptr) return value_on(block_chain);
    if (profile == nullptr) return false;
    for (const auto& [key, value] : envprofile::profile_vars(profile)) {
        if (key == "NWIIU_BLOCK_CHAIN") return value_on(value.c_str());
    }
    return false;
}

// Constant-initialised (no bracket: empty); defined here, before g_block_chain,
// so the dynamic initialiser below is ordered after it within this unit.
ChainGate g_chain_gate{false, 0xFFFFFFFFu, 0u};

bool g_block_chain = block_chain_wanted(std::getenv("NWIIU_BLOCK_CHAIN"),
                                        std::getenv("NWIIU_PROFILE")) &&
                     !dispatch_diagnostics_enabled();

// g_chain_gate.enabled mirrors g_block_chain (--lean-guard tails read it).
[[maybe_unused]] static const bool g_chain_gate_init = (g_chain_gate.enabled = g_block_chain);

void set_block_chain(bool enabled) {
    g_block_chain = enabled;
    g_chain_gate.enabled = enabled;
}
} // namespace nwii::runtime

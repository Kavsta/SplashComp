#pragma once

// zgfx3 NWIIU_SAMPLER_INIT_DEFAULTS=1 (default off): GX2InitSampler also sets
// Z_FILTER = POINT (word0 bits 15-16), MIP_FILTER = POINT (bits 17-18) and
// TEX_ARRAY_OVERRIDE (bit 25), as Cemu's GX2_Texture.cpp GX2InitSampler does.
// The decaf-derived default leaves both filters at NONE: a sampler that is only
// initialised (GX2InitSamplerZMFilter never called) then samples level 0 only
// (our renderer maps MIP_FILTER NONE to max_lod = min_lod). Twilight Princess HD
// builds its GX samplers from such defaults: at chp4 swap 3600, 60 of 216 sampler
// slots differed from Cemu's draw log only in MIP_FILTER (ours 0, Cemu 1), plus
// the array-override bit on every sampler.

#include <atomic>
#include <cstdint>
#include <cstdlib>

namespace nwii::runtime {

inline std::atomic<int>& sampler_init_defaults_override() {
    static std::atomic<int> value{-1};
    return value;
}
inline void sampler_init_defaults_set_for_test(int value) {
    sampler_init_defaults_override().store(value);
}
inline bool sampler_init_defaults_enabled() {
    const int o = sampler_init_defaults_override().load();
    if (o >= 0) return o != 0;
    static const bool on = [] {
        const char* v = std::getenv("NWIIU_SAMPLER_INIT_DEFAULTS");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return on;
}

// word0 bits GX2InitSampler adds with the gate (Z_FILTER POINT, MIP_FILTER POINT,
// TEX_ARRAY_OVERRIDE); 0 with the gate off.
inline constexpr uint32_t sampler_init_default_bits(bool on) {
    return on ? (1u << 15) | (1u << 17) | (1u << 25) : 0u;
}

}  // namespace nwii::runtime

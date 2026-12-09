#pragma once

// zgfx3 NWIIU_SAMPLER_VALUE=1 (default off): GX2SetPixelSampler binds the 3
// sampler words of CALL time. On hardware the call writes SQ_TEX_SAMPLER_WORD0-2
// into the command buffer at once (Cemu: GX2SetPixelSampler emits the register
// words), so the GX2Sampler struct may be a temporary the game overwrites before
// it draws. The runtime kept only the struct's address and every draw re-read it:
// Twilight Princess HD's half-resolution glow sprites (Hyrule Castle courtyard,
// additive into the light-shaft buffer) sampled with words 4FFFF3D8,02992430,
// C36FD7A3 (whatever the game had stored there since) where Cemu has 02029292,
// 000FFC00,80000000 (clamp, bilinear). (The glow's brightness difference there
// turned out to be game randomness; with this blob texture wrap vs clamp is
// invisible, and no frame checked so far changes with the gate.)
//
// With the gate, the words are copied into a private guest region and the slot
// binds the copy, so every reader (renderer, snapshots, render thread, VISDRAW)
// sees the call-time words. Each slot owns 256 entries of 16 bytes used in turn:
// an entry is only rewritten when the same slot is set again 256 times, so a
// slot's bound copy is never overwritten while it stays bound (a slot set once
// at boot keeps its words). A slot whose bound copy already holds the same words
// keeps it (no churn for repeated binds). Inside a display-list replay the call
// copies what the replayed pointer holds (the live struct, or the recorded words
// with NWIIU_DL_SAMPLER_VALUE).
// NWIIU_SAMPLER_VALUE_LOG=1 (diagnostic, with or without the gate): a
// `SAMPLER-VALUE stale` line (first 16, then every 4096th) per draw slot whose
// struct no longer holds the words it had when it was set = a census of the
// draws the gate changes.

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>

namespace nwii::runtime {

inline constexpr uint32_t kSamplerValueSlots = 18;
inline constexpr uint32_t kSamplerValueBase = 0x61000000;  // after the 0x60000000 synth region
inline constexpr uint32_t kSamplerValuePerSlot = 256;
inline constexpr uint32_t kSamplerValueStride = 0x10;
inline constexpr uint32_t kSamplerValueSize = 0x20000;  // mapped size (18 * 256 * 16 = 0x12000 used)
inline constexpr uint32_t kSamplerValueWords = 3;
static_assert(kSamplerValueSlots * kSamplerValuePerSlot * kSamplerValueStride <= kSamplerValueSize);

inline std::atomic<int>& sampler_value_override() {
    static std::atomic<int> value{-1};
    return value;
}
inline void sampler_value_set_for_test(int value) { sampler_value_override().store(value); }
inline bool sampler_value_enabled() {
    const int o = sampler_value_override().load();
    if (o >= 0) return o != 0;
    static const bool on = [] {
        const char* v = std::getenv("NWIIU_SAMPLER_VALUE");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return on;
}
inline std::atomic<int>& sampler_value_log_override() {
    static std::atomic<int> value{-1};
    return value;
}
inline void sampler_value_log_set_for_test(int value) { sampler_value_log_override().store(value); }
inline bool sampler_value_log_enabled() {
    const int o = sampler_value_log_override().load();
    if (o >= 0) return o != 0;
    static const bool on = [] {
        const char* v = std::getenv("NWIIU_SAMPLER_VALUE_LOG");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return on;
}

inline constexpr bool sampler_value_is_copy(uint32_t address) {
    return address >= kSamplerValueBase && address - kSamplerValueBase < kSamplerValueSize;
}
inline constexpr uint32_t sampler_value_entry(uint32_t slot, uint64_t sequence) {
    return kSamplerValueBase +
           (slot * kSamplerValuePerSlot + static_cast<uint32_t>(sequence % kSamplerValuePerSlot)) *
               kSamplerValueStride;
}

using SamplerWords = std::array<uint32_t, kSamplerValueWords>;

// Per-slot bookkeeping of the gate (copies) and of the stale census (sources).
struct SamplerValueState {
    std::array<uint64_t, kSamplerValueSlots> next{};      // per-slot sequence of the next copy
    std::array<uint32_t, kSamplerValueSlots> source{};    // struct address the slot was set from
    std::array<SamplerWords, kSamplerValueSlots> words{}; // its words at set time
    uint64_t stale_draws{};                               // census: draw slots with changed structs
};

// Address the slot binds for a set from `source` holding `words`. `current` is the
// slot's bound address; `read(at)` returns the words of a bound copy, `write(at, w)`
// stores a new copy. Gate off: the struct itself (old behaviour). Callers check
// slot < kSamplerValueSlots (GX2SetPixelSampler faults on larger ids).
template <class Read, class Write>
inline uint32_t sampler_value_bind(bool on, SamplerValueState& s, uint32_t slot, uint32_t current,
                                   uint32_t source, const SamplerWords& words, Read&& read,
                                   Write&& write) {
    s.source[slot] = source;
    s.words[slot] = words;
    if (!on) return source;
    if (sampler_value_is_copy(current) && read(current) == words) return current;
    const uint32_t at = sampler_value_entry(slot, s.next[slot]++);
    write(at, words);
    return at;
}

// Census: does the struct a slot was set from still hold its set-time words?
template <class Read>
inline bool sampler_value_stale(const SamplerValueState& s, uint32_t slot, Read&& read) {
    return s.source[slot] != 0 && read(s.source[slot]) != s.words[slot];
}

}  // namespace nwii::runtime

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace nwii::runtime {

// A guest may rewrite a sampled image in place (e.g. video planes), and
// GX2Invalidate often carries no usable range. The GPU texture cache therefore
// validates guest-memory textures against a cheap content signature, at most
// once per swap per texture.

inline constexpr size_t kTextureSignatureMaxSamples = 4096;

// Strided 64-bit FNV-1a over 8-byte words. At most `max_samples` words are
// sampled; the first and last words are always included. The byte count is
// mixed in so differently sized images do not collide trivially.
// Same signature over any random-access source: word_at(byte_offset) returns
// the 8 bytes at that offset (host-order load), byte_at(offset) one byte.
template <typename WordAt, typename ByteAt>
uint64_t texture_signature_sampled(size_t size, WordAt&& word_at_bytes,
                                   ByteAt&& byte_at,
                                   size_t max_samples = kTextureSignatureMaxSamples) {
    constexpr uint64_t kPrime = 1099511628211ull;
    uint64_t hash = 1469598103934665603ull;
    const auto mix = [&](uint64_t value) { hash = (hash ^ value) * kPrime; };
    mix(size);
    const size_t words = size / 8;
    if (words == 0) {
        for (size_t offset = 0; offset < size; ++offset) {
            mix(byte_at(offset));
        }
        return hash;
    }
    const size_t samples = std::max<size_t>(max_samples, 2);
    const size_t stride = std::max<size_t>(1, words / samples);
    for (size_t index = 0; index < words; index += stride) {
        mix(word_at_bytes(index * 8));
    }
    mix(word_at_bytes((words - 1) * 8));
    // Trailing bytes after the last whole word.
    for (size_t offset = words * 8; offset < size; ++offset) {
        mix(byte_at(offset));
    }
    return hash;
}

inline uint64_t texture_signature(
    std::span<const uint8_t> bytes,
    size_t max_samples = kTextureSignatureMaxSamples) {
    return texture_signature_sampled(
        bytes.size(),
        [&](size_t offset) {
            uint64_t value;
            std::memcpy(&value, bytes.data() + offset, sizeof(value));
            return value;
        },
        [&](size_t offset) -> uint64_t { return bytes[offset]; }, max_samples);
}

enum class TextureValidation {
    skip,       // already checked this swap
    first,      // no previous signature; recorded, nothing to refresh
    unchanged,  // content identical to the cached upload
    changed,    // content differs: re-upload / re-capture
};

struct TextureSignatureState {
    uint64_t signature{};
    uint64_t checked_swap{};
    bool valid{};
};

inline constexpr uint64_t kTextureCheckForced = ~uint64_t{0};

// Pure once-per-swap gate.
inline bool texture_check_due(const TextureSignatureState& state,
                              uint64_t swap) {
    return !state.valid || state.checked_swap != swap;
}

// GX2Invalidate hint: re-validate at the next use regardless of the gate.
inline void texture_signature_invalidate(TextureSignatureState& state) {
    state.checked_swap = kTextureCheckForced;
}

// Computes the signature through `compute` only when a check is due, updates
// `state`, and reports what to do with the cached texture.
template <typename Compute>
TextureValidation validate_texture_signature(TextureSignatureState& state,
                                             uint64_t swap,
                                             Compute&& compute) {
    if (!texture_check_due(state, swap)) {
        return TextureValidation::skip;
    }
    const uint64_t current = compute();
    const bool had = state.valid;
    const bool same = had && state.signature == current;
    state.signature = current;
    state.checked_swap = swap;
    state.valid = true;
    if (!had) {
        return TextureValidation::first;
    }
    return same ? TextureValidation::unchanged : TextureValidation::changed;
}

}  // namespace nwii::runtime

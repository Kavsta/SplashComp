#pragma once

// Nintendo LZ10 / LZ11 decompression (hostile-input safe: every read and every
// back-reference is bounds checked, output is capped).

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace nwii::runtime::lz {

inline constexpr size_t kMaxOutput = size_t{256} << 20;

// `data` starts at the type byte (0x10 / 0x11) followed by the 24-bit LE size
// (0 = a 32-bit LE size follows). Returns nullopt on any damage.
std::optional<std::vector<uint8_t>> lz10_decompress(
    std::span<const uint8_t> data, size_t max_output = kMaxOutput);
std::optional<std::vector<uint8_t>> lz11_decompress(
    std::span<const uint8_t> data, size_t max_output = kMaxOutput);

// Finds the LZ stream inside an optional wrapper (probes offsets 0xC, 8, 4, 0
// for a type byte) and decompresses it. nullopt when no valid stream.
std::optional<std::vector<uint8_t>> decompress_wrapped(
    std::span<const uint8_t> data, size_t max_output = kMaxOutput);

}  // namespace nwii::runtime::lz

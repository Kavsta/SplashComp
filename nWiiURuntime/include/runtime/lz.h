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

// The token loop of an LZ11 stream without its header, decoded the way the
// in-game loaders run it: decoding stops once `out_len` bytes are produced, a
// back-reference that would run past `out_len` is clamped (not rejected), and
// out[-history .. -1] are valid back-reference sources (bytes already in guest
// memory before the destination). `ok` is false when the source ends early or
// a reference reaches before the history; nothing else is damage here.
struct Lz11BodyResult {
    bool ok = false;
    size_t consumed = 0;   // source bytes read (flag bytes + tokens)
    size_t produced = 0;   // == out_len when ok
    size_t literals = 0;
    size_t references = 0;
    bool hazard = false;   // in-place: a source byte was overwritten before its read
};
// `src_minus_dst` (in-place streams): the source's address minus the
// output's. Every source read is then checked against the bytes already
// written; reading one of them sets `hazard` and stops (ok = false), since the
// guest would read the overwritten value. Not given: no overlap is assumed.
Lz11BodyResult lz11_decode_body(std::span<const uint8_t> src, uint8_t* out,
                                size_t out_len, size_t history,
                                std::optional<int64_t> src_minus_dst = std::nullopt);

// Finds the LZ stream inside an optional wrapper (probes offsets 0xC, 8, 4, 0
// for a type byte) and decompresses it. nullopt when no valid stream.
std::optional<std::vector<uint8_t>> decompress_wrapped(
    std::span<const uint8_t> data, size_t max_output = kMaxOutput);

// gzip (RFC 1952) member(s), as titles ship `*.pack.gz` / `*.gtx.gz` resource
// packs (zlib inflate). Concatenated members are joined. nullopt on a bad magic,
// damaged or truncated stream, or output above `max_output`.
bool is_gzip(std::span<const uint8_t> data);
std::optional<std::vector<uint8_t>> gzip_decompress(
    std::span<const uint8_t> data, size_t max_output = kMaxOutput);

}  // namespace nwii::runtime::lz

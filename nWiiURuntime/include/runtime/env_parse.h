#pragma once
// pmharden: strict, pure parsers for the NWIIU_* environment gates so malformed
// values (negative numbers, trailing junk, overflow, non-hex masks) fall back to
// the legacy default instead of silently turning into a surprising setting.
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace nwii::runtime::envparse {

// Repo-wide gate convention: unset, empty or a leading '0' = off, anything else = on.
inline bool flag(const char* value) {
    return value != nullptr && value[0] != '\0' && value[0] != '0';
}

// Whole-string decimal count >= `minimum`. Unset, empty, signed, trailing junk,
// overflow (> UINT32_MAX / size_t) or below the minimum gives `legacy`.
inline size_t count_at_least(const char* text, size_t minimum, size_t legacy) {
    if (text == nullptr || text[0] < '0' || text[0] > '9') return legacy;
    char* end = nullptr;
    errno = 0;
    const unsigned long long n = std::strtoull(text, &end, 10);
    if (end == text || *end != '\0' || errno == ERANGE || n < minimum ||
        n > 0xFFFFFFFFull) {
        return legacy;
    }
    return static_cast<size_t>(n);
}

// Whole-string hex mask (optional 0x prefix) clamped to `mask`. Unset, empty,
// malformed or signed gives `fallback`.
inline uint32_t hex_mask(const char* text, uint32_t mask, uint32_t fallback) {
    if (text == nullptr || text[0] == '\0') return fallback;
    const char* digits = text;
    if (digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X')) digits += 2;
    if (!((digits[0] >= '0' && digits[0] <= '9') ||
          (digits[0] >= 'a' && digits[0] <= 'f') ||
          (digits[0] >= 'A' && digits[0] <= 'F'))) {
        return fallback;
    }
    char* end = nullptr;
    errno = 0;
    const unsigned long long n = std::strtoull(digits, &end, 16);
    if (*end != '\0' || errno == ERANGE) return fallback;
    return static_cast<uint32_t>(n) & mask;
}

}  // namespace nwii::runtime::envparse

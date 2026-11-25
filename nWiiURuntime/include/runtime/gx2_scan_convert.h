#pragma once

// pmfix3 NWIIU_SCAN_SRGB (gate default off): colour-space conversion on the
// GX2CopyColorBufferToScanBuffer path. The scan buffer format given to
// GX2SetTVBuffer / GX2SetDRCBuffer is a GX2 surface format; when it carries the
// sRGB type bit (0x400, e.g. 0x41A) the copy from a linear colour buffer
// encodes to sRGB (and the reverse for a linear scan buffer with an sRGB
// source). Pure logic, no GPU types.

#include "runtime/gx2_format.h"
#include "runtime/target_dump.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace nwii::runtime {

enum class ScanTransfer : uint8_t { none, encode, decode };

constexpr bool gx2_format_is_srgb(uint32_t gx2_format) {
    return (gx2_format & 0x400u) != 0;
}

// encode: linear source -> sRGB scan buffer; decode: sRGB source -> linear
// scan buffer; none: both or neither typed sRGB.
constexpr ScanTransfer scan_transfer(uint32_t source_gx2_format,
                                     uint32_t scan_gx2_format) {
    const bool src = gx2_format_is_srgb(source_gx2_format);
    const bool dst = gx2_format_is_srgb(scan_gx2_format);
    if (src == dst) {
        return ScanTransfer::none;
    }
    return dst ? ScanTransfer::encode : ScanTransfer::decode;
}

inline bool scan_srgb_enabled(const char* value) {
    return value != nullptr && value[0] != '\0' && value[0] != '0';
}

// Exact piecewise sRGB OETF of a linear value, to 8 bits (round to nearest).
// Clamps to [0,1]; NaN -> 0.
inline uint8_t linear_to_srgb8(float v) {
    if (!(v > 0.0f)) {  // also NaN
        return 0;
    }
    if (v >= 1.0f) {
        return 255;
    }
    const float e = v <= 0.0031308f ? 12.92f * v
                                    : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
    return static_cast<uint8_t>(std::lround(e * 255.0f));
}

// Exact inverse for the decode direction (8-bit sRGB -> linear 8-bit).
inline uint8_t srgb8_to_linear8(uint8_t s) {
    const float c = static_cast<float>(s) / 255.0f;
    const float l = c <= 0.04045f ? c / 12.92f
                                  : std::pow((c + 0.055f) / 1.055f, 2.4f);
    return static_cast<uint8_t>(std::lround(l * 255.0f));
}

inline const std::array<uint8_t, 256>& srgb_encode_table() {
    static const std::array<uint8_t, 256> table = [] {
        std::array<uint8_t, 256> t{};
        for (size_t i = 0; i < 256; ++i) {
            t[i] = linear_to_srgb8(static_cast<float>(i) / 255.0f);
        }
        return t;
    }();
    return table;
}

// RGBA8 bytes in place: RGB through `encode`/`decode`, alpha untouched.
inline void scan_convert_rgba8(ScanTransfer transfer, uint8_t* rgba, size_t texels) {
    if (transfer == ScanTransfer::none) {
        return;
    }
    static const std::array<uint8_t, 256> decode_table = [] {
        std::array<uint8_t, 256> t{};
        for (size_t i = 0; i < 256; ++i) {
            t[i] = srgb8_to_linear8(static_cast<uint8_t>(i));
        }
        return t;
    }();
    const auto& table = transfer == ScanTransfer::encode ? srgb_encode_table()
                                                         : decode_table;
    for (size_t i = 0; i < texels; ++i) {
        rgba[i * 4] = table[rgba[i * 4]];
        rgba[i * 4 + 1] = table[rgba[i * 4 + 1]];
        rgba[i * 4 + 2] = table[rgba[i * 4 + 2]];
    }
}

// Raw host texels (any colour format; floats keep full range up to the clamp)
// -> RGBA8 with the sRGB encode applied to RGB (alpha = clamped linear alpha).
inline std::vector<uint8_t> encode_raw_to_srgb_rgba8(HostFormat f,
                                                     uint32_t bytes_per_texel,
                                                     const uint8_t* raw,
                                                     size_t texels) {
    std::vector<uint8_t> out(texels * 4);
    for (size_t i = 0; i < texels; ++i) {
        float v[4];
        texel_to_float4(f, raw + i * bytes_per_texel, v);
        out[i * 4] = linear_to_srgb8(v[0]);
        out[i * 4 + 1] = linear_to_srgb8(v[1]);
        out[i * 4 + 2] = linear_to_srgb8(v[2]);
        out[i * 4 + 3] = unorm8(v[3]);
    }
    return out;
}

}  // namespace nwii::runtime

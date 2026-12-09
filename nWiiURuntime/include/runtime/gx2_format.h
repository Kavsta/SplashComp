#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

namespace nwii::runtime {

// GX2 surface format -> host render-target / texture format (pmfmt, plan
// step 7). GX2 format = (number format << 8) | Latte data format; number
// format 0x000 unorm, 0x100 uint, 0x200 snorm, 0x300 sint, 0x400 srgb,
// 0x800 float. Latte data formats follow the SQ_DATA_FORMAT numbering.
// Pure logic: splash_gpu.h maps HostFormat to SDL_GPUTextureFormat.
enum class HostFormat : uint8_t {
    rgba8,       // also the fallback for formats we do not model
    rgba8_srgb,
    r8,
    rg8,
    r16,
    rg16,
    rgba16,
    r16f,
    rg16f,
    rgba16f,
    r32f,
    rg32f,
    rgba32f,
    r11g11b10f,
    rgb10a2,
    bc1, bc1_srgb, bc2, bc2_srgb, bc3, bc3_srgb, bc4, bc5,
    rgba8_snorm,  // pmvisual: BC5_SNORM normal maps decoded to int8 RGBA
    r8_snorm, rg8_snorm,  // pmvisual: 0x201 / 0x207 render targets
};

struct Gx2FormatInfo {
    HostFormat host{HostFormat::rgba8};
    uint8_t bytes_per_texel{4};  // host bytes per texel (block bytes for BC)
    bool block_compressed{};
    bool srgb{};
    bool floating{};
    bool exact{};  // false: unknown/unsupported, RGBA8 fallback
};

// std::nullopt only for depth formats (not a colour format; step 6 owns them).
inline std::optional<Gx2FormatInfo> gx2_color_format_info(uint32_t format) {
    const uint32_t hw = format & 0xFFu;
    const uint32_t number = format & 0xF00u;
    const bool unorm = number == 0x000u;
    const bool snorm = number == 0x200u;
    const bool srgb = number == 0x400u;
    const bool flt = number == 0x800u;
    if (hw == 0x11u || hw == 0x13u || hw == 0x1Cu ||
        (flt && (hw == 0x11u || hw == 0x1Cu))) {
        return std::nullopt;  // D24S8 / D32S8: depth
    }
    const auto make = [](HostFormat host, uint8_t bytes, bool is_srgb = false,
                         bool is_float = false, bool bc = false) {
        return Gx2FormatInfo{host, bytes, bc, is_srgb, is_float, true};
    };
    if (unorm) {
        switch (hw) {
        case 0x01: return make(HostFormat::r8, 1);
        case 0x07: return make(HostFormat::rg8, 2);
        case 0x05: return make(HostFormat::r16, 2);
        case 0x0F: return make(HostFormat::rg16, 4);
        case 0x1F: return make(HostFormat::rgba16, 8);
        case 0x19: case 0x1B: return make(HostFormat::rgb10a2, 4);
        case 0x1A: return make(HostFormat::rgba8, 4);
        case 0x31: return make(HostFormat::bc1, 8, false, false, true);
        case 0x32: return make(HostFormat::bc2, 16, false, false, true);
        case 0x33: return make(HostFormat::bc3, 16, false, false, true);
        case 0x34: return make(HostFormat::bc4, 8, false, false, true);
        case 0x35: return make(HostFormat::bc5, 16, false, false, true);
        default: break;
        }
    } else if (snorm) {
        switch (hw) {
        case 0x01: return make(HostFormat::r8_snorm, 1);
        case 0x07: return make(HostFormat::rg8_snorm, 2);
        case 0x1A: return make(HostFormat::rgba8_snorm, 4);
        default: break;
        }
    } else if (srgb) {
        switch (hw) {
        case 0x1A: return make(HostFormat::rgba8_srgb, 4, true);
        case 0x31: return make(HostFormat::bc1_srgb, 8, true, false, true);
        case 0x32: return make(HostFormat::bc2_srgb, 16, true, false, true);
        case 0x33: return make(HostFormat::bc3_srgb, 16, true, false, true);
        default: break;
        }
    } else if (flt) {
        switch (hw) {
        case 0x06: return make(HostFormat::r16f, 2, false, true);
        case 0x10: return make(HostFormat::rg16f, 4, false, true);
        case 0x0E: return make(HostFormat::r32f, 4, false, true);
        case 0x1E: return make(HostFormat::rg32f, 8, false, true);
        case 0x16: case 0x18: return make(HostFormat::r11g11b10f, 4, false, true);
        case 0x1F: case 0x20: return make(HostFormat::rgba16f, 8, false, true);
        case 0x23: return make(HostFormat::rgba32f, 16, false, true);
        default: break;
        }
    }
    return Gx2FormatInfo{};  // RGBA8 fallback, exact=false
}

inline bool host_format_is_block(HostFormat f) {
    return f >= HostFormat::bc1;
}

// Pipeline-key contribution of a colour-target format set: 0 for the legacy
// single RGBA8 target so existing (shader-cache) keys do not change.
inline uint64_t host_format_pack(const HostFormat* formats, size_t count) {
    uint64_t pack = 0;
    for (size_t i = 0; i < count; ++i) {
        pack |= static_cast<uint64_t>(formats[i]) << (i * 5);
    }
    return pack | (count > 1 ? static_cast<uint64_t>(count) << 56 : 0);
}

// Inverse of host_format_pack (pmprep: the pipeline journal stores the pack).
// 0 = the legacy single RGBA8 target = no entries (callers pass {}). A pack of
// one non-RGBA8 target has no count field, so it decodes as one format.
inline std::vector<HostFormat> unpack_host_format_pack(uint64_t pack) {
    std::vector<HostFormat> out;
    if (pack == 0) {
        return out;
    }
    const uint64_t count = std::clamp<uint64_t>(pack >> 56, 1, 8);
    for (uint64_t i = 0; i < count; ++i) {
        out.push_back(static_cast<HostFormat>((pack >> (i * 5)) & 31u));
    }
    return out;
}

// ---- host texel -> RGBA8 (readback of non-RGBA8 targets) -----------------
inline float half_to_float(uint16_t h) {
    const uint32_t sign = (h >> 15) & 1u, exp = (h >> 10) & 0x1Fu,
                   man = h & 0x3FFu;
    float v;
    if (exp == 0) v = std::ldexp(static_cast<float>(man), -24);
    else if (exp == 31) v = man ? NAN : INFINITY;
    else v = std::ldexp(static_cast<float>(man | 0x400u),
                        static_cast<int>(exp) - 25);
    return sign ? -v : v;
}
inline float unpack_small_float(uint32_t bits, int mantissa_bits) {
    const uint32_t man = bits & ((1u << mantissa_bits) - 1u);
    const uint32_t exp = bits >> mantissa_bits;
    if (exp == 0) return std::ldexp(static_cast<float>(man), -14 - mantissa_bits);
    if (exp == 31) return man ? NAN : INFINITY;
    return std::ldexp(1.0f + static_cast<float>(man) /
                                 static_cast<float>(1u << mantissa_bits),
                      static_cast<int>(exp) - 15);
}
inline uint8_t unorm8(float v) {
    if (!(v > 0.0f)) return 0;
    if (v >= 1.0f) return 255;
    return static_cast<uint8_t>(v * 255.0f + 0.5f);
}

// Converts one texel; out = r,g,b,a bytes.
inline void texel_to_rgba8(HostFormat f, const uint8_t* in, uint8_t* out) {
    out[0] = out[1] = out[2] = 0;
    out[3] = 255;
    const auto u16 = [&](size_t i) {
        return static_cast<uint16_t>(in[i * 2] | (in[i * 2 + 1] << 8));
    };
    switch (f) {
    case HostFormat::rgba8: case HostFormat::rgba8_srgb: case HostFormat::rgba8_snorm:
        std::memcpy(out, in, 4); break;
    case HostFormat::r8: case HostFormat::r8_snorm: out[0] = in[0]; break;
    case HostFormat::rg8: case HostFormat::rg8_snorm:
        out[0] = in[0]; out[1] = in[1]; break;
    case HostFormat::r16: out[0] = static_cast<uint8_t>(u16(0) >> 8); break;
    case HostFormat::rg16:
        out[0] = static_cast<uint8_t>(u16(0) >> 8);
        out[1] = static_cast<uint8_t>(u16(1) >> 8); break;
    case HostFormat::rgba16:
        for (size_t i = 0; i < 4; ++i) out[i] = static_cast<uint8_t>(u16(i) >> 8);
        break;
    case HostFormat::r16f: out[0] = unorm8(half_to_float(u16(0))); break;
    case HostFormat::rg16f:
        out[0] = unorm8(half_to_float(u16(0)));
        out[1] = unorm8(half_to_float(u16(1))); break;
    case HostFormat::rgba16f:
        for (size_t i = 0; i < 4; ++i) out[i] = unorm8(half_to_float(u16(i)));
        break;
    case HostFormat::r32f: case HostFormat::rg32f: case HostFormat::rgba32f: {
        const size_t n = f == HostFormat::r32f ? 1 : f == HostFormat::rg32f ? 2 : 4;
        for (size_t i = 0; i < n; ++i) {
            float v;
            std::memcpy(&v, in + i * 4, 4);
            out[i] = unorm8(v);
        }
        break;
    }
    case HostFormat::r11g11b10f: {
        uint32_t w;
        std::memcpy(&w, in, 4);
        out[0] = unorm8(unpack_small_float(w & 0x7FFu, 6));
        out[1] = unorm8(unpack_small_float((w >> 11) & 0x7FFu, 6));
        out[2] = unorm8(unpack_small_float((w >> 22) & 0x3FFu, 5));
        break;
    }
    case HostFormat::rgb10a2: {
        uint32_t w;
        std::memcpy(&w, in, 4);
        out[0] = static_cast<uint8_t>(((w & 0x3FFu) * 255u + 511u) / 1023u);
        out[1] = static_cast<uint8_t>((((w >> 10) & 0x3FFu) * 255u + 511u) / 1023u);
        out[2] = static_cast<uint8_t>((((w >> 20) & 0x3FFu) * 255u + 511u) / 1023u);
        out[3] = static_cast<uint8_t>(((w >> 30) & 3u) * 85u);
        break;
    }
    default: break;
    }
}

inline std::vector<uint8_t> texels_to_rgba8(HostFormat f, uint8_t bytes_per_texel,
                                            const uint8_t* data, size_t count) {
    std::vector<uint8_t> out(count * 4);
    for (size_t i = 0; i < count; ++i)
        texel_to_rgba8(f, data + i * bytes_per_texel, out.data() + i * 4);
    return out;
}


// tphd-gx2: sampled Latte R4_G4 (0x02) and R5_G6_B5 (0x08) texels -> RGBA8,
// as Cemu's LatteTextureLoader (TextureDecoder_R4G4_UNORM_To_RG8,
// TextureDecoder_R5G6B5_UNORM_To_RGBA8): R4G4 = R in the high nibble, G in the
// low one; R5G6B5 (16-bit little-endian texel) = R bits 0-4, G 5-10, B 11-15.
// Missing channels: B 0, A 255 (the component map is applied afterwards).
// Bit replication: 4-bit v*17, 5-bit (v<<3)|(v>>2), 6-bit (v<<2)|(v>>4), so
// the maximum maps to 255. Twilight Princess HD ships both (IA4 / RGB565 art).
constexpr std::array<uint8_t, 4> r4g4_to_rgba8(uint8_t texel) {
    return {static_cast<uint8_t>((texel >> 4) * 17u), static_cast<uint8_t>((texel & 0xFu) * 17u), 0,
            255};
}
// zgfx2 NWIIU_TEX_R4G4_SWAP (default on, "0" = the upload order above):
// validated against Cemu on TPHD (water ripples, Midna, attract haze, shadow
// quads); no other title samples R4_G4. Unset / empty / anything but a
// leading '0' = on.
inline bool tex_r4g4_swap_enabled(const char* value) {
    return value == nullptr || value[0] != '0';
}
// r4g4_to_rgba8_sampled = the order the GPU samples. Cemu uploads R4_G4 as
// above but swaps red and green in every texture view
// (LatteTexture{Vk,Mtl}_AdjustTextureCompSel: "red and green swapped"), so
// the sampled texel is R = LOW nibble, G = HIGH nibble. GX IA4 art kept as
// is (low = intensity, high = alpha) then reads right through the usual
// XXXY component map; with the old order the alpha mask became the colour
// and alpha stayed 1 (TPHD water ripples / shadows: opaque dark squares).
constexpr std::array<uint8_t, 4> r4g4_to_rgba8_sampled(uint8_t texel) {
    return {static_cast<uint8_t>((texel & 0xFu) * 17u), static_cast<uint8_t>((texel >> 4) * 17u), 0,
            255};
}
constexpr std::array<uint8_t, 4> r5g6b5_to_rgba8(uint16_t texel) {
    const uint32_t r = texel & 0x1Fu, g = (texel >> 5) & 0x3Fu, b = (texel >> 11) & 0x1Fu;
    return {static_cast<uint8_t>((r << 3) | (r >> 2)), static_cast<uint8_t>((g << 2) | (g >> 4)),
            static_cast<uint8_t>((b << 3) | (b >> 2)), 255};
}

// pmfix2: bank/pipe swizzle (SWIZZLE bits 8-10) of slice `slice` of a macro
// tiled array / cube surface: rotates by 2 per slice (fitted on the harbour
// cube maps: slices 0..5 = 0,2,4,6,0,2 for base 0).
inline uint32_t gx2_array_slice_swizzle(uint32_t swizzle, uint32_t slice) {
    const uint32_t bank_pipe = ((swizzle >> 8) + 2u * slice) & 7u;
    return (swizzle & ~(7u << 8)) | (bank_pipe << 8);
}

// wwhd2 NWIIU_TEX_ARRAY: the slices of a GX2 2D array surface (dim 5) at
// level 0: equal slices back to back (image_size / depth each), each with the
// per-slice bank/pipe swizzle. depth 0 counts as 1; a size that does not split
// evenly gives no slices (the caller keeps the old single-slice path).
struct Gx2ArraySlice {
    uint32_t image;
    uint32_t size;
    uint32_t swizzle;
};
inline std::vector<Gx2ArraySlice> gx2_array_slices(uint32_t image, uint32_t image_size,
                                                   uint32_t depth, uint32_t swizzle) {
    std::vector<Gx2ArraySlice> slices;
    const uint32_t count = depth == 0 ? 1u : depth;
    if (count > 2048u || image_size == 0 || image_size % count != 0) {
        return slices;
    }
    const uint32_t size = image_size / count;
    slices.reserve(count);
    for (uint32_t slice = 0; slice < count; ++slice) {
        slices.push_back({image + slice * size, size, gx2_array_slice_swizzle(swizzle, slice)});
    }
    return slices;
}

// pmfix3 NWIIU_COMP_REPLICATE (gate default off): Latte single-channel formats
// replicate their one channel on the other selectors. R8 (0x01) and BC4 (0x34):
// component selectors 1..3 (G, B, A) read R; BC5 (0x35): selector 3 (A) reads G.
// Selectors 0 (R), 4 (constant 0) and 5 (constant 1) are unchanged.
// `mask` bit0 = R8 / BC4 replication, bit1 = BC5 alpha reads G (the latter is a
// guess in other emulators, so it is a separate bit).
constexpr uint32_t comp_sel_replicate(uint32_t hw_format, uint32_t sel, uint32_t mask = 3) {
    switch (hw_format) {
    case 0x01:
    case 0x34:
        return ((mask & 1u) != 0 && sel >= 1 && sel <= 3) ? 0u : sel;
    case 0x35:
        return ((mask & 2u) != 0 && sel == 3) ? 1u : sel;
    default:
        return sel;
    }
}

// Whole SQ_TEX_RESOURCE dest-select word (4 selector bytes, X in the top byte).
constexpr uint32_t comp_map_replicate(uint32_t hw_format, uint32_t component_map,
                                      uint32_t mask = 3) {
    uint32_t out = 0;
    for (int shift = 24; shift >= 0; shift -= 8) {
        out |= comp_sel_replicate(hw_format, (component_map >> shift) & 0xFFu, mask) << shift;
    }
    return out;
}

} // namespace nwii::runtime

#pragma once

#include <utility>
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

#include "runtime/gx2_format.h"

namespace nwii::runtime {

// pmvisual: one BC4-style alpha/single-channel block (8 bytes: two
// endpoints + 16 x 3-bit indices), decoded to 16 per-pixel bytes (row-major
// inside the 4x4 block). Unsigned = BC4_UNORM / one BC5 channel. Signed =
// BC4_SNORM / BC5_SNORM (GX2 number format 0x200): endpoints are int8, the
// 8-step / 6-step interpolation is done on signed values, the 6-step mode's
// extra entries are -127 and 127, and the output bytes hold int8 values
// (-128 clamps to -127), ready for an R8G8B8A8_SNORM upload.
inline std::array<uint8_t, 16> decode_bcn_channel(const uint8_t* block,
                                                  bool is_signed) {
    std::array<int32_t, 8> v{};
    if (is_signed) {
        const int32_t e0 = std::max<int32_t>(static_cast<int8_t>(block[0]), -127);
        const int32_t e1 = std::max<int32_t>(static_cast<int8_t>(block[1]), -127);
        v[0] = e0;
        v[1] = e1;
        if (e0 > e1) {
            for (int32_t i = 1; i <= 6; ++i) v[i + 1] = ((7 - i) * e0 + i * e1) / 7;
        } else {
            for (int32_t i = 1; i <= 4; ++i) v[i + 1] = ((5 - i) * e0 + i * e1) / 5;
            v[6] = -127;
            v[7] = 127;
        }
    } else {
        const int32_t e0 = block[0], e1 = block[1];
        v[0] = e0;
        v[1] = e1;
        if (e0 > e1) {
            for (int32_t i = 1; i <= 6; ++i) v[i + 1] = ((7 - i) * e0 + i * e1) / 7;
        } else {
            for (int32_t i = 1; i <= 4; ++i) v[i + 1] = ((5 - i) * e0 + i * e1) / 5;
            v[6] = 0;
            v[7] = 255;
        }
    }
    uint64_t indices = 0;
    for (uint32_t i = 0; i < 6; ++i) {
        indices |= static_cast<uint64_t>(block[2 + i]) << (8u * i);
    }
    std::array<uint8_t, 16> out{};
    for (uint32_t p = 0; p < 16; ++p) {
        out[p] = static_cast<uint8_t>(v[(indices >> (3u * p)) & 7u]);
    }
    return out;
}

// pmspike2: GX2 component map (4 selectors, 0-3 = R/G/B/A, 4 = 0, 5 = one,
// anything else = 0) applied to RGBA8 texels. Reference form = the
// renderer's original per-texel loop; the fast form (NWIIU_TEX_COMP_FAST=1)
// returns at once for the identity map 0x00010203 and otherwise remaps whole
// texel words (vectorises). Byte-identical (gx2_bcn_test compares both).
inline void component_map_reference(uint32_t component_map, uint8_t* pixels, size_t size,
                                    uint8_t one) {
    const std::array<uint32_t, 4> selectors{(component_map >> 24) & 0xFFu,
                                            (component_map >> 16) & 0xFFu,
                                            (component_map >> 8) & 0xFFu, component_map & 0xFFu};
    for (size_t pixel = 0; pixel + 3 < size; pixel += 4) {
        const std::array<uint8_t, 6> source{pixels[pixel + 0], pixels[pixel + 1],
                                            pixels[pixel + 2], pixels[pixel + 3], 0, one};
        for (uint32_t component = 0; component < 4; ++component) {
            pixels[pixel + component] =
                selectors[component] < source.size() ? source[selectors[component]] : 0;
        }
    }
}
inline void component_map_fast(uint32_t component_map, uint8_t* pixels, size_t size,
                               uint8_t one) {
    if (component_map == 0x00010203u) return;
    if constexpr (std::endian::native != std::endian::little) {
        component_map_reference(component_map, pixels, size, one);
        return;
    }
    // Output byte c = ((texel >> shift[c]) & mask[c]) | constant[c] on the
    // little-endian texel word (byte 0 = R): a selector 0-3 picks a byte,
    // 5 is `one`, 4 and out-of-range values are 0. Same shift for every texel,
    // so the loop vectorises.
    uint32_t shift[4], mask[4], constant[4];
    for (uint32_t c = 0; c < 4; ++c) {
        const uint32_t v = (component_map >> (24 - 8 * c)) & 0xFFu;
        shift[c] = v < 4 ? 8 * v : 0;
        mask[c] = v < 4 ? 0xFFu : 0;
        constant[c] = v == 5 ? one : 0;
    }
    const size_t texels = size / 4;
    for (size_t i = 0; i < texels; ++i) {
        uint32_t w;
        std::memcpy(&w, pixels + 4 * i, 4);
        const uint32_t out = (((w >> shift[0]) & mask[0]) | constant[0]) |
                             ((((w >> shift[1]) & mask[1]) | constant[1]) << 8) |
                             ((((w >> shift[2]) & mask[2]) | constant[2]) << 16) |
                             ((((w >> shift[3]) & mask[3]) | constant[3]) << 24);
        std::memcpy(pixels + 4 * i, &out, 4);
    }
}

// pmspike NWIIU_TEX_FAST_DECODE: block-row bands for a threaded BCn decode.
// Small textures (< 64K texels) or < 32 block rows decode on one thread; else
// up to 4 bands of at least 16 block rows. Band t covers [first, last).
inline uint32_t bcn_decode_bands(uint32_t width, uint32_t height) {
    const uint32_t block_rows = (height + 3) / 4;
    if (static_cast<uint64_t>(width) * height < 65536u) return 1;
    const uint32_t by_rows = block_rows / 16u;
    return by_rows < 1 ? 1 : (by_rows > 4 ? 4 : by_rows);
}
inline std::pair<uint32_t, uint32_t> bcn_band(uint32_t t, uint32_t bands, uint32_t height) {
    const uint32_t block_rows = (height + 3) / 4;
    const uint32_t step = (block_rows + bands - 1) / bands;
    const uint32_t first = t * step < block_rows ? t * step : block_rows;
    const uint32_t last = (t + 1) * step < block_rows ? (t + 1) * step : block_rows;
    return {first, last};
}

// pmsblock: one BC1 block (8 bytes) to 16 RGBA8 texels, row-major in the
// 4x4 block. c0 > c1: 4-colour mode; else 3 colours + transparent black.
inline std::array<std::array<uint8_t, 4>, 16> bc_color_block_rgba(
    const uint8_t* block, bool force_four_colors) {
    const auto rgb565 = [](uint16_t v) {
        return std::array<uint8_t, 4>{static_cast<uint8_t>(((v >> 11) & 31u) * 255u / 31u),
                                      static_cast<uint8_t>(((v >> 5) & 63u) * 255u / 63u),
                                      static_cast<uint8_t>((v & 31u) * 255u / 31u), 255};
    };
    const uint16_t c0 = static_cast<uint16_t>(block[0] | (block[1] << 8));
    const uint16_t c1 = static_cast<uint16_t>(block[2] | (block[3] << 8));
    const bool four_colors = force_four_colors || c0 > c1;
    std::array<std::array<uint8_t, 4>, 4> colors{rgb565(c0), rgb565(c1), {}, {}};
    for (uint32_t c = 0; c < 3; ++c) {
        if (four_colors) {
            colors[2][c] = static_cast<uint8_t>((2u * colors[0][c] + colors[1][c]) / 3u);
            colors[3][c] = static_cast<uint8_t>((colors[0][c] + 2u * colors[1][c]) / 3u);
        } else {
            colors[2][c] = static_cast<uint8_t>((colors[0][c] + colors[1][c]) / 2u);
            colors[3][c] = 0;
        }
    }
    colors[2][3] = 255;
    colors[3][3] = four_colors ? 255 : 0;
    const uint32_t indices = static_cast<uint32_t>(block[4]) | (static_cast<uint32_t>(block[5]) << 8) |
                             (static_cast<uint32_t>(block[6]) << 16) |
                             (static_cast<uint32_t>(block[7]) << 24);
    std::array<std::array<uint8_t, 4>, 16> out{};
    for (uint32_t i = 0; i < 16; ++i) out[i] = colors[(indices >> (2u * i)) & 3u];
    return out;
}

inline std::array<std::array<uint8_t, 4>, 16> bc1_block_rgba(const uint8_t* block) {
    return bc_color_block_rgba(block, false);
}

// BC2 stores 16 explicit alpha nibbles followed by an opaque four-color block.
inline std::array<std::array<uint8_t, 4>, 16> bc2_block_rgba(const uint8_t* block) {
    auto texels = bc_color_block_rgba(block + 8, true);
    for (size_t i = 0; i < texels.size(); ++i) {
        const uint8_t alpha = (block[i / 2] >> (4u * (i % 2))) & 0xFu;
        texels[i][3] = alpha * 17u;
    }
    return texels;
}

// pmsblock: write a decoded 4x4 block at block (bx, by) into a width x height
// RGBA8 image, clipping texels outside it (textures narrower or shorter than
// 4 texels, and the right/bottom edge of any non-multiple-of-4 size).
inline void bcn_store_block(const std::array<std::array<uint8_t, 4>, 16>& texels, uint32_t bx,
                            uint32_t by, uint32_t width, uint32_t height, uint8_t* pixels) {
    for (uint32_t y = 0; y < 4; ++y) {
        const uint32_t py = by * 4 + y;
        if (py >= height) break;
        for (uint32_t x = 0; x < 4; ++x) {
            const uint32_t px = bx * 4 + x;
            if (px >= width) break;
            const auto& c = texels[y * 4 + x];
            std::copy(c.begin(), c.end(), pixels + (static_cast<size_t>(py) * width + px) * 4);
        }
    }
}

// cscemu NWIIU_TEX_BC_NATIVE (2026-12-04, default off): sample BC1/BC3/BC4/BC5
// textures as native GPU BCn instead of decoding them to RGBA8 on the CPU.
// Cemu does this on Metal (LatteToMtl maps GX2 BC formats to MTL BC pixel
// formats; its TextureDecoder_BC* only detile 8/16-byte blocks).
//
// Bytes per 4x4 block for the formats the native path takes (0 = not taken).
inline uint32_t bc_native_block_bytes(uint32_t hw_format) {
    switch (hw_format & 0x3Fu) {
    case 0x31: case 0x34: return 8;
    case 0x33: case 0x35: return 16;
    default: return 0;
    }
}

// True when the CPU path (decode to RGBA8, then the GX2 component map) gives
// exactly what a native BCn sampler returns for every texel: BC1/BC3 decode
// all four channels (map must be the identity), BC4 decodes (R, 0, 0, 255)
// and BC5 (R, G, 0, 255), so selectors that pick an equal constant are fine.
inline bool bc_native_map_ok(uint32_t hw_format, uint32_t component_map) {
    // decoded channel c: kVar = varies per texel, else that constant byte
    constexpr int kVar = -1;
    std::array<int, 4> decoded{};
    switch (hw_format & 0x3Fu) {
    case 0x31: case 0x33: decoded = {kVar, kVar, kVar, kVar}; break;
    case 0x34: decoded = {kVar, 0, 0, 255}; break;
    case 0x35: decoded = {kVar, kVar, 0, 255}; break;
    default: return false;
    }
    for (uint32_t c = 0; c < 4; ++c) {
        const uint32_t sel = (component_map >> (24 - 8 * c)) & 0xFFu;
        // what the CPU path stores in channel c: (variable channel index, or
        // a constant)
        int var = -2, constant = 0;
        if (sel < 4) {
            if (decoded[sel] == kVar) var = static_cast<int>(sel);
            else constant = decoded[sel];
        } else {
            constant = sel == 5 ? 255 : 0;
        }
        // what the native sampler returns in channel c
        if (decoded[c] == kVar) {
            if (var != static_cast<int>(c)) return false;
        } else if (var != -2 || constant != decoded[c]) {
            return false;
        }
    }
    return true;
}

// Host format for a native BCn upload, or nullopt (keep the CPU decode).
// `effective_map` = the component map the CPU path would apply. sRGB-typed
// BC1/BC3 (number format 0x400) become sRGB textures only when the renderer
// would upload them as sRGB anyway (`srgb_textures` = NWIIU_TEX_SRGB with
// RT_FORMATS); snorm/uint/sint BCn and sizes that are not a whole number of
// blocks stay on the CPU path.
inline std::optional<HostFormat> bc_native_host(uint32_t format, uint32_t effective_map,
                                                uint32_t width, uint32_t height,
                                                bool srgb_textures) {
    const uint32_t hw = format & 0x3Fu;
    const uint32_t number = format & 0xF00u;
    if (bc_native_block_bytes(hw) == 0 || width == 0 || height == 0 ||
        (width & 3u) != 0 || (height & 3u) != 0 ||
        !bc_native_map_ok(hw, effective_map)) {
        return std::nullopt;
    }
    if (number == 0x000u) {
        switch (hw) {
        case 0x31: return HostFormat::bc1;
        case 0x33: return HostFormat::bc3;
        case 0x34: return HostFormat::bc4;
        case 0x35: return HostFormat::bc5;
        default: return std::nullopt;
        }
    }
    if (number == 0x400u && (hw == 0x31 || hw == 0x33)) {
        if (hw == 0x31) return srgb_textures ? HostFormat::bc1_srgb : HostFormat::bc1;
        return srgb_textures ? HostFormat::bc3_srgb : HostFormat::bc3;
    }
    return std::nullopt;
}

// Detile a tiled BCn surface into a tightly packed row-major block array
// (what a GPU BC upload expects). `offset(bx, by)` = byte offset of block
// (bx, by) inside `src` (the renderer's addrlib tiled_offset). False when a
// block lies outside the surface bytes (caller falls back to the CPU decode).
template <class OffsetFn>
inline bool bc_detile_blocks(uint32_t width, uint32_t height, uint32_t block_bytes,
                             const uint8_t* src, size_t src_size, OffsetFn&& offset,
                             std::vector<uint8_t>& out) {
    const uint32_t bw = (width + 3) / 4, bh = (height + 3) / 4;
    out.resize(static_cast<size_t>(bw) * bh * block_bytes);
    for (uint32_t by = 0; by < bh; ++by) {
        uint8_t* row = out.data() + static_cast<size_t>(by) * bw * block_bytes;
        for (uint32_t bx = 0; bx < bw; ++bx) {
            const size_t at = offset(bx, by);
            if (at + block_bytes > src_size) return false;
            std::memcpy(row + static_cast<size_t>(bx) * block_bytes, src + at, block_bytes);
        }
    }
    return true;
}

}  // namespace nwii::runtime

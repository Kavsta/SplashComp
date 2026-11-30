#pragma once

// pmgrain (2026-11-30): one Latte (R600 addrlib) element-address function for
// linear (0/1), 1D tiled thin1 (2) and 2D tiled thin1 (4) surfaces, shared by
// the texture decoders, the RT readback encoder and GX2CopySurface/scan.
//
// The micro-tile pixel order depends on the element size (addrlib
// ComputePixelIndexWithinMicroTile, thin micro tiles):
//    8 bpp: x0 x1 x2 y1 y0 y2
//   16 bpp: x0 x1 x2 y0 y1 y2
//   32 bpp: x0 x1 y0 x2 y1 y2   (also the default)
//   64 bpp: x0 y0 x1 x2 y1 y2   (BC1 / BC4 blocks)
//  128 bpp: y0 x0 x1 x2 y1 y2   (BC2 / BC3 / BC5 blocks)
// A 2D macro tile (4 banks x 2 pipes) is 32 x 16 elements = 512 * bpe bytes.
//
// Before this, the renderer used the 32 bpp order for 8 and 16 bpp elements
// (R8 / RG8 / R16 textures scrambled inside every 8x8 micro tile: a static,
// frame-stable texel "grain") and GX2CopySurface/scan used the 32 bpp order for
// 8/64/128 bpp plus a 32 bpp macro-tile size for every element size.
// NWIIU_TILE_LEGACY=1 restores both old functions (A/B only).

#include <cstdint>
#include <cstdlib>

namespace nwii::runtime::latte {

constexpr uint32_t micro_pixel_index(uint32_t x, uint32_t y,
                                     uint32_t bytes_per_element) {
    const uint32_t x0 = x & 1u, x1 = (x >> 1) & 1u, x2 = (x >> 2) & 1u;
    const uint32_t y0 = y & 1u, y1 = (y >> 1) & 1u, y2 = (y >> 2) & 1u;
    switch (bytes_per_element) {
    case 1:
        return x0 | (x1 << 1) | (x2 << 2) | (y1 << 3) | (y0 << 4) | (y2 << 5);
    case 2:
        return x0 | (x1 << 1) | (x2 << 2) | (y0 << 3) | (y1 << 4) | (y2 << 5);
    case 8:
        return x0 | (y0 << 1) | (x1 << 2) | (x2 << 3) | (y1 << 4) | (y2 << 5);
    case 16:
        return y0 | (x0 << 1) | (x1 << 2) | (x2 << 3) | (y1 << 4) | (y2 << 5);
    default:
        return x0 | (x1 << 1) | (y0 << 2) | (x2 << 3) | (y1 << 4) | (y2 << 5);
    }
}

// Byte offset of element (x, y) of a thin surface. `pitch` is in elements,
// `swizzle` is the GX2 surface swizzle word (pipe/bank swizzle in bits 8-10).
constexpr uint32_t tiled_offset(uint32_t x, uint32_t y, uint32_t pitch,
                                uint32_t mode, uint32_t swizzle,
                                uint32_t bytes_per_element) {
    if (mode != 2 && mode != 4) {
        return (y * pitch + x) * bytes_per_element;
    }
    const uint32_t pixel_index = micro_pixel_index(x, y, bytes_per_element);
    if (mode == 2) {
        const uint32_t micro_tile =
            ((x >> 3) + (pitch >> 3) * (y >> 3)) * (64u * bytes_per_element);
        return micro_tile + pixel_index * bytes_per_element;
    }
    const uint32_t pipe = ((y >> 3) ^ (x >> 3)) & 1u;
    const uint32_t bank = (((y >> 5) ^ (x >> 3)) & 1u) |
                          ((((y >> 4) ^ (x >> 4)) & 1u) << 1);
    const uint32_t bank_pipe = (pipe + 2u * bank) ^ ((swizzle >> 8) & 7u);
    const uint32_t macro_tile =
        (512u * bytes_per_element) * ((x >> 5) + (pitch >> 5) * (y >> 4));
    const uint32_t total = pixel_index * bytes_per_element + (macro_tile >> 3);
    return ((total & ~0xFFu) << 3) | ((bank_pipe >> 1) << 9) |
           ((bank_pipe & 1u) << 8) | (total & 0xFFu);
}

// ---- pre-pmgrain functions, kept only for NWIIU_TILE_LEGACY=1 A/B ----------
// Renderer: 1 and 2 byte elements used the 32 bpp order.
constexpr uint32_t legacy_renderer_offset(uint32_t x, uint32_t y, uint32_t pitch,
                                          uint32_t mode, uint32_t swizzle,
                                          uint32_t bytes_per_element) {
    const uint32_t bpe =
        (bytes_per_element == 8 || bytes_per_element == 16) ? bytes_per_element : 4u;
    if (mode != 2 && mode != 4) {
        return (y * pitch + x) * bytes_per_element;
    }
    // same as tiled_offset except the pixel order of 1 / 2 byte elements
    const uint32_t pixel_index = micro_pixel_index(x, y, bpe);
    if (mode == 2) {
        const uint32_t micro_tile =
            ((x >> 3) + (pitch >> 3) * (y >> 3)) * (64u * bytes_per_element);
        return micro_tile + pixel_index * bytes_per_element;
    }
    const uint32_t pipe = ((y >> 3) ^ (x >> 3)) & 1u;
    const uint32_t bank = (((y >> 5) ^ (x >> 3)) & 1u) |
                          ((((y >> 4) ^ (x >> 4)) & 1u) << 1);
    const uint32_t bank_pipe = (pipe + 2u * bank) ^ ((swizzle >> 8) & 7u);
    const uint32_t macro_tile =
        (512u * bytes_per_element) * ((x >> 5) + (pitch >> 5) * (y >> 4));
    const uint32_t total = pixel_index * bytes_per_element + (macro_tile >> 3);
    return ((total & ~0xFFu) << 3) | ((bank_pipe >> 1) << 9) |
           ((bank_pipe & 1u) << 8) | (total & 0xFFu);
}

// GX2CopySurface / scan: 16 bpp order for 2-byte elements, 32 bpp order for
// every other size, and a 2048-byte (32 bpp) macro tile.
constexpr uint32_t legacy_copy_offset(uint32_t x, uint32_t y, uint32_t pitch,
                                      uint32_t mode, uint32_t swizzle,
                                      uint32_t bytes_per_element) {
    if (mode != 2 && mode != 4) {
        return (y * pitch + x) * bytes_per_element;
    }
    const uint32_t pixel_index =
        micro_pixel_index(x, y, bytes_per_element == 2 ? 2u : 4u);
    if (mode == 2) {
        const uint32_t micro_tile =
            ((x >> 3) + (pitch >> 3) * (y >> 3)) * (64u * bytes_per_element);
        return micro_tile + pixel_index * bytes_per_element;
    }
    const uint32_t pipe = ((y >> 3) ^ (x >> 3)) & 1u;
    const uint32_t bank = (((y >> 5) ^ (x >> 3)) & 1u) |
                          ((((y >> 4) ^ (x >> 4)) & 1u) << 1);
    const uint32_t bank_pipe = (pipe + 2u * bank) ^ ((swizzle >> 8) & 7u);
    const uint32_t macro_tile = 2048u * ((x >> 5) + (pitch >> 5) * (y >> 4));
    const uint32_t total = pixel_index * bytes_per_element + (macro_tile >> 3);
    return ((total & ~0xFFu) << 3) | ((bank_pipe >> 1) << 9) |
           ((bank_pipe & 1u) << 8) | (total & 0xFFu);
}

inline bool tile_legacy() {
    static const bool on = [] {
        const char* v = std::getenv("NWIIU_TILE_LEGACY");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return on;
}

}  // namespace nwii::runtime::latte

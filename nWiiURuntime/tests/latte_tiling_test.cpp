// pmgrain: latte::tiled_offset against an addrlib-structured reference
// (ComputePixelIndexWithinMicroTile bit tables + ComputeSurfaceAddrFromCoord
// Micro/MacroTiled for thin1, 1 sample, slice 0), on synthetic surfaces only.

#include "runtime/latte_tiling.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <vector>

namespace latte = nwii::runtime::latte;

static void require(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        std::exit(1);
    }
}

namespace ref {
// Source of each pixel-index bit (0..5): 'x'/'y' + coordinate bit.
struct Bit { char axis; uint32_t bit; };
using Table = std::array<Bit, 6>;
constexpr Table t8{{{'x', 0}, {'x', 1}, {'x', 2}, {'y', 1}, {'y', 0}, {'y', 2}}};
constexpr Table t16{{{'x', 0}, {'x', 1}, {'x', 2}, {'y', 0}, {'y', 1}, {'y', 2}}};
constexpr Table t32{{{'x', 0}, {'x', 1}, {'y', 0}, {'x', 2}, {'y', 1}, {'y', 2}}};
constexpr Table t64{{{'x', 0}, {'y', 0}, {'x', 1}, {'x', 2}, {'y', 1}, {'y', 2}}};
constexpr Table t128{{{'y', 0}, {'x', 0}, {'x', 1}, {'x', 2}, {'y', 1}, {'y', 2}}};

uint32_t pixel_index(uint32_t x, uint32_t y, uint32_t bpp_bits) {
    const Table& t = bpp_bits == 8 ? t8 : bpp_bits == 16 ? t16 : bpp_bits == 64 ? t64
                   : bpp_bits == 128 ? t128 : t32;
    uint32_t index = 0;
    for (uint32_t i = 0; i < 6; ++i) {
        const uint32_t v = t[i].axis == 'x' ? x : y;
        index |= ((v >> t[i].bit) & 1u) << i;
    }
    return index;
}

uint64_t micro_tiled(uint32_t x, uint32_t y, uint32_t bpp, uint32_t pitch) {
    const uint64_t micro_tile_bytes = 64ull * bpp / 8;
    const uint64_t micro_tile_offset =
        micro_tile_bytes * ((x / 8) + (y / 8) * (pitch / 8));
    return ((static_cast<uint64_t>(bpp) * pixel_index(x, y, bpp)) >> 3) +
           micro_tile_offset;
}

uint64_t macro_tiled(uint32_t x, uint32_t y, uint32_t bpp, uint32_t pitch,
                     uint32_t pipe_swizzle, uint32_t bank_swizzle) {
    constexpr uint32_t num_pipes = 2, num_banks = 4, group_bits = 8,
                       pipe_bits = 1, bank_bits = 2;
    const uint64_t elem_offset = (static_cast<uint64_t>(bpp) * pixel_index(x, y, bpp)) >> 3;
    uint32_t pipe = ((y >> 3) ^ (x >> 3)) & 1u;
    const uint32_t bank_bit0 = ((y / (16 * num_pipes)) ^ (x >> 3)) & 1u;
    const uint32_t bank_bit1 = ((y / (8 * num_pipes)) ^ (x >> 4)) & 1u;
    uint32_t bank = bank_bit0 | (bank_bit1 << 1);
    pipe ^= pipe_swizzle;
    bank ^= bank_swizzle;
    const uint32_t macro_pitch = 8 * num_banks, macro_height = 8 * num_pipes;
    const uint64_t macro_bytes = (static_cast<uint64_t>(bpp) * macro_height * macro_pitch + 7) / 8;
    const uint64_t macro_offset =
        ((x / macro_pitch) + (pitch / macro_pitch) * (y / macro_height)) * macro_bytes;
    const uint64_t total = elem_offset + (macro_offset >> (bank_bits + pipe_bits));
    const uint64_t group_mask = (1ull << group_bits) - 1;
    return ((total & ~group_mask) << (bank_bits + pipe_bits)) |
           (static_cast<uint64_t>(bank) << (pipe_bits + group_bits)) |
           (static_cast<uint64_t>(pipe) << group_bits) | (total & group_mask);
}
}  // namespace ref

int main() {
    // 1) every element size, modes 2 / 4, several pitches and swizzles: equal
    //    to the reference, and a permutation (no two elements collide).
    for (const uint32_t bpe : {1u, 2u, 4u, 8u, 16u}) {
        for (const uint32_t pitch : {32u, 64u, 128u}) {
            const uint32_t height = 64;
            for (const uint32_t swizzle : {0u, 0x100u, 0x200u, 0x500u, 0x700u}) {
                std::set<uint32_t> seen2, seen4;
                for (uint32_t y = 0; y < height; ++y) {
                    for (uint32_t x = 0; x < pitch; ++x) {
                        const uint32_t m2 = latte::tiled_offset(x, y, pitch, 2, swizzle, bpe);
                        const uint32_t m4 = latte::tiled_offset(x, y, pitch, 4, swizzle, bpe);
                        require(m2 == ref::micro_tiled(x, y, bpe * 8, pitch),
                                "1D thin1 offset matches addrlib reference");
                        require(m4 == ref::macro_tiled(x, y, bpe * 8, pitch,
                                                       (swizzle >> 8) & 1u,
                                                       (swizzle >> 9) & 3u),
                                "2D thin1 offset matches addrlib reference");
                        require(m2 % bpe == 0 && m4 % bpe == 0, "element aligned");
                        require(seen2.insert(m2).second, "1D offsets are unique");
                        require(seen4.insert(m4).second, "2D offsets are unique");
                    }
                }
                const uint32_t bytes = pitch * height * bpe;
                require(*seen2.rbegin() < bytes && *seen4.rbegin() < bytes,
                        "offsets stay inside the surface");
            }
        }
    }

    // 2) hand-checked 8 bpp / 16 bpp micro-tile orders (the pmgrain bug).
    require(latte::micro_pixel_index(0, 1, 1) == 16, "8 bpp: y0 is bit 4");
    require(latte::micro_pixel_index(0, 2, 1) == 8, "8 bpp: y1 is bit 3");
    require(latte::micro_pixel_index(7, 0, 1) == 7, "8 bpp: x0..x2 are bits 0..2");
    require(latte::micro_pixel_index(0, 1, 2) == 8, "16 bpp: y0 is bit 3");
    require(latte::micro_pixel_index(4, 0, 2) == 4, "16 bpp: x2 is bit 2");
    require(latte::micro_pixel_index(0, 1, 4) == 4, "32 bpp: y0 is bit 2");
    require(latte::micro_pixel_index(0, 1, 8) == 2, "64 bpp: y0 is bit 1");
    require(latte::micro_pixel_index(0, 1, 16) == 1, "128 bpp: y0 is bit 0");
    // linear modes ignore tiling
    require(latte::tiled_offset(5, 3, 64, 1, 0x700, 1) == 3 * 64 + 5, "linear 8 bpp");
    require(latte::tiled_offset(5, 3, 64, 0, 0, 4) == (3 * 64 + 5) * 4, "linear general");

    // 3) the legacy functions (NWIIU_TILE_LEGACY=1) are exactly the old ones:
    //    renderer differs only for 1 / 2 byte elements, copy path for every size
    //    but 2 / 4 bytes (and 2 bytes in 2D through the 2048-byte macro tile).
    uint32_t r_diff[17]{}, c_diff[17]{};
    for (const uint32_t bpe : {1u, 2u, 4u, 8u, 16u}) {
        for (uint32_t y = 0; y < 32; ++y) {
            for (uint32_t x = 0; x < 64; ++x) {
                for (const uint32_t mode : {2u, 4u}) {
                    const uint32_t good = latte::tiled_offset(x, y, 64, mode, 0, bpe);
                    r_diff[bpe] += latte::legacy_renderer_offset(x, y, 64, mode, 0, bpe) != good;
                    c_diff[bpe] += latte::legacy_copy_offset(x, y, 64, mode, 0, bpe) != good;
                }
            }
        }
    }
    require(r_diff[1] > 0 && r_diff[2] > 0, "legacy renderer scrambles 8/16 bpp");
    require(r_diff[4] == 0 && r_diff[8] == 0 && r_diff[16] == 0,
            "legacy renderer was right for 32/64/128 bpp");
    require(c_diff[4] == 0, "legacy copy path was right for 32 bpp");
    require(c_diff[1] > 0 && c_diff[2] > 0 && c_diff[8] > 0 && c_diff[16] > 0,
            "legacy copy path wrong for 8/16/64/128 bpp");

    // 4) round trip: a synthetic R8 texture tiled with the reference decodes
    //    back to the source image (what decode_r8 does per texel).
    {
        const uint32_t w = 64, h = 32;
        std::vector<uint8_t> source(w * h), tiled(w * h), back(w * h);
        for (uint32_t i = 0; i < w * h; ++i) source[i] = static_cast<uint8_t>(i * 37u + 11u);
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x)
                tiled[ref::macro_tiled(x, y, 8, w, 0, 0)] = source[y * w + x];
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x)
                back[y * w + x] = tiled[latte::tiled_offset(x, y, w, 4, 0, 1)];
        require(back == source, "R8 2D-tiled round trip");
        size_t wrong = 0;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x)
                wrong += tiled[latte::legacy_renderer_offset(x, y, w, 4, 0, 1)] !=
                         source[y * w + x];
        require(wrong > w * h / 2, "legacy R8 decode scrambles most texels");
    }

    std::puts("latte_tiling_test: PASS");
    return 0;
}

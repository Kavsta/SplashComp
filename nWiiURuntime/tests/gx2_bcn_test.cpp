#include "runtime/gx2_bcn.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

using nwii::runtime::decode_bcn_channel;

static void require(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        std::exit(1);
    }
}

// pmspike: band split for the threaded BCn decode covers every block row once.
static void test_bcn_bands() {
    using nwii::runtime::bcn_band;
    using nwii::runtime::bcn_decode_bands;
    if (bcn_decode_bands(128, 128) != 1) { std::fprintf(stderr, "FAIL small texture one band\n"); std::exit(1); }
    if (bcn_decode_bands(512, 128) != 2) { std::fprintf(stderr, "FAIL 32 block rows -> 2 bands\n"); std::exit(1); }
    if (bcn_decode_bands(256, 256) != 4) { std::fprintf(stderr, "FAIL 256x256 -> 4 bands of 16 rows\n"); std::exit(1); }
    if (bcn_decode_bands(1024, 32) != 1) { std::fprintf(stderr, "FAIL 8 block rows -> 1 band\n"); std::exit(1); }
    if (bcn_decode_bands(1024, 1024) != 4) { std::fprintf(stderr, "FAIL 1024 -> 4 bands\n"); std::exit(1); }
    for (const uint32_t h : {512u, 1000u, 1024u, 2048u, 723u}) {
        const uint32_t bands = bcn_decode_bands(1024, h);
        uint32_t next = 0;
        for (uint32_t t = 0; t < bands; ++t) {
            const auto [lo, hi] = bcn_band(t, bands, h);
            if (lo != next || hi < lo) { std::fprintf(stderr, "FAIL bands contiguous\n"); std::exit(1); }
            next = hi;
        }
        if (next != (h + 3) / 4) { std::fprintf(stderr, "FAIL bands cover all rows\n"); std::exit(1); }
    }
}

// pmsblock: BC1 decode of narrow / short textures (1x32 colour ramps, 2x2 and
// 3x5 mip-tail levels) against a per-texel reference written from the spec.
static void ref_bc1_texel(const uint8_t* b, uint32_t x, uint32_t y, uint8_t out[4]) {
    const uint32_t c0 = b[0] | (b[1] << 8), c1 = b[2] | (b[3] << 8);
    const uint32_t idx = (b[4 + y] >> (2 * x)) & 3u;  // one index byte per row
    const auto ch = [](uint32_t c, int i) -> uint32_t {
        return i == 0 ? ((c >> 11) & 31) * 255 / 31 : i == 1 ? ((c >> 5) & 63) * 255 / 63 : (c & 31) * 255 / 31;
    };
    for (int i = 0; i < 3; ++i) {
        const uint32_t a = ch(c0, i), z = ch(c1, i);
        out[i] = static_cast<uint8_t>(idx == 0 ? a : idx == 1 ? z
                                     : c0 > c1 ? (idx == 2 ? (2 * a + z) / 3 : (a + 2 * z) / 3)
                                               : (idx == 2 ? (a + z) / 2 : 0));
    }
    out[3] = (c0 <= c1 && idx == 3) ? 0 : 255;
}

static void test_bc1_narrow() {
    using nwii::runtime::bc1_block_rgba;
    using nwii::runtime::bcn_store_block;
    const uint32_t sizes[][2] = {{1, 32}, {1, 1}, {2, 2}, {3, 5}, {4, 4}, {5, 3}, {32, 1}, {7, 9}};
    uint32_t seed = 12345;
    const auto rnd = [&] { seed = seed * 1103515245u + 12345u; return static_cast<uint8_t>(seed >> 16); };
    for (const auto& sz : sizes) {
        const uint32_t w = sz[0], h = sz[1], bw = (w + 3) / 4, bh = (h + 3) / 4;
        std::vector<uint8_t> blocks(bw * bh * 8);
        for (auto& v : blocks) v = rnd();
        if (blocks.size() >= 16) {  // force both BC1 modes to appear
            blocks[0] = 0x00; blocks[1] = 0xF8; blocks[2] = 0x1F; blocks[3] = 0x00;  // c0 > c1
            blocks[8] = 0x1F; blocks[9] = 0x00; blocks[10] = 0x00; blocks[11] = 0xF8;  // c0 <= c1
        }
        const uint8_t canary = 0xA5;
        std::vector<uint8_t> img(w * h * 4 + 64, canary);
        for (uint32_t by = 0; by < bh; ++by)
            for (uint32_t bx = 0; bx < bw; ++bx)
                bcn_store_block(bc1_block_rgba(&blocks[(by * bw + bx) * 8]), bx, by, w, h, img.data());
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                uint8_t ref[4];
                ref_bc1_texel(&blocks[((y / 4) * bw + x / 4) * 8], x % 4, y % 4, ref);
                for (int c = 0; c < 4; ++c)
                    if (img[(y * w + x) * 4 + c] != ref[c]) {
                        std::fprintf(stderr, "FAIL bc1 %ux%u texel %u,%u ch%d got %u want %u\n", w, h, x, y,
                                     c, img[(y * w + x) * 4 + c], ref[c]);
                        std::exit(1);
                    }
            }
        for (size_t i = w * h * 4; i < img.size(); ++i)
            require(img[i] == canary, "bc1 store clips: no write past width x height");
    }
}

static void test_bc2_alpha_and_color() {
    const std::array<uint8_t, 16> block{
        0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE,
        0x1F, 0x00, 0x00, 0xF8, 0xE4, 0xE4, 0xE4, 0xE4,
    };
    const auto texels = nwii::runtime::bc2_block_rgba(block.data());
    const std::array<std::array<uint8_t, 3>, 4> colors{
        {{0, 0, 255}, {255, 0, 0}, {85, 0, 170}, {170, 0, 85}}};
    for (size_t i = 0; i < texels.size(); ++i) {
        const auto& rgb = colors[i % 4];
        require(std::equal(rgb.begin(), rgb.end(), texels[i].begin()),
                "bc2 always uses four opaque color endpoints/interpolants");
        require(texels[i][3] == i * 17, "bc2 low nibble first and full alpha range");
    }
}

// cscemu NWIIU_TEX_BC_NATIVE: component maps the native BCn path may take
// (CPU decode + map == native sampler), host format choice, block detile.
static void test_bc_native() {
    using nwii::runtime::HostFormat;
    using nwii::runtime::bc_detile_blocks;
    using nwii::runtime::bc_native_block_bytes;
    using nwii::runtime::bc_native_host;
    using nwii::runtime::bc_native_map_ok;
    require(bc_native_block_bytes(0x31) == 8 && bc_native_block_bytes(0x431) == 8, "bc1 8 bytes");
    require(bc_native_block_bytes(0x33) == 16 && bc_native_block_bytes(0x35) == 16, "bc3/bc5 16 bytes");
    require(bc_native_block_bytes(0x34) == 8, "bc4 8 bytes");
    require(bc_native_block_bytes(0x32) == 0 && bc_native_block_bytes(0x1A) == 0, "bc2/rgba8 not taken");
    // BC1/BC3: identity only
    require(bc_native_map_ok(0x31, 0x00010203u), "bc1 identity");
    require(!bc_native_map_ok(0x31, 0x00010205u), "bc1 alpha-one map differs (punch-through alpha)");
    require(!bc_native_map_ok(0x33, 0x03020100u), "bc3 swizzle differs");
    require(!bc_native_map_ok(0x33, 0x00000000u), "bc3 replicate R differs");
    // BC4 decodes (R,0,0,255): selectors 1/2/4 give 0 for G/B, 3/5 give 255 for A
    require(bc_native_map_ok(0x34, 0x00010203u), "bc4 identity");
    require(bc_native_map_ok(0x34, 0x00040405u), "bc4 (R,0,0,1)");
    require(bc_native_map_ok(0x34, 0x00020103u), "bc4 G/B swapped zeros");
    require(!bc_native_map_ok(0x34, 0x00000005u), "bc4 replicate R (COMP_REPLICATE) differs");
    require(!bc_native_map_ok(0x34, 0x00010200u), "bc4 R into alpha differs");
    require(!bc_native_map_ok(0x34, 0x05010203u), "bc4 one in red differs");
    // BC5 decodes (R,G,0,255)
    require(bc_native_map_ok(0x35, 0x00010203u), "bc5 identity");
    require(bc_native_map_ok(0x35, 0x00010405u), "bc5 (R,G,0,1)");
    require(!bc_native_map_ok(0x35, 0x01000405u), "bc5 R/G swap differs");
    require(!bc_native_map_ok(0x35, 0x00010505u), "bc5 one in blue differs");
    require(!bc_native_map_ok(0x1A, 0x00010203u), "rgba8 never native");
    // host format
    require(bc_native_host(0x31, 0x00010203u, 64, 32, false) == HostFormat::bc1, "bc1 unorm");
    require(bc_native_host(0x431, 0x00010203u, 64, 32, false) == HostFormat::bc1, "bc1 srgb-typed w/o TEX_SRGB = unorm (as the RGBA8 path)");
    require(bc_native_host(0x431, 0x00010203u, 64, 32, true) == HostFormat::bc1_srgb, "bc1 srgb");
    require(bc_native_host(0x433, 0x00010203u, 64, 32, true) == HostFormat::bc3_srgb, "bc3 srgb");
    require(bc_native_host(0x33, 0x00010203u, 64, 32, true) == HostFormat::bc3, "bc3 unorm");
    require(bc_native_host(0x34, 0x00040405u, 8, 8, false) == HostFormat::bc4, "bc4 unorm");
    require(bc_native_host(0x35, 0x00010203u, 8, 8, false) == HostFormat::bc5, "bc5 unorm");
    require(!bc_native_host(0x235, 0x00010203u, 8, 8, false), "bc5 snorm stays CPU");
    require(!bc_native_host(0x234, 0x00010203u, 8, 8, false), "bc4 snorm stays CPU");
    require(!bc_native_host(0x434, 0x00010203u, 8, 8, true), "bc4 srgb not a thing");
    require(!bc_native_host(0x131, 0x00010203u, 8, 8, false), "uint BC stays CPU");
    require(!bc_native_host(0x31, 0x00010203u, 202, 320, false), "width not a block multiple");
    require(!bc_native_host(0x31, 0x00010203u, 64, 30, false), "height not a block multiple");
    require(!bc_native_host(0x31, 0x00010203u, 0, 0, false), "empty");
    require(!bc_native_host(0x31, 0x00000000u, 64, 64, false), "map mismatch");
    // detile: 3x2 blocks of 8 bytes stored in reverse block order
    const uint32_t bw = 3, bh = 2, bb = 8;
    std::vector<uint8_t> src(bw * bh * bb);
    const auto off = [&](uint32_t bx, uint32_t by) -> size_t {
        return static_cast<size_t>(bw * bh - 1 - (by * bw + bx)) * bb;
    };
    for (uint32_t by = 0; by < bh; ++by)
        for (uint32_t bx = 0; bx < bw; ++bx)
            for (uint32_t i = 0; i < bb; ++i)
                src[off(bx, by) + i] = static_cast<uint8_t>(16 * (by * bw + bx) + i);
    std::vector<uint8_t> out;
    require(bc_detile_blocks(12, 8, bb, src.data(), src.size(), off, out), "detile ok");
    require(out.size() == src.size(), "detile size");
    bool linear = true;
    for (uint32_t b = 0; b < bw * bh; ++b)
        for (uint32_t i = 0; i < bb; ++i) linear &= out[b * bb + i] == 16 * b + i;
    require(linear, "detile row-major block order");
    // partial edge blocks: 10x6 texels = 3x2 blocks
    require(bc_detile_blocks(10, 6, bb, src.data(), src.size(), off, out) && out.size() == src.size(),
            "detile rounds up to whole blocks");
    // out-of-range block offset -> false
    const auto bad = [&](uint32_t bx, uint32_t by) -> size_t { return bx == 2 && by == 1 ? src.size() - 4 : 0; };
    require(!bc_detile_blocks(12, 8, bb, src.data(), src.size(), bad, out), "detile rejects block past surface");
}

int main() {
    test_bc2_alpha_and_color();
    test_bc_native();
    test_bcn_bands();
    test_bc1_narrow();
    // unsigned 8-step: e0=255 e1=0, index p -> palette entry p&7
    uint8_t b[8] = {255, 0, 0, 0, 0, 0, 0, 0};
    // pixels 0..7 take indices 0..7 (3 bits each, little endian bit stream)
    uint64_t idx = 0;
    for (uint32_t p = 0; p < 8; ++p) idx |= static_cast<uint64_t>(p) << (3 * p);
    for (int i = 0; i < 6; ++i) b[2 + i] = static_cast<uint8_t>(idx >> (8 * i));
    auto u = decode_bcn_channel(b, false);
    require(u[0] == 255 && u[1] == 0, "unorm endpoints");
    require(u[2] == (6 * 255) / 7 && u[7] == (1 * 255) / 7, "unorm 8-step interp");
    // unsigned 6-step: e0 <= e1 -> entries 6,7 are 0 and 255
    b[0] = 10; b[1] = 200;
    u = decode_bcn_channel(b, false);
    require(u[6] == 0 && u[7] == 255, "unorm 6-step extras");
    // signed 8-step: e0=127 e1=-127 (0x81) -> symmetric palette
    b[0] = 127; b[1] = 0x81;
    auto s = decode_bcn_channel(b, true);
    require(static_cast<int8_t>(s[0]) == 127 && static_cast<int8_t>(s[1]) == -127,
            "snorm endpoints");
    require(static_cast<int8_t>(s[4]) == ((4 * 127 + 3 * -127) / 7) &&
                static_cast<int8_t>(s[2]) == ((6 * 127 + 1 * -127) / 7),
            "snorm 8-step interp is signed");
    // signed: -128 clamps to -127
    b[0] = 0x80; b[1] = 0x80;
    s = decode_bcn_channel(b, true);
    require(static_cast<int8_t>(s[0]) == -127, "snorm -128 clamps to -127");
    // signed 6-step extras are -127 and 127
    b[0] = 0xF0; b[1] = 0x10;  // -16, 16: e0 < e1 -> 6-step
    s = decode_bcn_channel(b, true);
    require(static_cast<int8_t>(s[6]) == -127 && static_cast<int8_t>(s[7]) == 127,
            "snorm 6-step extras");
    // pmspike2 component map: fast form == reference for every selector
    // value class (0-5 and out of range), identity and random maps.
    {
        uint32_t seed = 99;
        const auto next = [&] { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
        std::vector<uint32_t> maps{0x00010203u, 0x03020100u, 0x00000000u, 0x04050405u,
                                   0x00040405u, 0x070000FFu, 0x01010101u, 0x05040302u};
        for (int i = 0; i < 300; ++i) {
            uint32_t m = 0;
            for (int c = 0; c < 4; ++c) m = (m << 8) | (next() % 9 == 0 ? next() & 0xFFu : next() % 6);
            maps.push_back(m);
        }
        bool same = true;
        for (const uint32_t m : maps) {
            for (const uint8_t one : {uint8_t{255}, uint8_t{127}}) {
                std::vector<uint8_t> a(4 * 37 + 4), b;
                for (auto& x : a) x = static_cast<uint8_t>(next());
                b = a;
                nwii::runtime::component_map_reference(m, a.data(), a.size(), one);
                nwii::runtime::component_map_fast(m, b.data(), b.size(), one);
                same &= a == b;
            }
        }
        require(same, "component_map_fast == reference");
        std::vector<uint8_t> id{1, 2, 3, 4, 5, 6, 7, 8};
        nwii::runtime::component_map_fast(0x00010203u, id.data(), id.size(), 255);
        require(id == std::vector<uint8_t>{1, 2, 3, 4, 5, 6, 7, 8}, "identity map leaves texels");
        std::vector<uint8_t> sw{1, 2, 3, 4};
        nwii::runtime::component_map_fast(0x02010405u, sw.data(), sw.size(), 127);
        require(sw == std::vector<uint8_t>{3, 2, 0, 127}, "swizzle with 0 and one");
    }
    std::puts("gx2_bcn_test ok");
    return 0;
}

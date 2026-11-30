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

int main() {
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

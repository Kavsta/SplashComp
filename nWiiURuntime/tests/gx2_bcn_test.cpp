#include "runtime/gx2_bcn.h"

#include <cstdio>
#include <cstdlib>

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

int main() {
    test_bcn_bands();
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
    std::puts("gx2_bcn_test ok");
    return 0;
}

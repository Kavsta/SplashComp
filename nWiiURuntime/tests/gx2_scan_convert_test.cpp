#include <random>
#include "runtime/gx2_scan_convert.h"
#include "test_support.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

namespace {
using namespace nwii::runtime;

void test_transfer_table() {
    test::require(scan_transfer(0x816, 0x41A) == ScanTransfer::encode,
                  "float linear -> sRGB scan encodes");
    test::require(scan_transfer(0x01A, 0x41A) == ScanTransfer::encode,
                  "unorm RGBA8 -> sRGB scan encodes");
    test::require(scan_transfer(0x41A, 0x41A) == ScanTransfer::none,
                  "sRGB -> sRGB scan is a plain copy");
    test::require(scan_transfer(0x01A, 0x01A) == ScanTransfer::none &&
                      scan_transfer(0x816, 0x01A) == ScanTransfer::none,
                  "linear scan buffer never converts a linear source");
    test::require(scan_transfer(0x41A, 0x01A) == ScanTransfer::decode,
                  "sRGB source -> linear scan decodes");
    test::require(gx2_format_is_srgb(0x41A) && !gx2_format_is_srgb(0x816),
                  "sRGB type bit");
    test::require(!scan_srgb_enabled(nullptr) && !scan_srgb_enabled("") &&
                      !scan_srgb_enabled("0") && scan_srgb_enabled("1"),
                  "gate parsing");
}

void test_curve_points() {
    test::require(linear_to_srgb8(0.0f) == 0, "0 -> 0");
    test::require(linear_to_srgb8(0.0031308f) == 10, "toe end -> 10");
    const uint8_t mid = linear_to_srgb8(0.2140f);
    test::require(mid == 127 || mid == 128, "0.214 -> 127/128");
    test::require(linear_to_srgb8(1.0f) == 255, "1 -> 255");
    test::require(linear_to_srgb8(2.0f) == 255, "2 clamps to 255");
    test::require(linear_to_srgb8(-1.0f) == 0, "negative clamps to 0");
    test::require(linear_to_srgb8(std::numeric_limits<float>::quiet_NaN()) == 0,
                  "NaN -> 0");
    test::require(linear_to_srgb8(std::numeric_limits<float>::infinity()) == 255,
                  "inf -> 255");
    // measured harbour point: linear 0.8314 (212/255) encodes to ~ 235
    test::require(linear_to_srgb8(212.0f / 255.0f) >= 234 &&
                      linear_to_srgb8(212.0f / 255.0f) <= 236,
                  "212/255 -> ~235");
}

void test_monotonic_and_roundtrip() {
    uint8_t prev = 0;
    for (int i = 0; i <= 4096; ++i) {
        const uint8_t v = linear_to_srgb8(static_cast<float>(i) / 4096.0f);
        test::require(v >= prev, "encode is monotonic");
        prev = v;
    }
    const auto& table = srgb_encode_table();
    for (size_t i = 0; i < 256; ++i) {
        test::require(table[i] == linear_to_srgb8(static_cast<float>(i) / 255.0f),
                      "table equals the curve");
    }
    int worst = 0;
    for (int s = 8; s < 256; ++s) {  // dark codes quantise coarsely in linear8
        const uint8_t lin = srgb8_to_linear8(static_cast<uint8_t>(s));
        worst = std::max(worst, std::abs(static_cast<int>(table[lin]) - s));
    }
    test::require(worst <= 6, "decode then encode returns within 6 codes");
}

void test_rgba8_in_place() {
    uint8_t px[8] = {0, 128, 255, 77, 255, 10, 20, 200};
    scan_convert_rgba8(ScanTransfer::encode, px, 2);
    test::require(px[0] == 0 && px[1] == srgb_encode_table()[128] && px[2] == 255 &&
                      px[3] == 77 && px[4] == 255 && px[7] == 200,
                  "encode touches rgb only, alpha kept");
    uint8_t same[4] = {1, 2, 3, 4};
    scan_convert_rgba8(ScanTransfer::none, same, 1);
    test::require(same[0] == 1 && same[1] == 2 && same[2] == 3, "none is identity");
}

void test_raw_float_encode() {
    // R11G11B10F texel: R = 1.0 (exp 15, man 0 -> 0x3C0), G = 0, B = 0.5 (exp 14 -> 0x1C0 in 10 bits)
    const uint32_t word = 0x3C0u | (0u << 11) | (0x1C0u << 22);
    uint8_t raw[4];
    std::memcpy(raw, &word, 4);
    const auto out = encode_raw_to_srgb_rgba8(HostFormat::r11g11b10f, 4, raw, 1);
    test::require(out[0] == 255 && out[1] == 0 &&
                      out[2] == linear_to_srgb8(0.5f) && out[3] == 255,
                  "R11G11B10F texel encodes");
}

// The fast paths must equal the generic per-texel loop for every code.
void test_fast_paths_match_generic() {
    set_scan_rgb10_table_for_test(true);
    const auto generic = [](HostFormat f, uint32_t bpt, const uint8_t* raw) {
        float v[4];
        texel_to_float4(f, raw, v);
        return std::array<uint8_t, 4>{linear_to_srgb8(v[0]), linear_to_srgb8(v[1]),
                                      linear_to_srgb8(v[2]), unorm8(v[3])};
    };
    uint32_t seed = 12345;
    const auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return seed; };
    for (int i = 0; i < 20000; ++i) {
        uint32_t w = rnd();
        uint8_t raw[8];
        std::memcpy(raw, &w, 4);
        const auto out = encode_raw_to_srgb_rgba8(HostFormat::r11g11b10f, 4, raw, 1);
        const auto ref = generic(HostFormat::r11g11b10f, 4, raw);
        test::require(std::memcmp(out.data(), ref.data(), 4) == 0, "r11g11b10f fast == generic");
        const uint32_t w2 = rnd();
        std::memcpy(raw + 4, &w2, 4);
        const auto out16 = encode_raw_to_srgb_rgba8(HostFormat::rgba16f, 8, raw, 1);
        const auto ref16 = generic(HostFormat::rgba16f, 8, raw);
        test::require(std::memcmp(out16.data(), ref16.data(), 4) == 0, "rgba16f fast == generic");
        const auto out10 = encode_raw_to_srgb_rgba8(HostFormat::rgb10a2, 4, raw, 1);
        const auto ref10 = generic(HostFormat::rgb10a2, 4, raw);
        test::require(std::memcmp(out10.data(), ref10.data(), 4) == 0, "rgb10a2 fast == generic");
    }
}
}  // namespace

// hitches: NWIIU_SCAN_ASYNC=0 encoded scan_w * scan_h texels (the presented
// size, MetalFX up x included) from a readback of the target's own texels.
void test_scan_readback_texels() {
    // 1280x720 RG11B10F target, scale 1, presented 2x (MetalFX): 921600 texels
    const size_t raw_bytes = size_t{1280} * 720 * 4;
    test::require(scan_readback_texels(1280, 720, 1, raw_bytes, 4) == size_t{1280} * 720,
                  "readback texels = target texels, not the 2x present size");
    test::require(scan_readback_texels(640, 360, 2, raw_bytes, 4) == size_t{1280} * 720,
                  "scaled target: width * scale x height * scale");
    test::require(scan_readback_texels(1280, 720, 1, raw_bytes / 2, 4) == size_t{1280} * 360,
                  "a short readback clamps");
    test::require(scan_readback_texels(1280, 720, 1, raw_bytes, 0) == 0, "zero texel size");
    test::require(scan_readback_texels(0, 720, 1, raw_bytes, 4) == 0, "empty target");
    // the encode over the clamped count stays inside the buffer (ASan / guard)
    const uint32_t w = 8, h = 4;
    std::vector<uint8_t> raw(size_t{w} * h * 4 + 4, 0);
    const uint32_t guard = 0xDEADBEEFu;
    std::memcpy(raw.data() + size_t{w} * h * 4, &guard, 4);
    const size_t n = scan_readback_texels(w, h, 1, size_t{w} * h * 4, 4);
    const auto out = encode_raw_to_srgb_rgba8(HostFormat::r11g11b10f, 4, raw.data(), n);
    test::require(out.size() == size_t{w} * h * 4, "encoded the target's texels only");
}

// review round 1: the renderer's sizing of the TV scan copy (scan_sync_size)
// and the synchronous encode (scan_sync_encode), MetalFX 2x on a 1280x720
// RG11B10F target: the encode reads exactly the 1x readback and returns the
// 1x scaler input; the presented texture is 2x.
void test_scan_sync_metalfx_2x() {
    const ScanSyncSize s = scan_sync_size(1280, 720, 1, 2);
    test::require(s.in_w == 1280 && s.in_h == 720 && s.up == 2 && s.present_w == 2560 &&
                      s.present_h == 1440,
                  "MetalFX 2x: scaler input 1x, presented texture 2x");
    const ScanSyncSize r = scan_sync_size(640, 360, 2, 1);
    test::require(r.in_w == 1280 && r.in_h == 720 && r.present_w == 1280, "res-scaled target, no MetalFX");
    // a readback of exactly the 1x target (ASan catches a read past it)
    std::vector<uint8_t> raw(size_t{s.in_w} * s.in_h * 4);
    for (size_t i = 0; i < raw.size(); ++i) raw[i] = static_cast<uint8_t>(i * 131u + 7u);
    const auto px = scan_sync_encode(HostFormat::r11g11b10f, 4, raw, s);
    test::require(px.size() == size_t{1280} * 720 * 4, "encoded frame = scaler input size, not 2560x1440");
    const auto ref = encode_raw_to_srgb_rgba8(HostFormat::r11g11b10f, 4, raw.data(), size_t{1280} * 720);
    test::require(px == ref, "same bytes as encoding the target texels");
    // a short readback is encoded as far as it goes, the rest stays zero
    std::vector<uint8_t> half(raw.begin(), raw.begin() + static_cast<long>(raw.size() / 2));
    const auto ph = scan_sync_encode(HostFormat::r11g11b10f, 4, half, s);
    test::require(ph.size() == px.size() &&
                      std::equal(ph.begin(), ph.begin() + static_cast<long>(px.size() / 2), px.begin()) &&
                      std::all_of(ph.begin() + static_cast<long>(px.size() / 2), ph.end(),
                                  [](uint8_t b) { return b == 0; }),
                  "short readback: encoded prefix, zero rest");
}

void test_scan_apply_offsets() {
    std::mt19937 rng(5);
    std::vector<uint8_t> src(4096);
    for (auto& b : src) b = static_cast<uint8_t>(rng());
    const uint32_t w = 13, h = 7, pitch = 16;
    std::vector<uint32_t> table(w * h);
    for (auto& o : table) o = (rng() % (src.size() / 4)) * 4;
    for (bool bgra : {false, true}) {
        std::vector<uint8_t> got(pitch * h * 4, 0xEE), want(pitch * h * 4, 0xEE);
        scan_apply_offsets(table.data(), src.data(), got.data(), w, h, pitch, bgra);
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                const uint8_t* q = &src[table[y * w + x]];
                uint8_t* d = &want[(y * pitch + x) * 4];
                d[0] = bgra ? q[2] : q[0];
                d[1] = q[1];
                d[2] = bgra ? q[0] : q[2];
                d[3] = q[3];
            }
        test::require(got == want, "scan_apply_offsets == per-pixel reference");
    }
}

int main() {
    test_scan_readback_texels();
    test_scan_sync_metalfx_2x();
    test_scan_apply_offsets();
    test_fast_paths_match_generic();
    test_transfer_table();
    test_curve_points();
    test_monotonic_and_roundtrip();
    test_rgba8_in_place();
    test_raw_float_encode();
    return 0;
}

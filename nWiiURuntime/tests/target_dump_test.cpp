#include "runtime/target_dump.h"
#include "test_support.h"

#include <cstring>

namespace {
using namespace nwii::runtime;

void test_spec_parse() {
    test::require(!parse_target_dump_spec(nullptr) && !parse_target_dump_spec("") &&
                      !parse_target_dump_spec("x"),
                  "unset / garbage is off");
    const auto a = parse_target_dump_spec("1500");
    test::require(a && a->swap == 1500 && !a->has_range && a->matches_draw(7),
                  "swap only");
    const auto b = parse_target_dump_spec("1500:335-476");
    test::require(b && b->has_range && b->draw_lo == 335 && b->draw_hi == 476 &&
                      b->matches_draw(335) && b->matches_draw(476) &&
                      !b->matches_draw(334) && !b->matches_draw(477),
                  "swap + draw range");
    test::require(!parse_target_dump_spec("1500:5-3") && !parse_target_dump_spec("1500:5") &&
                      !parse_target_dump_spec("1500x"),
                  "bad ranges rejected");
}

void test_crc_and_png_layout() {
    const uint8_t abc[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    test::require(png_crc32(abc, 9) == 0xCBF43926u, "crc32 check value");
    const uint8_t px[] = {255, 0, 0, 255, 0, 255, 0, 128};  // 2x1
    const auto png = png_encode_rgba8(px, 2, 1);
    test::require(png.size() > 40 && png[1] == 'P' && png[2] == 'N' && png[3] == 'G',
                  "png signature");
    test::require(png[16 + 3] == 2 && png[20 + 3] == 1 && png[24] == 8 && png[25] == 6,
                  "IHDR fields");
    test::require(std::memcmp(png.data() + png.size() - 8, "IEND", 4) == 0,
                  "ends with IEND");
    bool found = false;
    for (size_t i = 0; i + 9 < png.size(); ++i) {
        if (png[i] == 0 && std::memcmp(png.data() + i + 1, px, 8) == 0) found = true;
    }
    test::require(found, "raw scanline present in stored deflate block");
    std::vector<uint8_t> big(300 * 300 * 4, 7);
    test::require(png_encode_rgba8(big.data(), 300, 300).size() > big.size(),
                  "multi-block image");
}

void test_float_decode_and_tonemap() {
    float v[4];
    const uint8_t half_one[8] = {0x00, 0x3C, 0x00, 0x40, 0, 0, 0, 0};  // 1.0, 2.0
    texel_to_float4(HostFormat::rg16f, half_one, v);
    test::require(v[0] == 1.0f && v[1] == 2.0f, "half decode");
    const uint8_t snorm[2] = {0x7F, 0x81};  // +1, -1
    texel_to_float4(HostFormat::rg8_snorm, snorm, v);
    test::require(std::fabs(v[0] - 1.0f) < 1e-5f && std::fabs(v[1]) < 1e-5f,
                  "snorm shown as v*0.5+0.5");
    const float f[1] = {3.0f};
    texel_to_float4(HostFormat::r32f, reinterpret_cast<const uint8_t*>(f), v);
    test::require(v[0] == 3.0f, "float32 decode");

    const float hdr[2] = {0.5f, 3.0f};
    DumpStats stats;
    const auto out = dump_rgba8(HostFormat::r32f, 4,
                                reinterpret_cast<const uint8_t*>(hdr), 2, &stats);
    test::require(stats.max[0] == 3.0f && stats.min[0] == 0.5f && stats.nonfinite == 0,
                  "stats keep real range");
    test::require(out[4] > out[0], "HDR ordering preserved");
    test::require(out[4] == unorm8(3.0f / 4.0f), "Reinhard value");
    const uint8_t ldr[8] = {255, 0, 0, 255, 0, 128, 0, 255};
    const auto out2 = dump_rgba8(HostFormat::rgba8, 4, ldr, 2);
    test::require(out2[0] == 255 && out2[5] == 128, "LDR unchanged");
    const float bad[2] = {INFINITY, NAN};
    DumpStats s2;
    dump_rgba8(HostFormat::rg32f, 8, reinterpret_cast<const uint8_t*>(bad), 1, &s2);
    test::require(s2.nonfinite == 2, "non-finite counted");
}

void test_depth_view_roundtrip() {
    for (const float d : {0.0f, 0.25f, 0.5f, 0.999f}) {
        const float q = std::floor(d * 255.0f + 0.0001f);
        const uint8_t px[4] = {
            static_cast<uint8_t>(q),
            static_cast<uint8_t>(std::clamp(d * 255.0f - q, 0.0f, 1.0f) * 255.0f + 0.5f), 0,
            255};
        // the shader writes R = q/255 as an 8-bit value (== q in bytes), G = fraction
        const float back = depth_from_view_texel(px);
        test::require(std::fabs(back - d) < 0.0025f, "depth rebuilt from view texel");
    }
    std::vector<uint8_t> view{0, 0, 0, 255, 255, 0, 0, 255};  // depth 0 and 1
    float range[2];
    const auto grey = depth_to_grey(view.data(), 2, range);
    test::require(range[0] == 0.0f && range[1] == 1.0f && grey[0] == 0 && grey[4] == 255,
                  "grey stretch");
}

void test_file_name() {
    test::require(dump_file_name("t", 1500, 335, 2, 0xF4519800u, 0x21A) ==
                      "t_1500_335_c2_F4519800_21A.png",
                  "file name");
}
}  // namespace

int main() {
    test_spec_parse();
    test_crc_and_png_layout();
    test_float_decode_and_tonemap();
    test_depth_view_roundtrip();
    test_file_name();
    return 0;
}

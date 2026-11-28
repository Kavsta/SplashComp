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

void test_depth_bits_roundtrip() {
    // GLSL unpackUnorm4x8(bits) written to RGBA8 unorm stores the bytes as-is
    // (R = bits & 0xFF); the CPU decode must give the same float back bit for bit.
    const float values[] = {0.0f, 1.0f, 0.95f, 0.9974932f, 0.5f + 1e-7f, 1e-30f};
    std::vector<uint8_t> view;
    for (const float d : values) {
        uint32_t bits;
        std::memcpy(&bits, &d, 4);
        for (int b = 0; b < 4; ++b) {
            const float unorm = static_cast<float>((bits >> (8 * b)) & 0xFFu) / 255.0f;
            view.push_back(static_cast<uint8_t>(std::lround(unorm * 255.0f)));
        }
    }
    const auto back = depth_bits_to_floats(view.data(), std::size(values));
    for (size_t i = 0; i < std::size(values); ++i) {
        test::require(std::memcmp(&back[i], &values[i], 4) == 0, "depth bits exact");
    }
    // 1-ulp neighbours stay distinct (the 16-bit view could not tell them apart)
    test::require(back[3] != std::nextafter(back[3], 2.0f), "ulp kept");
    const auto v = depth_floats_to_view({0.0f, 1.0f});
    float range[2];
    const auto grey = depth_to_grey(v.data(), 2, range);
    test::require(range[0] == 0.0f && range[1] == 1.0f && grey[0] == 0 && grey[4] == 255,
                  "floats -> view -> grey");
}

void test_file_name() {
    test::require(dump_file_name("t", 1500, 335, 2, 0xF4519800u, 0x21A) ==
                      "t_1500_335_c2_F4519800_21A.png",
                  "file name");
}
void test_list_and_in_swap_specs() {
    // old single-swap and global-draw forms still parse unchanged
    const auto old_form = parse_target_dump_spec("1500:335-476");
    test::require(old_form && !old_form->in_swap && old_form->matches(400, 0) &&
                      !old_form->matches(100, 400),
                  "':' range is the global draw number");
    const auto in_swap = parse_target_dump_spec("5200@545-557");
    test::require(in_swap && in_swap->in_swap && in_swap->matches(630999, 545) &&
                      in_swap->matches(1, 557) && !in_swap->matches(546, 558) &&
                      !in_swap->matches(546, 544),
                  "'@' range is the index inside the swap");
    test::require(!parse_target_dump_spec("5200@5") && !parse_target_dump_spec("5200@9-3") &&
                      !parse_target_dump_spec("5200#1-2"),
                  "bad '@' ranges rejected");
    const auto list = parse_target_dump_list("600@0-26,900@0-600,5200@545-557,1500");
    test::require(list && list->entries.size() == 4, "four entries");
    test::require(list->match(600, 99, 26) != nullptr && list->match(600, 99, 27) == nullptr,
                  "swap 600 index range");
    test::require(list->match(1500, 1, 1) != nullptr && list->match(1500, 7, 400) != nullptr,
                  "bare swap = whole swap");
    test::require(list->match(5200, 0, 544) == nullptr && list->match(5200, 0, 545) != nullptr,
                  "swap 5200 index range");
    test::require(list->has_swap(900) && !list->has_swap(901), "has_swap");
    test::require(!parse_target_dump_list("600@0-26,bad") && !parse_target_dump_list("600,") &&
                      !parse_target_dump_list(""),
                  "one bad entry rejects the list");
    const auto ranged = parse_target_dump_list("5300-5460@545-557,10");
    test::require(ranged && ranged->match(5300, 0, 545) && ranged->match(5460, 0, 557) &&
                      !ranged->match(5461, 0, 545) && !ranged->match(5299, 0, 545) &&
                      ranged->match(10, 0, 99) && !parse_target_dump_spec("5460-5300@1-2") &&
                      !parse_target_dump_spec("5-"),
                  "swap ranges lo-hi");
    test::require(parse_exit_swap("5410") == 5410 && parse_exit_swap(nullptr) == 0 &&
                      parse_exit_swap("x") == 0 && parse_exit_swap("12y") == 0,
                  "exit swap");
}

void test_probe_points() {
    const auto p = parse_probe_points("128,662;512,634;640,360");
    test::require(p && p->size() == 3 && (*p)[0] == ProbePoint{128, 662} &&
                      (*p)[2] == ProbePoint{640, 360},
                  "three probes");
    test::require(parse_probe_points("1,2")->size() == 1 && !parse_probe_points("1;2") &&
                      !parse_probe_points("1,2;") && !parse_probe_points("a,b") &&
                      !parse_probe_points(nullptr),
                  "probe parse errors");
    bool clamped = false;
    const auto in = clamp_probe({10, 20}, 1280, 720, &clamped);
    test::require(in == ProbePoint{10, 20} && !clamped, "inside stays");
    const auto out = clamp_probe({2000, 900}, 1024, 512, &clamped);
    test::require(out == ProbePoint{1023, 511} && clamped, "clamped to the target");
    test::require(clamp_probe({5, 5}, 0, 0) == ProbePoint{0, 0}, "empty target");
}

void test_flush_policy() {
    using E = DumpEvent;
    test::require(!dump_flush_needed(E::clear, false, true, false), "nothing pending");
    test::require(!dump_flush_needed(E::draw, true, true, false), "same set draw keeps the group");
    test::require(dump_flush_needed(E::draw, true, false, false), "target set change flushes");
    test::require(dump_flush_needed(E::draw, true, true, true), "sampling a pending target flushes");
    for (const auto e : {E::clear, E::surface_copy, E::depth_copy, E::scan_copy, E::swap}) {
        test::require(dump_flush_needed(e, true, true, false), "GPU event flushes a pending group");
    }
}

void test_stats_counts() {
    // rgba32f: zero, negative, NaN, normal
    const float texels[4][4] = {{0, 0, 0, 1}, {-1, 0.5f, 0, 1}, {NAN, 0, 0, 1}, {0.25f, 0.5f, 1, 1}};
    DumpStats stats;
    (void)dump_rgba8(HostFormat::rgba32f, 16, reinterpret_cast<const uint8_t*>(texels), 4, &stats);
    test::require(stats.zero_texels == 1 && stats.negative_texels == 1 && stats.nonfinite == 1 &&
                      stats.texels == 4 && stats.max[2] == 1.0f && stats.min[0] == -1.0f,
                  "zero / negative / non-finite counts and ranges");
}

void test_indexed_names_probe_line_hash() {
    test::require(dump_file_name_indexed("t", 5200, 551, 3, 0xF4FA7000u, 0xA07, false) ==
                      "t_5200_i551_c3_F4FA7000_A07.png" &&
                      dump_file_name_indexed("t", 600, 0, 0, 0xF4000800u, 0x816, true) ==
                          "t_600_i0_c0_F4000800_816_pre.png",
                  "indexed file names");
    const float rgba[4] = {0.5f, 0.25f, 0.0f, 1.0f};
    test::require(format_probe_line(5200, 551, 630985, 0, false, {128, 662}, 0x816, rgba) ==
                      "TPROBE swap=5200 i=551 d=630985 c0 post x=128 y=662 fmt=816 "
                      "rgba=0.5,0.25,0,1 ps=00000000" &&
                      format_probe_line(1, 2, 3, 0, true, {1, 2}, 0x816, rgba, 0x6000BFF0u)
                              .find(" pre ") != std::string::npos,
                  "probe line");
    const uint8_t abc[] = {'a', 'b', 'c'};
    test::require(hex_bytes(abc, 3) == "616263" && hex_bytes(abc, 0).empty(), "hex_bytes");
    test::require(fnv1a64(nullptr, 0) == 0xcbf29ce484222325ull &&
                      fnv1a64(abc, 3) == 0xe71fa2190541574bull && hex64(1) == "0000000000000001",
                  "fnv1a64 known values");
}

void test_uniform_vector_format() {
    // guest word 0x0000803F read big-endian = 1.0f little-endian
    test::require(format_uniform_vector({0x0000803Fu, 0x0000803Fu, 0u, 0x000080BFu}) ==
                      "(1,1,0,-1)[0000803F 0000803F 00000000 000080BF]",
                  "uniform words are byte swapped for the float");
}
}  // namespace

int main() {
    test_spec_parse();
    test_crc_and_png_layout();
    test_float_decode_and_tonemap();
    test_depth_view_roundtrip();
    test_depth_bits_roundtrip();
    test_file_name();
    test_list_and_in_swap_specs();
    test_probe_points();
    test_flush_policy();
    test_stats_counts();
    test_indexed_names_probe_line_hash();
    test_uniform_vector_format();
    return 0;
}

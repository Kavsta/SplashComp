#include "runtime/res_scale.h"
#include "test_support.h"

#include <map>
#include <string>

namespace {
using namespace nwii::runtime::resscale;

void test_parse_scale() {
    test::require(parse_scale(nullptr) == 1, "unset = 1");
    test::require(parse_scale("") == 1, "empty = 1");
    test::require(parse_scale("1") == 1, "1 = 1");
    test::require(parse_scale("2") == 2 && parse_scale("3") == 3 && parse_scale("4") == 4, "2..4");
    test::require(parse_scale("5") == 1 && parse_scale("0") == 1, "out of range = 1");
    test::require(parse_scale("-2") == 1 && parse_scale("2x") == 1 && parse_scale("22") == 1 &&
                      parse_scale("two") == 1,
                  "junk = 1");
}

void test_parse_targets() {
    const std::vector<Size> def{{1280, 720}};
    test::require(parse_targets(nullptr, def) == def, "null keeps default");
    test::require(parse_targets("", def) == def, "empty keeps default");
    auto v = parse_targets("1920x1080", def);
    test::require(v.size() == 1 && v[0] == Size{1920, 1080}, "single entry");
    v = parse_targets("1280x720,1920x1080,640x360", def);
    test::require(v.size() == 3 && v[2] == Size{640, 360}, "three entries");
    v = parse_targets("junk,1920x1080,x5,10x,-5x7,0x9,99999x1,1280x720abc", def);
    test::require(v.size() == 1 && v[0] == Size{1920, 1080}, "malformed entries dropped, good one kept");
    test::require(parse_targets("junk,,x", def) == def, "all malformed keeps default");
}

void test_scale_for() {
    Config c;
    test::require(scale_for(c, 1280, 720) == 1, "off by default");
    c.scale = 2;
    test::require(scale_for(c, 1280, 720) == 2, "allowlisted TV size scales");
    test::require(scale_for(c, 854, 480) == 1, "GamePad size not scaled");
    test::require(scale_for(c, 1024, 1024) == 1, "shadow map not scaled");
    test::require(scale_for(c, 640, 360) == 1, "half-res target not scaled");
    c.targets = {{1920, 1080}};
    test::require(scale_for(c, 1280, 720) == 1 && scale_for(c, 1920, 1080) == 2, "custom allowlist");
}

void test_env() {
    std::map<std::string, std::string> env;
    auto get = [&](const char* k) -> const char* {
        auto it = env.find(k);
        return it == env.end() ? nullptr : it->second.c_str();
    };
    test::require(!config_from_env(get).on(), "default off");
    env["NWIIU_RES_SCALE"] = "2";
    env["NWIIU_RES_SCALE_TARGETS"] = "1920x1080";
    auto c = config_from_env(get);
    test::require(c.on() && c.scale == 2 && c.targets.size() == 1 && c.targets[0].w == 1920, "env parsed");
}

void test_scale_rect() {
    const auto r = scale_rect({10, 20, 300, 200}, 2);
    test::require(r.x == 20 && r.y == 40 && r.w == 600 && r.h == 400, "rect scales");
    const auto q = scale_scissor({3, 5, 100, 50}, 3);
    test::require(q == RectI{9, 15, 300, 150}, "scissor scales");
    // a full-target viewport/scissor in guest pixels stays the full scaled target
    const auto full = scale_rect({0, 0, 1280, 720}, 2);
    test::require(full.w == 2560 && full.h == 1440, "full viewport = full scaled target");
}

void test_upsample_reduce_roundtrip() {
    // 3x2 RGBA8 with distinct texels
    std::vector<uint8_t> src(3 * 2 * 4);
    for (size_t i = 0; i < src.size(); ++i) {
        src[i] = static_cast<uint8_t>(i * 7 + 3);
    }
    for (uint32_t s = 2; s <= 4; ++s) {
        const auto up = upsample_nearest(src.data(), 3, 2, 4, s);
        test::require(up.size() == src.size() * s * s, "upsample size");
        // every texel of a block equals its source
        for (uint32_t y = 0; y < 2 * s; ++y) {
            for (uint32_t x = 0; x < 3 * s; ++x) {
                for (int c = 0; c < 4; ++c) {
                    test::require(up[(static_cast<size_t>(y) * 3 * s + x) * 4 + c] ==
                                      src[(static_cast<size_t>(y / s) * 3 + x / s) * 4 + c],
                                  "block replicated");
                }
            }
        }
        test::require(reduce_point(up.data(), 3, 2, 4, s) == src, "point reduce inverts upsample");
        test::require(reduce_box_rgba8(up.data(), 3, 2, s) == src, "box reduce inverts upsample");
    }
}

void test_box_reduce_averages() {
    // 1x1 output from a 2x2 block 0, 100, 200, 255 on channel 0
    std::vector<uint8_t> up = {0, 0, 0, 255, 100, 0, 0, 255, 200, 0, 0, 255, 255, 0, 0, 255};
    const auto out = reduce_box_rgba8(up.data(), 1, 1, 2);
    test::require(out.size() == 4 && out[0] == 139 && out[3] == 255, "mean of block (139), alpha kept");
}

void test_point_reduce_non_rgba8() {
    // 8 bytes per texel (RGBA16F-like), 2x1 -> pick top-left of each 2x2 block
    std::vector<uint8_t> up(4 * 2 * 8);
    for (size_t i = 0; i < up.size(); ++i) {
        up[i] = static_cast<uint8_t>(i);
    }
    const auto out = reduce_point(up.data(), 2, 1, 8, 2);
    test::require(out.size() == 16, "size");
    test::require(std::memcmp(out.data(), up.data(), 8) == 0, "texel 0 = block (0,0) top-left");
    test::require(std::memcmp(out.data() + 8, up.data() + 16, 8) == 0, "texel 1 = block (1,0) top-left");
}
}  // namespace

int main() {
    test_parse_scale();
    test_parse_targets();
    test_scale_for();
    test_env();
    test_scale_rect();
    test_upsample_reduce_roundtrip();
    test_box_reduce_averages();
    test_point_reduce_non_rgba8();
    return 0;
}

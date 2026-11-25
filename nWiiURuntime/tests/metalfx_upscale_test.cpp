#include "runtime/metalfx_upscale.h"
#include "test_support.h"

#include <cstdio>
#include <vector>

namespace {
using namespace nwii::runtime::metalfx;

void test_parse() {
    test::require(!parse_enabled(nullptr), "unset = off");
    test::require(!parse_enabled(""), "empty = off");
    test::require(!parse_enabled("1"), "1 is not metalfx");
    test::require(!parse_enabled("MetalFX"), "case sensitive");
    test::require(parse_enabled("metalfx"), "metalfx = on");
    test::require(parse_scale(nullptr) == 2 && parse_scale("") == 2 && parse_scale("1") == 2 &&
                      parse_scale("5") == 2 && parse_scale("x") == 2,
                  "bad scale = 2");
    test::require(parse_scale("3") == 3 && parse_scale("4") == 4 && parse_scale("2") == 2, "2..4");
}

void test_scaler() {
    if (!available()) {
        std::printf("metalfx unavailable here: scaler part skipped\n");
        return;
    }
    constexpr uint32_t W = 96, H = 54, S = 2;
    std::vector<uint8_t> src(static_cast<size_t>(W) * H * 4);
    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            uint8_t* p = &src[(static_cast<size_t>(y) * W + x) * 4];
            p[0] = static_cast<uint8_t>(x * 255 / (W - 1));  // horizontal ramp
            p[1] = x < W / 2 ? 0 : 255;                      // hard vertical edge
            p[2] = static_cast<uint8_t>(y * 255 / (H - 1));
            p[3] = 255;
        }
    }
    Spatial s;
    test::require(!s.ready(), "not ready before configure");
    std::vector<uint8_t> out;
    test::require(!s.upscale(src.data(), out), "upscale before configure fails");
    test::require(!s.configure(0, H, W * S, H * S), "zero input rejected");
    test::require(!s.configure(W, H, W - 1, H), "downscale rejected");
    test::require(s.configure(W, H, W * S, H * S), "configure 2x");
    test::require(s.ready(), "ready");
    test::require(s.upscale(src.data(), out), "upscale ok");
    test::require(out.size() == static_cast<size_t>(W) * S * H * S * 4, "output size");
    auto px = [&](uint32_t x, uint32_t y, int c) { return out[(static_cast<size_t>(y) * W * S + x) * 4 + c]; };
    // ramp stays monotone (allow a small ringing tolerance) and keeps its range
    test::require(px(2, 20, 0) < 40 && px(W * S - 3, 20, 0) > 215, "ramp range kept");
    // the hard edge stays an edge: left of it dark, right of it bright
    test::require(px(W / 2 * S - 6, 40, 1) < 60 && px(W / 2 * S + 6, 40, 1) > 195, "edge kept sharp");
    // opaque in, opaque out
    test::require(px(10, 10, 3) == 255 && px(W * S - 1, H * S - 1, 3) == 255, "alpha preserved");
    // second frame through the same scaler (resources reused)
    std::vector<uint8_t> out2;
    test::require(s.upscale(src.data(), out2) && out2 == out, "deterministic on a second frame");
    // reconfigure to 3x
    test::require(s.configure(W, H, W * 3, H * 3), "reconfigure 3x");
    test::require(s.upscale(src.data(), out) && out.size() == static_cast<size_t>(W) * 3 * H * 3 * 4,
                  "3x output size");
}
}  // namespace

int main() {
    test_parse();
    test_scaler();
    return 0;
}

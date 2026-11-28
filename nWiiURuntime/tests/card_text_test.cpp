// pm-mfx2: crisp compile/loading card text (runtime/card_text.h). Synthetic
// strings only; on non-Apple builds the rasteriser reports unavailable.
#include "runtime/card_text.h"
#include "test_support.h"

#include <cstdio>
#include <vector>

using namespace nwii::runtime::cardtext;

int main() {
    test::require(use_crisp_text(nullptr) && use_crisp_text("1") && !use_crisp_text("debug"),
                  "NWIIU_CARD_TEXT: crisp unless debug");
    test::require(hidpi_window(nullptr) && hidpi_window("1") && !hidpi_window("0"),
                  "NWIIU_WINDOW_HIDPI: on unless 0");
    std::vector<uint8_t> px;
    int w = 0, h = 0;
    test::require(!rasterize(nullptr, 20, px, w, h) && !rasterize("", 20, px, w, h) &&
                      !rasterize("X", 0.5f, px, w, h) && !rasterize("X", 1000, px, w, h),
                  "bad input refused");
#if defined(__APPLE__)
    test::require(rasterize("COMPILING SHADERS 12 / 345", 40, px, w, h), "rasterize at 40 px");
    test::require(h >= 38 && h <= 42 && w > 200 && px.size() == static_cast<size_t>(w) * h * 4,
                  "size follows the requested pixel height");
    size_t solid = 0, partial = 0;
    for (size_t i = 0; i < px.size(); i += 4) {
        test::require(px[i] == 255 && px[i + 1] == 255 && px[i + 2] == 255, "white RGB");
        solid += px[i + 3] > 230;
        partial += px[i + 3] > 0 && px[i + 3] <= 230;
    }
    test::require(solid > 200 && partial > 100, "solid glyph cores + antialiased edges");
    int w2 = 0, h2 = 0;
    std::vector<uint8_t> big;
    test::require(rasterize("COMPILING SHADERS 12 / 345", 80, big, w2, h2), "rasterize at 80 px");
    test::require(h2 >= 2 * h - 2 && w2 >= 2 * w - 6 && w2 <= 2 * w + 6, "2x pixel height = 2x size");
    const float m = measure("COMPILING SHADERS 12 / 345", 40);
    test::require(m > 0 && static_cast<int>(m) <= w && static_cast<int>(m) >= w - 3,
                  "measure matches the raster width");
    std::printf("card text 40 px: %dx%d, 80 px: %dx%d\n", w, h, w2, h2);
#else
    test::require(!rasterize("X", 20, px, w, h) && measure("X", 20) == 0.0f, "stub: unavailable");
#endif
    return 0;
}

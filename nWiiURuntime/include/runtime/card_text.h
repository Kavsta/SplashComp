#pragma once

// pm-mfx2 (USER 2026-11-28 "make the loading shader screen high res like
// nativeps5"): crisp text for the compile/loading card. nativeps5's Kyty card
// draws a TrueType font at swapchain resolution (ImGui + system font); here
// the same idea for the SDL_Renderer card: the string is rasterised by
// CoreText (Helvetica Neue / system font) at the requested PIXEL height of the
// render output, instead of SDL's 8x8 debug font scaled up by integers.
//
//   NWIIU_CARD_TEXT=debug   old look (SDL_RenderDebugText), also the fallback
//                           where CoreText is unavailable (non-Apple builds)
//   NWIIU_WINDOW_HIDPI=0    window without SDL_WINDOW_HIGH_PIXEL_DENSITY (default
//                           on: on a Retina display the render output, the card
//                           and the presented frame use the real pixel size)
//
// Implementation: src/card_text.cpp (Objective-C++ on Apple, stub elsewhere).

#include <cstdint>
#include <string_view>
#include <vector>

namespace nwii::runtime::cardtext {

// White text (premultiplied-free RGBA8, colour 255 with coverage in alpha),
// tightly sized to the string's typographic bounds at `pixel_height` (the
// font's ascent+descent in pixels). False on empty text, bad size or when the
// rasteriser is unavailable.
bool rasterize(const char* text, float pixel_height, std::vector<uint8_t>& rgba, int& w,
               int& h);

// Width in pixels of `text` at `pixel_height` (0 when unavailable).
float measure(const char* text, float pixel_height);

inline bool use_crisp_text(const char* env_value) {
    return env_value == nullptr || std::string_view(env_value) != "debug";
}

inline bool hidpi_window(const char* env_value) {
    return env_value == nullptr || std::string_view(env_value) != "0";
}

}  // namespace nwii::runtime::cardtext

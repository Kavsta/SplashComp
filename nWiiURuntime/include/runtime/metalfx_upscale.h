#pragma once

// pmload NWIIU_UPSCALE=metalfx: MetalFX spatial upscale of the presented TV
// frame (RGBA8, sRGB-encoded) from the guest size to N x, as the alternative
// to rendering the scene at N x (NWIIU_RES_SCALE). Self-contained: the scaler
// runs on its own Metal device with shared textures (CPU rgba in, CPU rgba
// out), so it needs no access to SDL_GPU's native handles. The renderer already
// reads the TV frame back to the CPU every swap, so the extra cost is one
// upload + the scaler + one readback of the N x frame.
//
//   NWIIU_UPSCALE=metalfx            on (default off; anything else = off)
//   NWIIU_UPSCALE_SCALE=2            output = scale x input (2..4, default 2)
//
// Implementation: src/metalfx_upscale.cpp (Objective-C++ on Apple, a stub that
// reports unavailable elsewhere). Pure parse helpers below are unit tested.

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace nwii::runtime::metalfx {

inline bool parse_enabled(const char* text) {
    return text != nullptr && std::string_view(text) == "metalfx";
}

inline uint32_t parse_scale(const char* text) {
    if (text == nullptr || text[0] < '2' || text[0] > '4' || text[1] != '\0') {
        return 2;
    }
    return static_cast<uint32_t>(text[0] - '0');
}

// True when the MetalFX framework and a device that supports the spatial
// scaler are present.
bool available();

class Spatial {
public:
    Spatial();
    ~Spatial();
    Spatial(const Spatial&) = delete;
    Spatial& operator=(const Spatial&) = delete;

    // (Re)creates the scaler for in_w x in_h -> out_w x out_h; false when
    // unavailable or the descriptor is rejected (then upscale() is a no-op).
    bool configure(uint32_t in_w, uint32_t in_h, uint32_t out_w, uint32_t out_h);
    bool ready() const;
    // rgba_in: in_w*in_h*4 bytes; fills rgba_out (out_w*out_h*4). False on
    // any failure (caller falls back to presenting the unscaled frame).
    bool upscale(const uint8_t* rgba_in, std::vector<uint8_t>& rgba_out);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace nwii::runtime::metalfx

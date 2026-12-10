#pragma once

// pmload NWIIU_RES_SCALE=N: render the game's scene targets at N x the guest
// size (N = 2..4). Pure helpers, no SDL: unit tested in tests/res_scale_test.cpp.
//
// The renderer keeps working in GUEST pixels (surface sizes, viewport,
// scissor, guest readbacks); SplashGpu::Texture carries a `scale` and the real
// GPU texture is width*scale x height*scale. Only targets whose guest size is
// on the allowlist are scaled (game profile): the scene colour / G-buffer /
// depth targets, never shadow maps, small effect targets or the GamePad
// target, because pixel-exact math (shadow texel offsets, gl_FragCoord users)
// would break. The Color Splash / WWHD shaders seen so far use neither
// gl_FragCoord nor texelFetch/textureSize (checked on the shader cache).
//
//   NWIIU_RES_SCALE=2                   on (1 / unset / junk = off)
//   NWIIU_RES_SCALE_TARGETS=1280x720    comma list of guest WxH to scale
//                                       (default 1280x720; WWHD 1920x1080)

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace nwii::runtime::resscale {

struct Size {
    uint32_t w{}, h{};
    bool operator==(const Size&) const = default;
};

struct Config {
    uint32_t scale{1};
    std::vector<Size> targets{{1280, 720}};
    bool on() const { return scale > 1; }
};

// "2".."4" -> that; anything else (empty, 0, 1, 5, junk, negative) -> 1.
inline uint32_t parse_scale(const char* text) {
    if (text == nullptr || text[0] < '2' || text[0] > '4' || text[1] != '\0') {
        return 1;
    }
    return static_cast<uint32_t>(text[0] - '0');
}

// "1280x720,1920x1080": malformed entries are dropped; an empty / null /
// fully malformed list keeps `fallback`.
inline std::vector<Size> parse_targets(const char* text,
                                       std::vector<Size> fallback) {
    if (text == nullptr || text[0] == '\0') {
        return fallback;
    }
    std::vector<Size> out;
    const char* p = text;
    while (*p != '\0') {
        char* end = nullptr;
        errno = 0;
        const unsigned long long w = std::strtoull(p, &end, 10);
        bool good = end != p && errno != ERANGE && (*end == 'x' || *end == 'X') &&
                    p[0] != '-' && p[0] != '+';
        unsigned long long h = 0;
        if (good) {
            const char* q = end + 1;
            char* end2 = nullptr;
            errno = 0;
            h = std::strtoull(q, &end2, 10);
            good = end2 != q && errno != ERANGE && q[0] != '-' && q[0] != '+' &&
                   (*end2 == ',' || *end2 == '\0');
            end = end2;
        }
        if (good && w > 0 && h > 0 && w <= 16384 && h <= 16384) {
            out.push_back({static_cast<uint32_t>(w), static_cast<uint32_t>(h)});
        }
        // skip to the next entry
        while (*end != '\0' && *end != ',') {
            ++end;
        }
        p = *end == ',' ? end + 1 : end;
    }
    return out.empty() ? fallback : out;
}

template <class Getenv>
inline Config config_from_env(Getenv&& get) {
    Config c;
    c.scale = parse_scale(get("NWIIU_RES_SCALE"));
    c.targets = parse_targets(get("NWIIU_RES_SCALE_TARGETS"), c.targets);
    return c;
}

// Scale applied to a target of guest size w x h (1 = unscaled).
inline uint32_t scale_for(const Config& c, uint32_t w, uint32_t h) {
    if (!c.on()) {
        return 1;
    }
    for (const auto& t : c.targets) {
        if (t.w == w && t.h == h) {
            return c.scale;
        }
    }
    return 1;
}

// Viewport / scissor rectangles are given in guest pixels.
struct RectF {
    float x{}, y{}, w{}, h{};
};
inline RectF scale_rect(RectF r, uint32_t s) {
    const float f = static_cast<float>(s);
    return {r.x * f, r.y * f, r.w * f, r.h * f};
}

struct RectI {
    int x{}, y{}, w{}, h{};
    bool operator==(const RectI&) const = default;
};
inline RectI scale_scissor(RectI r, uint32_t s) {
    const int k = static_cast<int>(s);
    return {r.x * k, r.y * k, r.w * k, r.h * k};
}

// Nearest-neighbour upload: w*h texels of `bpt` bytes -> (w*s)*(h*s).
inline std::vector<uint8_t> upsample_nearest(const uint8_t* src, uint32_t w,
                                             uint32_t h, uint32_t bpt, uint32_t s) {
    std::vector<uint8_t> out(static_cast<size_t>(w) * s * h * s * bpt);
    for (uint32_t y = 0; y < h * s; ++y) {
        const uint8_t* row = src + static_cast<size_t>(y / s) * w * bpt;
        uint8_t* dst = out.data() + static_cast<size_t>(y) * w * s * bpt;
        for (uint32_t x = 0; x < w * s; ++x) {
            std::memcpy(dst + static_cast<size_t>(x) * bpt,
                        row + static_cast<size_t>(x / s) * bpt, bpt);
        }
    }
    return out;
}

// Any texel format: take the top-left texel of every s x s block (exact, no
// blending: raw float / packed formats cannot be averaged bytewise).
inline std::vector<uint8_t> reduce_point(const uint8_t* src, uint32_t w, uint32_t h,
                                         uint32_t bpt, uint32_t s) {
    std::vector<uint8_t> out(static_cast<size_t>(w) * h * bpt);
    const size_t stride = static_cast<size_t>(w) * s * bpt;
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            std::memcpy(out.data() + (static_cast<size_t>(y) * w + x) * bpt,
                        src + static_cast<size_t>(y) * s * stride +
                            static_cast<size_t>(x) * s * bpt,
                        bpt);
        }
    }
    return out;
}

// RGBA8: mean of every s x s block (what a 1x render would have averaged).
inline std::vector<uint8_t> reduce_box_rgba8(const uint8_t* src, uint32_t w,
                                             uint32_t h, uint32_t s) {
    std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4);
    const size_t stride = static_cast<size_t>(w) * s * 4;
    const uint32_t n = s * s;
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t acc[4] = {0, 0, 0, 0};
            for (uint32_t dy = 0; dy < s; ++dy) {
                for (uint32_t dx = 0; dx < s; ++dx) {
                    const uint8_t* p = src + (static_cast<size_t>(y) * s + dy) * stride +
                                       (static_cast<size_t>(x) * s + dx) * 4;
                    for (int c = 0; c < 4; ++c) {
                        acc[c] += p[c];
                    }
                }
            }
            uint8_t* o = out.data() + (static_cast<size_t>(y) * w + x) * 4;
            for (int c = 0; c < 4; ++c) {
                o[c] = static_cast<uint8_t>((acc[c] + n / 2) / n);
            }
        }
    }
    return out;
}

}  // namespace nwii::runtime::resscale

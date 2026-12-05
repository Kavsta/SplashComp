#pragma once

// "Compiling shaders" card / badge drawn with the window's SDL_Renderer.
// The decision (what to show, how far along) is progress::Overlay in
// compile_progress.h; this file only draws. Call from the thread that owns the
// SDL_Renderer, after the frame was drawn and before SDL_RenderPresent.

#include "runtime/card_text.h"
#include "runtime/compile_progress.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace nwii::runtime::progress {

namespace detail {

// pm-mfx2: crisp text (runtime/card_text.h): the string is rasterised at the
// render OUTPUT pixel size (CoreText), cached as an SDL texture and tinted;
// NWIIU_CARD_TEXT=debug or no rasteriser = SDL's 8x8 debug font scaled up.
// Layout stays the debug-font grid: a line is 8*scale tall, the crisp glyphs
// use a 10*scale line box centred on it.
inline bool crisp_on() {
    static const bool on = cardtext::use_crisp_text(std::getenv("NWIIU_CARD_TEXT"));
    return on;
}

struct TextCache {
    struct Entry {
        SDL_Renderer* renderer{};
        std::string text;
        int px{};
        SDL_Texture* texture{};
        int w{}, h{};
    };
    std::vector<Entry> entries;
    void clear() {
        for (auto& e : entries) {
            SDL_DestroyTexture(e.texture);
        }
        entries.clear();
    }
    const Entry* get(SDL_Renderer* r, const char* s, int px) {
        for (const auto& e : entries) {
            if (e.renderer == r && e.px == px && e.text == s) {
                return &e;
            }
        }
        std::vector<uint8_t> rgba;
        int w = 0, h = 0;
        if (!cardtext::rasterize(s, static_cast<float>(px), rgba, w, h)) {
            return nullptr;
        }
        SDL_Texture* t = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
        if (t == nullptr || !SDL_UpdateTexture(t, nullptr, rgba.data(), w * 4) ||
            !SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND)) {
            SDL_DestroyTexture(t);
            return nullptr;
        }
        if (entries.size() >= 48) {  // counters change every frame: keep it small
            clear();
        }
        entries.push_back(Entry{r, s, px, t, w, h});
        return &entries.back();
    }
};
inline TextCache& text_cache() {
    static TextCache cache;
    return cache;
}

inline int crisp_px(float scale) { return std::max(8, static_cast<int>(std::lround(10.0f * scale))); }

inline void text(SDL_Renderer* r, float x, float y, float scale, const char* s,
                 uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca = 255) {
    if (crisp_on()) {
        if (const auto* e = text_cache().get(r, s, crisp_px(scale))) {
            SDL_SetTextureColorMod(e->texture, cr, cg, cb);
            SDL_SetTextureAlphaMod(e->texture, ca);
            const SDL_FRect dst{std::round(x), std::round(y + 4.0f * scale - e->h / 2.0f),
                                static_cast<float>(e->w), static_cast<float>(e->h)};
            SDL_RenderTexture(r, e->texture, nullptr, &dst);
            return;
        }
    }
    SDL_SetRenderDrawColor(r, cr, cg, cb, ca);
    SDL_SetRenderScale(r, scale, scale);
    SDL_RenderDebugText(r, x / scale, y / scale, s);
    SDL_SetRenderScale(r, 1.0f, 1.0f);
}

inline float text_width(float scale, const char* s) {
    if (crisp_on()) {
        const float w = cardtext::measure(s, static_cast<float>(crisp_px(scale)));
        if (w > 0.0f) {
            return w;
        }
    }
    return static_cast<float>(SDL_strlen(s)) * 8.0f * scale;
}

inline void fill(SDL_Renderer* r, float x, float y, float w, float h,
                 uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca) {
    SDL_SetRenderDrawColor(r, cr, cg, cb, ca);
    const SDL_FRect rect{x, y, w, h};
    SDL_RenderFillRect(r, &rect);
}

// 12 dots on a circle, brightest one chasing around, one turn per kSpinnerMs.
// filled circle as a triangle fan (SDL_RenderGeometry), 24 segments
inline void disc(SDL_Renderer* r, float cx, float cy, float rad, uint8_t cr, uint8_t cg,
                 uint8_t cb, uint8_t ca) {
    constexpr int kSeg = 24;
    SDL_Vertex v[kSeg + 1];
    int idx[kSeg * 3];
    const SDL_FColor c{cr / 255.0f, cg / 255.0f, cb / 255.0f, ca / 255.0f};
    v[0] = SDL_Vertex{{cx, cy}, c, {0, 0}};
    for (int i = 0; i < kSeg; ++i) {
        const float a = static_cast<float>(i) * 6.2831853f / kSeg;
        v[i + 1] = SDL_Vertex{{cx + std::cos(a) * rad, cy + std::sin(a) * rad}, c, {0, 0}};
        idx[i * 3] = 0;
        idx[i * 3 + 1] = i + 1;
        idx[i * 3 + 2] = (i + 1) % kSeg + 1;
    }
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_RenderGeometry(r, nullptr, v, kSeg + 1, idx, kSeg * 3);
}

inline void spinner(SDL_Renderer* r, float cx, float cy, float radius,
                    float dot, uint64_t now) {
    const float head =
        static_cast<float>(now % kSpinnerMs) / static_cast<float>(kSpinnerMs);
    for (int i = 0; i < 12; ++i) {
        const float a = static_cast<float>(i) / 12.0f;
        float behind = head - a;
        behind -= std::floor(behind);  // 0 at the head, ->1 far behind
        const uint8_t alpha = static_cast<uint8_t>(40.0f + 215.0f * (1.0f - behind));
        const float ang = a * 6.2831853f - 1.5707963f;
        const float px = cx + std::cos(ang) * radius, py = cy + std::sin(ang) * radius;
        if (crisp_on()) {  // pm-mfx2: round antialiased-looking dots at output res
            disc(r, px, py, dot * 0.55f, 255, 176, 32, alpha);
        } else {
            fill(r, px - dot / 2, py - dot / 2, dot, dot, 255, 176, 32, alpha);
        }
    }
}

inline void bar(SDL_Renderer* r, float x, float y, float w, float h, float frac) {
    fill(r, x, y, w, h, 58, 58, 66, 255);
    const float fw = std::clamp(frac, 0.0f, 1.0f) * w;
    if (fw > 0.5f) {
        fill(r, x, y, fw, h, 255, 176, 32, 255);
    }
}

}  // namespace detail

// Draws the view (nothing when Hidden). `now` is progress::now_ms().
inline void draw_card(SDL_Renderer* r, const View& v, uint64_t now) {
    if (r == nullptr || v.mode == Mode::Hidden) {
        return;
    }
    int w = 0, h = 0;
    if (!SDL_GetRenderOutputSize(r, &w, &h) || w <= 0 || h <= 0) {
        return;
    }
    SDL_SetRenderTarget(r, nullptr);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    const float W = static_cast<float>(w), H = static_cast<float>(h);
    char line[96];
    if (v.mode == Mode::Card) {
        detail::fill(r, 0, 0, W, H, 16, 16, 20, 238);
        const float scale = std::max(1.0f, std::floor(H / 360.0f));
        const float cx = W / 2, cy = H / 2;
        detail::spinner(r, cx, cy - 70 * scale / 2, 22 * scale, 6 * scale, now);
        const char* title = v.phase == kPhaseScan          ? "SCANNING SHADERS"
                            : v.phase == kPhasePretranslate ? "TRANSLATING SHADERS"
                                                            : "COMPILING SHADERS";
        detail::text(r, cx - detail::text_width(2 * scale, title) / 2,
                     cy, 2 * scale, title, 245, 245, 250);
        const float bw = std::min(W * 0.6f, 520.0f * scale), bh = 10 * scale;
        detail::bar(r, cx - bw / 2, cy + 36 * scale, bw, bh, v.fraction);
        std::snprintf(line, sizeof line, "%llu / %llu   %d%%",
                      static_cast<unsigned long long>(v.done),
                      static_cast<unsigned long long>(v.total),
                      static_cast<int>(v.fraction * 100.0f + 0.5f));
        detail::text(r, cx - detail::text_width(scale, line) / 2,
                     cy + 36 * scale + bh + 10 * scale, scale, line, 190, 190, 200);
    } else {
        // Badge: small panel bottom right, spinner + label, never blocks the view.
        const float scale = std::max(1.0f, std::floor(H / 540.0f));
        const float bw = 230 * scale, bh = 34 * scale;
        const float x = W - bw - 16 * scale, y = H - bh - 16 * scale;
        detail::fill(r, x, y, bw, bh, 16, 16, 20, 215);
        detail::spinner(r, x + 17 * scale, y + bh / 2, 8 * scale, 3 * scale, now);
        detail::text(r, x + 34 * scale, y + bh / 2 - 4 * scale, scale,
                     "COMPILING SHADERS", 245, 245, 250);
    }
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
}


// pmload NWIIU_LOAD_OVERLAY: the "loading" card shown instead of a frame the
// game could not draw (see load_overlay.h). Full window, drawn at the render
// output size (so it is sharp at any window size / HiDPI), our own art: dark
// blue vertical gradient, soft paper-tile checks, spinner, sweeping bar and the
// heading text. `alpha` 0..1 fades the whole card (hand-back cross-fade).
// `fraction` < 0 = indeterminate (sweeping bar), else a filled bar.
inline void draw_loading(SDL_Renderer* r, const char* heading, const char* caption,
                         float fraction, float alpha, uint64_t now) {
    if (r == nullptr || alpha <= 0.0f) {
        return;
    }
    int w = 0, h = 0;
    if (!SDL_GetRenderOutputSize(r, &w, &h) || w <= 0 || h <= 0) {
        return;
    }
    SDL_SetRenderTarget(r, nullptr);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    const float W = static_cast<float>(w), H = static_cast<float>(h);
    const auto a8 = [&](float f) {
        return static_cast<uint8_t>(std::clamp(f * alpha, 0.0f, 1.0f) * 255.0f);
    };
    // Gradient: 48 bands top (22,34,64) -> bottom (8,12,26).
    constexpr int kBands = 48;
    for (int i = 0; i < kBands; ++i) {
        const float t = static_cast<float>(i) / (kBands - 1);
        const float y0 = H * static_cast<float>(i) / kBands;
        const float y1 = H * static_cast<float>(i + 1) / kBands;
        detail::fill(r, 0, y0, W, y1 - y0 + 1.0f,
                     static_cast<uint8_t>(22 - 14 * t), static_cast<uint8_t>(34 - 22 * t),
                     static_cast<uint8_t>(64 - 38 * t), a8(1.0f));
    }
    const float scale = std::max(1.0f, std::floor(H / 360.0f));
    // Faint check tiles drifting slowly (paper look), clipped to the window.
    const float tile = 48.0f * scale;
    const float drift = std::fmod(static_cast<float>(now) * 0.012f * scale, tile * 2.0f);
    for (float y = -tile; y < H; y += tile) {
        for (float x = -tile * 2.0f; x < W; x += tile * 2.0f) {
            const int row = static_cast<int>(std::floor((y + tile) / tile));
            const float ox = x + drift + ((row & 1) != 0 ? tile : 0.0f);
            detail::fill(r, ox, y, tile, tile, 255, 255, 255, a8(0.035f));
        }
    }
    const float cx = W / 2, cy = H / 2;
    const char* title = heading != nullptr && heading[0] != '\0' ? heading : "LOADING";
    // Panel behind the text block.
    const float pw = std::min(W * 0.62f, 640.0f * scale), ph = 150.0f * scale;
    detail::fill(r, cx - pw / 2, cy - ph / 2 - 10 * scale, pw, ph, 10, 14, 30, a8(0.55f));
    detail::fill(r, cx - pw / 2, cy - ph / 2 - 10 * scale, pw, 3 * scale, 255, 176, 32, a8(0.9f));
    detail::spinner(r, cx, cy - 38 * scale, 20 * scale, 6 * scale, now);
    detail::text(r, cx - detail::text_width(2 * scale, title) / 2, cy - 2 * scale,
                 2 * scale, title, 245, 245, 250, a8(1.0f));
    const float bw = pw * 0.8f, bh = 8 * scale, bx = cx - bw / 2, by = cy + 26 * scale;
    detail::fill(r, bx, by, bw, bh, 58, 58, 66, a8(1.0f));
    if (fraction >= 0.0f) {
        detail::fill(r, bx, by, std::clamp(fraction, 0.0f, 1.0f) * bw, bh, 255, 176, 32, a8(1.0f));
    } else {
        // Indeterminate: a 28% segment bouncing across the track.
        const float seg = bw * 0.28f;
        const float ph01 = static_cast<float>(now % 1600) / 1600.0f;
        const float tri = ph01 < 0.5f ? ph01 * 2.0f : (1.0f - ph01) * 2.0f;
        detail::fill(r, bx + (bw - seg) * tri, by, seg, bh, 255, 176, 32, a8(1.0f));
    }
    if (caption != nullptr && caption[0] != '\0') {
        detail::text(r, cx - detail::text_width(scale, caption) / 2, by + bh + 12 * scale,
                     scale, caption, 170, 176, 196, a8(1.0f));
    }
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
}

}  // namespace nwii::runtime::progress

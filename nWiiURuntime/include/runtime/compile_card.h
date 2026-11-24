#pragma once

// "Compiling shaders" card / badge drawn with the window's SDL_Renderer.
// The decision (what to show, how far along) is progress::Overlay in
// compile_progress.h; this file only draws. Call from the thread that owns the
// SDL_Renderer, after the frame was drawn and before SDL_RenderPresent.

#include "runtime/compile_progress.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace nwii::runtime::progress {

namespace detail {

inline void text(SDL_Renderer* r, float x, float y, float scale, const char* s,
                 uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca = 255) {
    SDL_SetRenderDrawColor(r, cr, cg, cb, ca);
    SDL_SetRenderScale(r, scale, scale);
    SDL_RenderDebugText(r, x / scale, y / scale, s);
    SDL_SetRenderScale(r, 1.0f, 1.0f);
}

inline float text_width(float scale, const char* s) {
    return static_cast<float>(SDL_strlen(s)) * 8.0f * scale;
}

inline void fill(SDL_Renderer* r, float x, float y, float w, float h,
                 uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca) {
    SDL_SetRenderDrawColor(r, cr, cg, cb, ca);
    const SDL_FRect rect{x, y, w, h};
    SDL_RenderFillRect(r, &rect);
}

// 12 dots on a circle, brightest one chasing around, one turn per kSpinnerMs.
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
        fill(r, cx + std::cos(ang) * radius - dot / 2,
             cy + std::sin(ang) * radius - dot / 2, dot, dot, 255, 176, 32, alpha);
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
        const char* title = "COMPILING SHADERS";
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

}  // namespace nwii::runtime::progress

#pragma once

#include <SDL3/SDL_rect.h>
#include <SDL3/SDL_video.h>

#include <algorithm>
#include <cstdint>

namespace nwii::runtime::present_geometry {

inline constexpr bool window_presentable(SDL_WindowFlags flags) {
    return (flags & (SDL_WINDOW_OCCLUDED | SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)) == 0;
}

inline SDL_FRect fit(int output_width, int output_height,
                     uint32_t picture_width, uint32_t picture_height) {
    if (output_width <= 0 || output_height <= 0 || picture_width == 0 || picture_height == 0) {
        return {};
    }
    const float scale = std::min(static_cast<float>(output_width) / picture_width,
                                 static_cast<float>(output_height) / picture_height);
    const float width = picture_width * scale;
    const float height = picture_height * scale;
    return {(output_width - width) / 2.0f, (output_height - height) / 2.0f, width, height};
}

inline SDL_FRect tv(int output_width, int output_height) {
    return fit(output_width, output_height, 16, 9);
}

inline SDL_FRect gamepad_inset(const SDL_FRect& tv, uint32_t width, uint32_t height) {
    if (tv.w <= 0 || tv.h <= 0 || width == 0 || height == 0) return {};
    const float scale = std::min(tv.w / (3.0f * width), tv.h / (2.0f * height));
    const float inset_width = width * scale;
    const float inset_height = height * scale;
    return {tv.x + tv.w - inset_width, tv.y + tv.h - inset_height, inset_width, inset_height};
}

} // namespace nwii::runtime::present_geometry

#pragma once

#include "runtime/cafe_runtime.h"
#include "runtime/env_cache.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <vector>

namespace nwii::runtime {

enum class GamePadLayout { corner, popup, hidden };

// Touch is tied to the displayed scan rectangle, independent of GPU work.
class SdlGamePadDisplay {
public:
    explicit SdlGamePadDisplay(CafeRuntime& cafe) : cafe_(cafe) {}

    void initialize(SDL_Window* tv, SDL_Renderer* renderer, GamePadLayout layout) {
        tv_ = tv;
        tv_renderer_ = renderer;
        set_layout(layout);
    }

    void shutdown() {
        cancel_touch();
        close_popup();
        visible_window_ = nullptr;
    }

    void cycle_layout() {
        switch (layout_) {
        case GamePadLayout::corner: set_layout(GamePadLayout::popup); break;
        case GamePadLayout::popup: set_layout(GamePadLayout::hidden); break;
        case GamePadLayout::hidden: set_layout(GamePadLayout::corner); break;
        }
    }

    void select_layout(GamePadLayout layout) {
        if (layout_ != layout) set_layout(layout);
    }

    GamePadLayout layout() const { return layout_; }

    bool focused() const {
        const auto focused = SDL_GetKeyboardFocus();
        return focused && (focused == tv_ || focused == popup_);
    }

    bool visible() const { return layout_ != GamePadLayout::hidden; }

    void clear_touch_area() {
        if (visible_window_) {
            cancel_touch();
            visible_window_ = nullptr;
        }
    }

    bool handle(const SDL_Event& event) {
        switch (event.type) {
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            if (popup_ && event.window.windowID == SDL_GetWindowID(popup_)) {
                set_layout(GamePadLayout::corner);
            }
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
        case SDL_EVENT_WINDOW_HIDDEN:
            if (drag_window_ != 0 && drag_window_ == event.window.windowID) cancel_touch();
            break;
        case SDL_EVENT_WINDOW_EXPOSED:
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            if (popup_ && event.window.windowID == SDL_GetWindowID(popup_)) {
                popup_dirty_ = true;
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (event.button.button == SDL_BUTTON_LEFT) {
                return pointer(event.button.windowID, event.button.x, event.button.y,
                               event.type == SDL_EVENT_MOUSE_BUTTON_UP, false,
                               event.button.timestamp);
            }
            break;
        case SDL_EVENT_MOUSE_MOTION:
            return pointer(event.motion.windowID, event.motion.x, event.motion.y, false, true,
                           event.motion.timestamp);
        default:
            break;
        }
        return false;
    }

    bool draw_corner(SDL_Texture* scan, uint32_t width, uint32_t height,
                     int output_width, int output_height) {
        if (layout_ != GamePadLayout::corner || !scan || width == 0 || height == 0 ||
            output_width <= 0 || output_height <= 0) {
            return true;
        }
        const float scale = std::min(output_width / (3.0f * width),
                                     output_height / (2.0f * height));
        const float w = width * scale, h = height * scale;
        const SDL_FRect rect{output_width - w, output_height - h, w, h};
        if (!SDL_RenderTexture(tv_renderer_, scan, nullptr, &rect)) {
            return false;
        }
        show_touch_area(tv_, rect, output_width, output_height);
        return true;
    }

    void present_popup(SDL_Texture* scan, uint32_t width, uint32_t height,
                       const std::vector<uint8_t>& pixels, uint64_t revision) {
        if (!popup_ || !scan || width == 0 || height == 0 ||
            (!popup_dirty_ && uploaded_revision_ == revision) ||
            (SDL_GetWindowFlags(popup_) & SDL_WINDOW_MINIMIZED)) {
            return;
        }
        if (!popup_texture_ || width != popup_width_ || height != popup_height_) {
            SDL_DestroyTexture(popup_texture_);
            popup_texture_ = SDL_CreateTexture(popup_renderer_, SDL_PIXELFORMAT_RGBA32,
                                               SDL_TEXTUREACCESS_STREAMING, width, height);
            if (!popup_texture_) {
                popup_failed("create scan texture");
                return;
            }
            SDL_SetTextureBlendMode(popup_texture_, SDL_BLENDMODE_NONE);
            SDL_SetTextureScaleMode(popup_texture_, SDL_SCALEMODE_LINEAR);
            popup_width_ = width;
            popup_height_ = height;
            uploaded_revision_ = 0;
        }
        if (uploaded_revision_ != revision) {
            if (!upload(scan, width, height, pixels)) {
                popup_failed("upload scan");
                return;
            }
            uploaded_revision_ = revision;
        }

        int output_width = 0, output_height = 0;
        if (!SDL_GetRenderOutputSize(popup_renderer_, &output_width, &output_height) ||
            output_width <= 0 || output_height <= 0) {
            return;
        }
        const float scale = std::min(static_cast<float>(output_width) / width,
                                     static_cast<float>(output_height) / height);
        const float w = width * scale, h = height * scale;
        const SDL_FRect rect{(output_width - w) / 2, (output_height - h) / 2, w, h};
        if (!SDL_SetRenderDrawColor(popup_renderer_, 0, 0, 0, 255) ||
            !SDL_RenderClear(popup_renderer_) ||
            !SDL_RenderTexture(popup_renderer_, popup_texture_, nullptr, &rect) ||
            !SDL_RenderPresent(popup_renderer_)) {
            popup_failed("present scan");
            return;
        }
        popup_dirty_ = false;
        show_touch_area(popup_, rect, output_width, output_height);
    }

private:
    void set_layout(GamePadLayout layout) {
        cancel_touch();
        visible_window_ = nullptr;
        close_popup();
        layout_ = layout;
        if (layout_ != GamePadLayout::popup) {
            trace_layout();
            return;
        }
        // SDL textures belong to one renderer. The popup gets its own scan texture.
        popup_ = SDL_CreateWindow("Wii U GamePad", 854, 480,
                                  SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
        if (popup_) {
            popup_renderer_ = SDL_CreateRenderer(popup_, SDL_GetRendererName(tv_renderer_));
        }
        if (!popup_renderer_) {
            popup_failed("open window");
            return;
        }
        SDL_SetRenderVSync(popup_renderer_, 0);
        popup_dirty_ = true;
        trace_layout();
    }

    const char* layout_name() const {
        switch (layout_) {
        case GamePadLayout::corner: return "corner";
        case GamePadLayout::popup: return "popup";
        case GamePadLayout::hidden: return "hidden";
        }
        return "hidden";
    }

    void trace_layout() const {
        if (NWII_CACHED_GETENV("NWIIU_DRC_TOUCH_TRACE")) {
            std::fprintf(stderr, "DRC-LAYOUT %s\n", layout_name());
        }
    }

    void popup_failed(const char* operation) {
        SDL_Log("GamePad popup could not %s: %s", operation, SDL_GetError());
        set_layout(GamePadLayout::corner);
    }

    void close_popup() {
        if (popup_) {
            SDL_DestroyTexture(popup_texture_);
            SDL_DestroyRenderer(popup_renderer_);
            SDL_DestroyWindow(popup_);
        }
        popup_texture_ = nullptr;
        popup_renderer_ = nullptr;
        popup_ = nullptr;
        uploaded_revision_ = 0;
    }

    bool upload(SDL_Texture* scan, uint32_t width, uint32_t height,
                const std::vector<uint8_t>& pixels) {
        if (pixels.size() == static_cast<size_t>(width) * height * 4) {
            return SDL_UpdateTexture(popup_texture_, nullptr, pixels.data(), width * 4);
        }
        // Legacy SDL render targets have no CPU copy. Read back only for popup.
        SDL_Texture* previous = SDL_GetRenderTarget(tv_renderer_);
        if (!SDL_SetRenderTarget(tv_renderer_, scan)) return false;
        SDL_Surface* shot = SDL_RenderReadPixels(tv_renderer_, nullptr);
        const bool restored = SDL_SetRenderTarget(tv_renderer_, previous);
        SDL_Surface* rgba = shot && shot->format != SDL_PIXELFORMAT_RGBA32
                              ? SDL_ConvertSurface(shot, SDL_PIXELFORMAT_RGBA32) : shot;
        const bool result = restored && rgba &&
                            SDL_UpdateTexture(popup_texture_, nullptr, rgba->pixels, rgba->pitch);
        if (rgba != shot) SDL_DestroySurface(rgba);
        SDL_DestroySurface(shot);
        return result;
    }

    void show_touch_area(SDL_Window* window, SDL_FRect rect, int width, int height) {
        visible_window_ = window;
        // The same fractions apply to drawable pixels and mouse coordinates in
        // window points. Letterboxing and Retina scaling use the same bounds.
        visible_rect_ = {rect.x / width, rect.y / height, rect.w / width, rect.h / height};
    }

    void cancel_touch() {
        if (drag_window_ != 0) {
            SDL_CaptureMouse(false);
            drag_window_ = 0;
        }
        cafe_.cancel_vpad_touch();
    }

    bool pointer(SDL_WindowID window, float x, float y, bool release, bool motion,
                 uint64_t timestamp_ns) {
        if (NWII_CACHED_GETENV("NWIIU_PAD_SCRIPT_ONLY") != nullptr) return false;
        if (!visible_window_ || window != SDL_GetWindowID(visible_window_)) return false;
        const bool dragging = drag_window_ == window;
        if (!dragging && (release || motion)) return false;

        int width = 0, height = 0;
        if (!SDL_GetWindowSize(visible_window_, &width, &height) || width <= 0 || height <= 0) {
            if (dragging) cancel_touch();
            return false;
        }
        x = (x / width - visible_rect_.x) / visible_rect_.w;
        y = (y / height - visible_rect_.y) / visible_rect_.h;
        if (!dragging && (x < 0 || x >= 1 || y < 0 || y >= 1)) return false;
        if (!dragging) {
            drag_window_ = window;
            SDL_CaptureMouse(true);
        }
        const auto raw_x = static_cast<uint16_t>(std::lround(std::clamp(x, 0.0f, 1.0f) * 4095));
        const auto raw_y = static_cast<uint16_t>(std::lround((1 - std::clamp(y, 0.0f, 1.0f)) *
                                                               4094 + 1));
        uint64_t arrival_us = 0;
        if (NWII_CACHED_GETENV("NWIIU_DRC_TOUCH_TRACE")) {
            arrival_us = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            const uint64_t now_ns = SDL_GetTicksNS();
            const uint64_t pending_us = timestamp_ns && timestamp_ns <= now_ns
                                          ? (now_ns - timestamp_ns) / 1000 : 0;
            std::fprintf(stderr, "DRC-TOUCH-EVENT down=%u motion=%u raw=%u,%u "
                                 "arrival_us=%llu pending_us=%llu layout=%s\n",
                         unsigned(!release), unsigned(motion), unsigned(raw_x), unsigned(raw_y),
                         static_cast<unsigned long long>(arrival_us),
                         static_cast<unsigned long long>(pending_us), layout_name());
        }
        cafe_.queue_vpad_touch(raw_x, raw_y, !release, motion, arrival_us);
        if (release) {
            drag_window_ = 0;
            SDL_CaptureMouse(false);
        }
        return true;
    }

    CafeRuntime& cafe_;
    SDL_Window* tv_{};
    SDL_Renderer* tv_renderer_{};
    SDL_Window* popup_{};
    SDL_Renderer* popup_renderer_{};
    SDL_Texture* popup_texture_{};
    uint32_t popup_width_{}, popup_height_{};
    uint64_t uploaded_revision_{};
    bool popup_dirty_{};
    GamePadLayout layout_{GamePadLayout::hidden};
    SDL_Window* visible_window_{};
    SDL_FRect visible_rect_{};
    SDL_WindowID drag_window_{};
};

} // namespace nwii::runtime

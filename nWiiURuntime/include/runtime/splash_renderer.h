#pragma once

#include "runtime/native_movie.h"
#include "runtime/gpu_time.h"
#include "runtime/env_cache.h"
#include "runtime/env_parse.h"
#include "runtime/cafe_runtime.h"
#include "runtime/execution_image.h"
#include "runtime/flightrec.h"
#include "runtime/gx2_bcn.h"
#include "runtime/gx2_draw_prep.h"
#include "runtime/gx2_prep_draw.h"
#include "runtime/gx2_prep_index_hash.h"
#include "runtime/gx2_depth_array.h"
#include "runtime/gx2_poly_offset.h"
#include "runtime/gx2_format.h"
#include "runtime/latte_tiling.h"
#include "runtime/frame_cost.h"
#include "runtime/heap_oplog.h"
#include "runtime/host_pc_sample.h"
#include "runtime/latte_surface.h"
#include "runtime/gx2_mrt.h"
#include "runtime/gx2_rt_sample.h"
#include "runtime/gx2_rt_mip.h"
#include "runtime/target_dump.h"
#include "runtime/gx2_scan_convert.h"
#include "runtime/scan_async.h"
#include "runtime/gx2_sampler.h"
#include "runtime/gx2_surface_cache.h"
#include "runtime/gx2_surface_copy.h"
#include "runtime/gx2_surface_readback.h"
#include "runtime/gx2_runtime.h"
#include "runtime/gx2_uniform_read.h"
#include "runtime/gx2_texture_signature.h"
#include "runtime/tex_preload.h"
#include "runtime/compile_card.h"
#include "runtime/load_overlay.h"
#include "runtime/res_scale.h"
#include "runtime/metalfx_upscale.h"
#include "runtime/latte_shader.h"
#include "runtime/sdl_gamepad_display.h"
#include "runtime/sdl_present_geometry.h"
#include "runtime/sdl_controller.h"
#include "runtime/splash_input_bindings.h"
#include "runtime/dsu_controller.h"
#include "runtime/mac_menu_controls.h"
#include "runtime/shader_async.h"
#include "runtime/shader_cache.h"
#include "runtime/first_launch.h"
#include "runtime/pretranslate.h"
#include "runtime/title_config.h"
#include "runtime/gx2_raster_state.h"
#include "runtime/splash_gpu.h"
#include "runtime/async_render.h"
#include "runtime/render_thread.h"
#include "runtime/snap_plan.h"

#include <thread>
#include <exception>
#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <bit>
#include <cmath>
#include <limits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#ifdef NWIIU_PGO_GEN
extern "C" int __llvm_profile_write_file(void);
#endif

namespace nwii::runtime {

class SplashRenderer {
public:
    SplashRenderer(ExecutionImage& image, CafeRuntime& cafe)
        : image_(image), cafe_(cafe), gx2_(cafe.gx2()), gamepad_display_(cafe) {
        if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) {
            fail("SDL_Init");
        }
        window_ = SDL_CreateWindow(NWII_CACHED_GETENV("NWIIU_WINDOW_TITLE") != nullptr ? NWII_CACHED_GETENV("NWIIU_WINDOW_TITLE") : "nWiiURecomp", 1280, 720,
                                   SDL_WINDOW_RESIZABLE |
                                       // pm-mfx2 NWIIU_WINDOW_HIDPI (default on): real
                                       // pixels on Retina for the card and the present
                                       (cardtext::hidpi_window(NWII_CACHED_GETENV("NWIIU_WINDOW_HIDPI"))
                                            ? SDL_WINDOW_HIGH_PIXEL_DENSITY
                                            : 0));
        if (window_ == nullptr) {
            SDL_Quit();
            fail("SDL_CreateWindow");
        }
        const char* renderer_driver = NWII_CACHED_GETENV("NWIIU_RENDER_DRIVER");
        if (renderer_driver == nullptr) {
#if defined(__APPLE__)
            renderer_driver = "metal";
#else
            renderer_driver = "vulkan";
#endif
        }
        renderer_ = SDL_CreateRenderer(window_, renderer_driver);
        if (renderer_ == nullptr) {
            SDL_DestroyWindow(window_);
            window_ = nullptr;
            SDL_Quit();
            fail("SDL Vulkan renderer");
        }
        SDL_AudioSpec audio_spec{};
        audio_spec.format = SDL_AUDIO_S16;
        audio_spec.channels = 2;
        audio_spec.freq = 48000;
        audio_ = SDL_OpenAudioDeviceStream(
            SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &audio_spec, nullptr, nullptr);
        if (audio_ == nullptr || !SDL_ResumeAudioStreamDevice(audio_)) {
            SDL_DestroyAudioStream(audio_);
            audio_ = nullptr;
            SDL_DestroyRenderer(renderer_);
            renderer_ = nullptr;
            SDL_DestroyWindow(window_);
            window_ = nullptr;
            SDL_Quit();
            fail("SDL audio");
        }
        gpu_ = std::make_unique<SplashGpu>();
        const auto initial_layout = NWII_CACHED_GETENV("NWIIU_DRC_PRESENT")
            ? GamePadLayout::corner : GamePadLayout::hidden;
#if defined(__APPLE__)
        menu_controls_.attach(this, request_menu_control, static_cast<int>(initial_layout),
                              active_upscale(), !res_cfg_.on() && metalfx::available(),
                              input_control);
#endif
        run_startup_prewarm();
        controller_.initialize(NWII_CACHED_GETENV("NWIIU_CONTROLLER_MAPPINGS"));
        std::error_code bindings_ec;
        if (std::filesystem::exists(bindings_.path(), bindings_ec)) {
            std::string error;
            if (!bindings_.load(error)) std::fprintf(stderr, "CONTROLS: %s\n", error.c_str());
        }
        controller_.select(bindings_.device);
        dsu_.initialize(NWII_CACHED_GETENV("NWIIU_DSU_SERVER"));
        gamepad_display_.initialize(window_, renderer_, initial_layout);
        gx2_.attach_event_callback(this, render_event);
        install_surface_hook();
        // NWIIU_ASYNC_RENDER=1 (default off) records GX2 events into
        // a command ring on the guest thread; this (SDL main) thread renders.
        if (const char* async = NWII_CACHED_GETENV("NWIIU_ASYNC_RENDER");
            async != nullptr && async[0] == '1') {
            async_ = true;
            if (const char* frames = NWII_CACHED_GETENV("NWIIU_ASYNC_FRAMES")) {
                async_frames_ = std::max<uint32_t>(
                    1, static_cast<uint32_t>(std::strtoul(frames, nullptr, 10)));
            }
            gx2_.set_async_render(
                [this](int timeout_us) { async_service(timeout_us); },
                [this] { async_wake(); });
            std::fprintf(stderr,
                         "ASYNC-RENDER on: ring, <= %u frames in flight\n",
                         async_frames_);
        }
        // csrender NWIIU_RENDER_THREAD=1|serial (default off): live-read
        // render thread (render_thread.h). The guest thread queues events
        // without snapshots; this (SDL main) thread reads guest memory when
        // it executes them, ordered by the ticket fences in Gx2Runtime.
        if (const auto mode = rthread::parse_mode(
                NWII_CACHED_GETENV("NWIIU_RENDER_THREAD"));
            mode != rthread::Mode::off) {
            const char* host = NWII_CACHED_GETENV("NWIIU_HOST_THREADS");
            if (async_) {
                std::fprintf(stderr, "RENDER-THREAD ignored: NWIIU_ASYNC_RENDER is set\n");
            } else if (host != nullptr && std::atoi(host) != 0) {
                std::fprintf(stderr, "RENDER-THREAD ignored: needs NWIIU_HOST_THREADS=0\n");
            } else {
                async_ = true;
                live_ = true;
                live_serial_ = mode == rthread::Mode::serial;
                const char* verify = NWII_CACHED_GETENV("NWIIU_RENDER_THREAD_VERIFY");
                live_verify_ = verify != nullptr && verify[0] == '1';
                // 256 slots of ~12.6 KB stay inside the L2 cache; a full ring
                // only makes the guest wait for one slot (back pressure).
                live_ring_ = std::make_unique<rthread::Ring<LiveCommand>>(
                    rthread::parse_ring_slots(NWII_CACHED_GETENV("NWIIU_RENDER_THREAD_RING")));
                gx2_.set_async_render(
                    [this](int timeout_us) { live_service(timeout_us); },
                    [this] { live_ring_->interrupt(); });
                gx2_.set_render_live(
                    [this] { return live_ring_->submitted(); },
                    [this](uint64_t ticket, int kind) { live_wait(ticket, kind); },
                    [this](const Gx2SurfaceOp& op) { return live_surface_request(op); },
                    [this] { return live_ring_->completed(); });
                uint32_t frames = 0;
                if (const char* value = NWII_CACHED_GETENV("NWIIU_RENDER_THREAD_FRAMES"))
                    frames = value[0] == '1' && !live_serial_ ? 1 : 0;
                gx2_.set_render_live_frames(frames);
                // stage 2b: surface requests with a known "handled" answer
                // are queued without a fence (default off).
                const char* surf_async = NWII_CACHED_GETENV("NWIIU_RENDER_THREAD_SURF_ASYNC");
                // 1 = clears only (Cemu: GX2CopySurface / depth convert are
                // finished when the call returns, i.e. a drain the title may
                // rely on); 2 = clears, copies and depth copies.
                live_surf_async_ = live_serial_ ? 0
                                 : rthread::parse_surf_async(surf_async);
                // stage 2c: by-value copies of each queued draw's inputs
                // (default off).
                // stage 2d (=2): only the bytes the shaders read (snap_plan.h).
                live_snap_level_ = rthread::parse_snap(NWII_CACHED_GETENV("NWIIU_RENDER_THREAD_SNAP"));
                // level 2 is only correct with by-value draw inputs
                if (const uint32_t level = rthread::effective_surf_async(
                        live_surf_async_, live_snap_level_, live_serial_);
                    level != live_surf_async_) {
                    std::fprintf(stderr, "RENDER-THREAD surf_async=2 needs "
                                         "NWIIU_RENDER_THREAD_SNAP=1|2: using 1 (clears only)\n");
                    live_surf_async_ = level;
                }
                if (live_snap_level_ != 0) {
                    const size_t mb = rthread::parse_size(
                        NWII_CACHED_GETENV("NWIIU_RENDER_THREAD_SNAP_MB"), 64, 4, 1024);
                    live_snap_vtx_max_ = static_cast<uint32_t>(
                        rthread::parse_size(NWII_CACHED_GETENV("NWIIU_RENDER_THREAD_SNAP_VTX_KB"),
                                            1024, 1, 65536) << 10);
                    // stage 2e (NWIIU_RENDER_THREAD_SNAP_DESC=1): descriptors
                    // shared by content-checked slots after the arena
                    const char* desc = NWII_CACHED_GETENV("NWIIU_RENDER_THREAD_SNAP_DESC");
                    const bool desc_on = desc != nullptr && desc[0] == '1' && desc[1] == 0;
                    constexpr uint32_t kDescSlots = 16384;
                    live_snap_ = std::make_unique<rthread::SnapArena>(
                        mb << 20, desc_on ? rthread::DescCache::storage_bytes(kDescSlots) : 0);
                    if (desc_on)
                        live_desc_ = std::make_unique<rthread::DescCache>(
                            live_snap_->extra(), live_snap_->extra_offset(), kDescSlots);
                    // VERIFY with level 2: a record-time copy of the stage 2c
                    // ranges (vertex buffers up to 8 MB) that every renderer
                    // read is compared with (rthread::ReadCheck).
                    if (live_snap_level_ >= 2 && live_verify_)
                        live_shadow_ = std::make_unique<rthread::SnapArena>(size_t{256} << 20);
                }
                std::fprintf(stderr,
                             "RENDER-THREAD on: live reads, no snapshots, mode=%s verify=%d "
                             "frames_in_flight=%u ring=%zu surf_async=%d snap=%u snap_mb=%zu "
                             "snap_vtx_kb=%u read_check=%d snap_desc=%d vtx_range=%d\n",
                             live_serial_ ? "serial" : "on", live_verify_ ? 1 : 0, frames,
                             live_ring_->capacity(), live_surf_async_, live_snap_level_,
                             live_snap_ ? live_snap_->capacity() >> 20 : size_t{0},
                             live_snap_vtx_max_ >> 10, live_shadow_ ? 1 : 0,
                             live_desc_ ? 1 : 0, vtx_range_on_ ? 1 : 0);
            }
        }
    }

    ~SplashRenderer() {
        shader_async::shutdown_global();  // jobs reference this renderer
        if (async_) {
            gx2_.set_render_live({}, {}, {});
            gx2_.set_async_render({}, {});
            std::lock_guard lock(async_mutex_);
            async_queue_.clear();
        }
        gx2_.attach_event_callback(nullptr, nullptr);
        if (auto* tail_cache = shcache::ShaderCache::instance(); tail_cache != nullptr)
            tail_cache->set_tail_hold_pump({});  // the pump captures this renderer
        if (prewarm_job_) prewarm_job_->cancel();  // a background prewarm: stop, do not finish the list
        prewarm_job_.reset();
        std::fprintf(stderr, "%s\n",
                     progress::live_count_line(progress::read(), swap_count_, "exit")
                         .c_str());
        if (const auto snap = progress::read(); snap.stalls != 0) {
            std::fprintf(stderr, "SHADER-LIVE-SUMMARY stalls=%llu stall_ms=%llu\n",
                         static_cast<unsigned long long>(snap.stalls),
                         static_cast<unsigned long long>(snap.stall_ms));
        }
        for (const auto& [address, target] : targets_) {
            (void)address;
            SDL_DestroyTexture(target.texture);
        }
        try {
            scan_async_drain();
        } catch (...) {
        }
        for (auto& scan : scan_targets_) {
            SDL_DestroyTexture(scan.texture);
        }
        release_mfx_ring();
        SDL_DestroyTexture(movie_texture_);
        SDL_DestroyTexture(feedback_target_.texture);
        for (const auto& [key, texture] : textures_) {
            (void)key;
            SDL_DestroyTexture(texture);
        }
        menu_controls_.detach();
        gamepad_display_.shutdown();
        controller_.shutdown();
        SDL_DestroyAudioStream(audio_);
        SDL_DestroyRenderer(renderer_);
        gpu_.reset();
        SDL_DestroyWindow(window_);
        SDL_Quit();
    }

    SplashRenderer(const SplashRenderer&) = delete;
    SplashRenderer& operator=(const SplashRenderer&) = delete;

    bool pump_events() {
        if (NWII_CACHED_GETENV("NWIIU_EVENT_PUMP_TRACE") != nullptr) {
            const uint64_t now = SDL_GetTicks();
            if (event_pump_ms_ != 0 && now - event_pump_ms_ > 100) {
                std::fprintf(stderr, "EVENT-PUMP gap_ms=%llu swap=%llu\n",
                             static_cast<unsigned long long>(now - event_pump_ms_),
                             static_cast<unsigned long long>(swap_count_));
            }
            event_pump_ms_ = now;
        }
        const bool capture = menu_controls_.wants_gamepad_capture();
        if (capture != capturing_gamepad_) {
            if (capture) {
                const char* hint = SDL_GetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS);
                previous_background_hint_ = hint ? std::optional<std::string>(hint) : std::nullopt;
                SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
            } else if (previous_background_hint_) {
                SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, previous_background_hint_->c_str());
            } else {
                SDL_ResetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS);
            }
            capturing_gamepad_ = capture;
        }
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_EVENT_QUIT ||
                (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED &&
                 event.window.windowID == SDL_GetWindowID(window_))) {
                return false;
            }
            if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
                event.key.scancode == SDL_SCANCODE_F1 && !menu_controls_.attached() &&
                gamepad_display_.focused()) {
                gamepad_display_.cycle_layout();
            }
            controller_.handle(event);
            if (event.type == SDL_EVENT_GAMEPAD_ADDED ||
                event.type == SDL_EVENT_GAMEPAD_REMAPPED ||
                event.type == SDL_EVENT_GAMEPAD_REMOVED) {
                menu_controls_.input_devices_changed();
            }
            if (menu_controls_.wants_gamepad_capture() && controller_.id() != 0) {
                if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && event.gbutton.which == controller_.id()) {
                    const char* button = SplashInputBindings::button_name(
                        static_cast<SDL_GamepadButton>(event.gbutton.button));
                    if (button) menu_controls_.capture_gamepad(button);
                }
                if (event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && event.gaxis.which == controller_.id() &&
                    std::abs(int(event.gaxis.value)) >= 24576) {
                    const char* axis = SDL_GetGamepadStringForAxis(static_cast<SDL_GamepadAxis>(event.gaxis.axis));
                    if (axis) {
                        const auto binding = std::string(event.gaxis.value < 0 ? "-" : "+") + axis;
                        menu_controls_.capture_gamepad(binding.c_str());
                    }
                }
            }
            if (!gamepad_display_.handle(event)) {
                handle_audio_button(event);
            }
        }
        apply_menu_controls();
        if (NWII_CACHED_GETENV("NWIIU_CAPTURE_EXPERIMENT_FILE") != nullptr ||
            NWII_CACHED_GETENV("NWIIU_AUDIO_EXPERIMENT_FILE") != nullptr) {
            const int focused = gamepad_display_.focused();
            if (focused != capture_focus_last_) {
                capture_focus_last_ = focused;
                std::fprintf(stderr, "CAPTURE-FOCUS swap=%llu focused=%d\n",
                    static_cast<unsigned long long>(swap_count_), focused);
            }
        }
        const bool editing = menu_controls_.editing_input();
        const auto source = bindings_.source;
        const auto enabled = [source, editing](InputSource type) {
            return !editing && (source == InputSource::automatic || source == type);
        };
        VpadInput keyboard;
        if (enabled(InputSource::keyboard)) {
            int num_keys{};
            const bool* keys = SDL_GetKeyboardState(&num_keys);
            keyboard = bindings_.keyboard_input(keys, num_keys);
            normalize_vpad_sticks(keyboard.sticks);
        }
        uint32_t buttons = keyboard.buttons;
        const char* auto_a_duration = NWII_CACHED_GETENV("NWIIU_AUTO_A_MS");
        const uint64_t auto_a_limit =
            auto_a_duration == nullptr
                ? 5000u
                : static_cast<uint64_t>(
                      std::strtoull(auto_a_duration, nullptr, 10));
        if (NWII_CACHED_GETENV("NWIIU_AUTO_A") != nullptr &&
            SDL_GetTicks() < auto_a_limit &&
            (SDL_GetTicks() / 500) % 2 == 0) {
            buttons |= 1u << 15;
        }
        if (NWII_CACHED_GETENV("NWIIU_AUTO_START") != nullptr &&
            (SDL_GetTicks() / 500) % 2 == 0) {
            buttons |= 1u << 3;
        }
        // Read DSU each pump so switching sources does not leave old samples queued.
        VpadInput input = dsu_.read();
        if (!enabled(InputSource::dsu)) input = {};
        const auto local = enabled(InputSource::gamepad)
            ? bindings_.gamepad_input(controller_.gamepad()) : VpadInput{};
        input.buttons |= buttons | local.buttons;
        for (size_t i = 0; i < input.sticks.size(); i += 2) {
            const auto magnitude = [i](const auto& sticks) {
                return sticks[i] * sticks[i] + sticks[i + 1] * sticks[i + 1];
            };
            if (magnitude(local.sticks) > magnitude(input.sticks)) {
                input.sticks[i] = local.sticks[i];
                input.sticks[i + 1] = local.sticks[i + 1];
            }
            if (magnitude(keyboard.sticks) > 0.0f) {
                input.sticks[i] = keyboard.sticks[i];
                input.sticks[i + 1] = keyboard.sticks[i + 1];
            }
        }
        cafe_.set_vpad_input(input);
        return true;
    }

private:
    SDL_FRect audio_button_rect() const {
        int width = 0, height = 0;
        SDL_GetWindowSize(window_, &width, &height);
        return {std::max(8.0f, static_cast<float>(width) - 104.0f), 8.0f, 96.0f, 30.0f};
    }

    bool toggle_audio_mute() {
        const bool muted = !audio_muted_;
        if (!SDL_SetAudioStreamGain(audio_, muted ? 0.0f : 1.0f)) return false;
        audio_muted_ = muted;
        menu_controls_.set_muted(muted);
        if (NWII_CACHED_GETENV("NWIIU_AUDIO_TRACE") != nullptr) {
            std::fprintf(stderr, "AUDIO-MUTE muted=%u gain=%.1f\n",
                         unsigned(muted), SDL_GetAudioStreamGain(audio_));
        }
        return true;
    }

    void handle_audio_button(const SDL_Event& event) {
        if (menu_controls_.attached()) return;
        if (event.type != SDL_EVENT_MOUSE_BUTTON_UP || event.button.button != SDL_BUTTON_LEFT ||
            event.button.windowID != SDL_GetWindowID(window_)) return;
        const SDL_FRect rect = audio_button_rect();
        const SDL_FPoint point{event.button.x, event.button.y};
        if (NWII_CACHED_GETENV("NWIIU_AUDIO_TRACE") != nullptr) {
            std::fprintf(stderr, "AUDIO-BUTTON x=%.1f y=%.1f hit=%u\n", point.x, point.y,
                         SDL_PointInRectFloat(&point, &rect));
        }
        if (SDL_PointInRectFloat(&point, &rect) && !toggle_audio_mute()) fail("SDL audio mute");
    }

    bool draw_audio_button() {
        if (menu_controls_.attached()) return true;
        int width = 0, height = 0, output_width = 0, output_height = 0;
        if (!SDL_GetWindowSize(window_, &width, &height) || width <= 0 || height <= 0 ||
            !SDL_GetCurrentRenderOutputSize(renderer_, &output_width, &output_height)) return false;
        float old_x = 1, old_y = 1;
        SDL_GetRenderScale(renderer_, &old_x, &old_y);
        Uint8 r = 0, g = 0, b = 0, a = 0;
        SDL_GetRenderDrawColor(renderer_, &r, &g, &b, &a);
        const SDL_FRect rect = audio_button_rect();
        const bool ok = SDL_SetRenderScale(renderer_, float(output_width) / width, float(output_height) / height) &&
            SDL_SetRenderDrawColor(renderer_, 32, 35, 42, 255) &&
            SDL_RenderFillRect(renderer_, &rect) &&
            SDL_SetRenderDrawColor(renderer_, 235, 237, 240, 255) &&
            SDL_RenderRect(renderer_, &rect) &&
            SDL_RenderDebugText(renderer_, rect.x + 10, rect.y + 11, audio_muted_ ? "Unmute" : "Mute");
        SDL_SetRenderScale(renderer_, old_x, old_y);
        SDL_SetRenderDrawColor(renderer_, r, g, b, a);
        return ok;
    }

    struct Target {
        SDL_Texture* texture{};
        uint32_t width{};
        uint32_t height{};
        bool static_texture{};
        std::vector<uint8_t> pixels;
        // pm-mfx NWIIU_UPSCALE_ZEROCOPY: when set, the frame to present is this
        // (non-owning) IOSurface ring texture instead of `texture`; `pixels`
        // then hold the 1x frame (dumps read the surface back).
        SDL_Texture* present{};
        uint64_t revision{};
    };

    struct Surface {
        uint32_t width{};
        uint32_t height{};
        uint32_t format{};
        uint32_t image_size{};
        uint32_t image{};
        uint32_t mode{};
        uint32_t swizzle{};
        uint32_t pitch{};
        uint32_t component_map{};
    };

    [[noreturn]] static void fail(const char* operation) {
        throw std::runtime_error(std::string{operation} + ": " +
                                 SDL_GetError());
    }

    static float as_float(uint32_t value) {
        return std::bit_cast<float>(value);
    }

    // csrender stage 2b: a descriptor word, from the by-value copies of the
    // surface request being executed when they cover it, else guest memory.
    uint32_t desc_read32(uint32_t address) const {
        if (desc_overlay_ != nullptr) [[unlikely]] {
            for (const auto& copy : *desc_overlay_)
                if (copy.covers(address, 4)) return copy.be32(address);
        }
        return mem_.read32(address, 0);
    }
    Surface surface(uint32_t descriptor) const {
        return {
            desc_read32(descriptor + 0x04),
            desc_read32(descriptor + 0x08),
            desc_read32(descriptor + 0x14),
            desc_read32(descriptor + 0x20),
            desc_read32(descriptor + 0x24),
            desc_read32(descriptor + 0x30),
            desc_read32(descriptor + 0x34),
            desc_read32(descriptor + 0x3C),
            desc_read32(descriptor + 0x84),
        };
    }
    // wwhd6 NWIIU_RT_MIP: the surface a descriptor describes at mip `level`
    // (smaller size, the level's own key address). Level 0 = surface().
    Surface surface_level(uint32_t descriptor, uint32_t level) const {
        Surface value = surface(descriptor);
        if (level == 0) {
            return value;
        }
        auto& memory = mem_;
        const uint32_t mip_ptr = memory.read32(descriptor + 0x2C, 0);
        const uint32_t offset0 = memory.read32(descriptor + 0x40, 0);
        const uint32_t offset_n =
            memory.read32(descriptor + 0x40 + 4u * std::min(level - 1u, 12u), 0);
        value.image = rt_mip_image(value.image, value.image_size, mip_ptr, level,
                                   offset0, offset_n);
        value.width = rt_mip_dim(value.width, level);
        value.height = rt_mip_dim(value.height, level);
        return value;
    }
    // Colour buffer surface: with NWIIU_RT_MIP the buffer's viewMip (0x74)
    // selects the mip level the draw renders into.
    Surface color_surface(uint32_t descriptor) const {
        if (!rt_mip_on_ || descriptor == 0) {
            return surface(descriptor);
        }
        return surface_level(descriptor, mem_.read32(descriptor + 0x74, 0));
    }
    using TargetKey =
        std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
                   uint32_t, uint32_t, uint32_t>;
    using TextureKey = std::pair<TargetKey, uint32_t>;

    static TargetKey target_key(const Surface& value) {
        return {value.image, value.width, value.height, value.format,
                value.image_size, value.mode, value.swizzle, value.pitch};
    }
    static TextureKey texture_key(const Surface& value) {
        return {target_key(value), value.component_map};
    }

    // pmgrain: shared addrlib element order (runtime/latte_tiling.h).
    static uint32_t tiled_offset(uint32_t x, uint32_t y, uint32_t pitch,
                                 uint32_t mode, uint32_t swizzle,
                                 uint32_t bytes_per_element) {
        return latte::tile_legacy()
                   ? latte::legacy_renderer_offset(x, y, pitch, mode, swizzle,
                                                   bytes_per_element)
                   : latte::tiled_offset(x, y, pitch, mode, swizzle,
                                         bytes_per_element);
    }

    static std::array<uint8_t, 4> rgb565(uint16_t value) {
        return {
            static_cast<uint8_t>(((value >> 11) & 31u) * 255u / 31u),
            static_cast<uint8_t>(((value >> 5) & 63u) * 255u / 63u),
            static_cast<uint8_t>((value & 31u) * 255u / 31u),
            255,
        };
    }

    template <uint32_t BlockBytes, typename Decode>
    void decode_bc_blocks(const Surface& surface, std::vector<uint8_t>& pixels,
                          Decode decode) const {
        const uint32_t block_pitch = surface.pitch;
        const uint32_t block_width = (surface.width + 3) / 4;
        const uint32_t block_height = (surface.height + 3) / 4;
        for (uint32_t by = band_lo(); by < std::min(block_height, band_hi()); ++by) {
            for (uint32_t bx = 0; bx < block_width; ++bx) {
                const uint32_t offset = tiled_offset(
                    bx, by, block_pitch, surface.mode, surface.swizzle, BlockBytes);
                if (offset > surface.image_size || BlockBytes > surface.image_size - offset) {
                    throw std::runtime_error("BC color block exceeds GX2 surface");
                }
                std::array<uint8_t, BlockBytes> block{};
                for (uint32_t i = 0; i < block.size(); ++i) {
                    block[i] =
                        src8(surface.image + offset + i);
                }
                bcn_store_block(decode(block.data()), bx, by, surface.width,
                                surface.height, pixels.data());
            }
        }
    }

    void decode_bc3(const Surface& surface, std::vector<uint8_t>& pixels) const {
        const uint32_t block_width = (surface.width + 3) / 4;
        const uint32_t block_height = (surface.height + 3) / 4;
        for (uint32_t by = band_lo(); by < std::min(block_height, band_hi()); ++by) {
            for (uint32_t bx = 0; bx < block_width; ++bx) {
                const uint32_t offset = tiled_offset(
                    bx, by, surface.pitch, surface.mode, surface.swizzle, 16);
                if (offset + 16 > surface.image_size) {
                    throw std::runtime_error("BC3 block exceeds GX2 surface");
                }
                std::array<uint8_t, 16> block{};
                for (uint32_t i = 0; i < block.size(); ++i) {
                    block[i] =
                        src8(surface.image + offset + i);
                }

                std::array<uint8_t, 8> alpha{block[0], block[1]};
                if (alpha[0] > alpha[1]) {
                    for (uint32_t i = 1; i <= 6; ++i) {
                        alpha[i + 1] = static_cast<uint8_t>(
                            ((7u - i) * alpha[0] + i * alpha[1]) / 7u);
                    }
                } else {
                    for (uint32_t i = 1; i <= 4; ++i) {
                        alpha[i + 1] = static_cast<uint8_t>(
                            ((5u - i) * alpha[0] + i * alpha[1]) / 5u);
                    }
                    alpha[6] = 0;
                    alpha[7] = 255;
                }
                uint64_t alpha_indices = 0;
                for (uint32_t i = 0; i < 6; ++i) {
                    alpha_indices |=
                        static_cast<uint64_t>(block[i + 2]) << (8u * i);
                }

                const uint16_t c0 =
                    static_cast<uint16_t>(block[8] | (block[9] << 8));
                const uint16_t c1 =
                    static_cast<uint16_t>(block[10] | (block[11] << 8));
                std::array<std::array<uint8_t, 4>, 4> colors{
                    rgb565(c0), rgb565(c1), {}, {}};
                for (uint32_t component = 0; component < 3; ++component) {
                    colors[2][component] = static_cast<uint8_t>(
                        (2u * colors[0][component] + colors[1][component]) /
                        3u);
                    colors[3][component] = static_cast<uint8_t>(
                        (colors[0][component] + 2u * colors[1][component]) /
                        3u);
                }
                const uint32_t color_indices =
                    static_cast<uint32_t>(block[12]) |
                    (static_cast<uint32_t>(block[13]) << 8) |
                    (static_cast<uint32_t>(block[14]) << 16) |
                    (static_cast<uint32_t>(block[15]) << 24);
                for (uint32_t y = 0; y < 4; ++y) {
                    for (uint32_t x = 0; x < 4; ++x) {
                        const uint32_t px = bx * 4 + x;
                        const uint32_t py = by * 4 + y;
                        if (px >= surface.width || py >= surface.height) {
                            continue;
                        }
                        const uint32_t pixel = y * 4 + x;
                        const auto& color =
                            colors[(color_indices >> (2u * pixel)) & 3u];
                        const size_t destination =
                            (static_cast<size_t>(py) * surface.width + px) * 4;
                        std::copy_n(color.begin(), 3,
                                    pixels.begin() + destination);
                        pixels[destination + 3] =
                            alpha[(alpha_indices >> (3u * pixel)) & 7u];
                    }
                }
            }
        }
    }

    void decode_bc4(const Surface& surface, std::vector<uint8_t>& pixels) const {

        const uint32_t block_pitch = surface.pitch;
        const uint32_t block_width = (surface.width + 3) / 4;
        const uint32_t block_height = (surface.height + 3) / 4;
        for (uint32_t by = band_lo(); by < std::min(block_height, band_hi()); ++by) {
            for (uint32_t bx = 0; bx < block_width; ++bx) {
                const uint32_t offset = tiled_offset(
                    bx, by, block_pitch, surface.mode, surface.swizzle, 8);
                if (offset + 8 > surface.image_size) {
                    throw std::runtime_error("BC4 block exceeds GX2 surface");
                }
                std::array<uint8_t, 8> block{};
                for (uint32_t i = 0; i < block.size(); ++i) {
                    block[i] =
                        src8(surface.image + offset + i);
                }
                std::array<uint8_t, 8> values{block[0], block[1]};
                if (block[0] > block[1]) {
                    for (uint32_t i = 1; i <= 6; ++i) {
                        values[i + 1] = static_cast<uint8_t>(
                            ((7u - i) * block[0] + i * block[1]) / 7u);
                    }
                } else {
                    for (uint32_t i = 1; i <= 4; ++i) {
                        values[i + 1] = static_cast<uint8_t>(
                            ((5u - i) * block[0] + i * block[1]) / 5u);
                    }
                    values[6] = 0;
                    values[7] = 255;
                }
                uint64_t indices = 0;
                for (uint32_t i = 0; i < 6; ++i) {
                    indices |= static_cast<uint64_t>(block[i + 2]) << (8u * i);
                }
                for (uint32_t y = 0; y < 4; ++y) {
                    for (uint32_t x = 0; x < 4; ++x) {
                        const uint32_t px = bx * 4 + x;
                        const uint32_t py = by * 4 + y;
                        if (px >= surface.width || py >= surface.height) {
                            continue;
                        }
                        const uint8_t value =
                            values[(indices >> (3u * (y * 4 + x))) & 7u];
                        const size_t destination =
                            (static_cast<size_t>(py) * surface.width + px) * 4;
                        pixels[destination + 0] = value;
                        pixels[destination + 1] = 0;
                        pixels[destination + 2] = 0;
                        pixels[destination + 3] = 255;
                    }
                }
            }
        }
    }

    // pmstreak: instance-rate fetches (see the vertex stream builder).
    static bool instance_fetch_on() {
        static const bool on =
            drawprep::instance_fetch_enabled(NWII_CACHED_GETENV("NWIIU_INSTANCE_FETCH"));
        return on;
    }
    // tphd-ingame NWIIU_PRIM_LINES=1 (default off; tphd profile): GX2 line
    // list / strip / loop draws use a line-list pipeline (raster key bit 57)
    // instead of being skipped. Needs NWIIU_RASTER_STATE (the bit rides on the
    // raster key); points stay skipped.
    static bool prim_lines_on() {
        static const bool on = [] {
            const char* v = NWII_CACHED_GETENV("NWIIU_PRIM_LINES");
            return v != nullptr && v[0] != '\0' && v[0] != '0';
        }();
        return on;
    }
    bool draws_lines(uint32_t mode) const {
        return prim_lines_on() && raster_on_ && gpu_->depth_supported() &&
               drawprep::line_expandable(mode);
    }
    static bool instancing_on() {
        static const bool on = instance_fetch_on() &&
                               drawprep::instancing_enabled(NWII_CACHED_GETENV("NWIIU_INSTANCING"));
        return on;
    }
    uint64_t deinstanced_draws_ = 0;
    static const std::vector<LatteVertexInput>& no_vertex_inputs() {
        static const std::vector<LatteVertexInput> none;
        return none;
    }
    static const std::vector<LatteFetchRate>& no_fetch_rates() {
        static const std::vector<LatteFetchRate> none;
        return none;
    }
    static bool instance_rate_input(const std::vector<LatteFetchRate>& rates,
                                    uint32_t semantic) {
        for (const auto& r : rates)
            if (r.semantic == semantic) return r.instance;
        return false;
    }
    // Fetch rates of the bound fetch shader, cached per shader address and
    // re-read when its program bytes change.
    const std::vector<LatteFetchRate>& fetch_rates(const Gx2State& state) {
        struct Entry { std::vector<uint8_t> program; std::vector<LatteFetchRate> rates; };
        static std::map<uint32_t, Entry> cache;
        const uint32_t fs = state.fetch_shader_address;
        if (fs == 0) return no_fetch_rates();
        const uint32_t size = mem_.read32(fs + 8, 0);
        const uint32_t address = mem_.read32(fs + 12, 0);
        if (size == 0 || size > 0x10000) return no_fetch_rates();
        std::vector<uint8_t> program(size);
        mem_.read_bytes(address, program, 0);
        if (cache.size() > 4096) cache.clear();
        auto& e = cache[fs];
        if (e.program != program) {
            e.rates = latte_fetch_rates(program);
            e.program = std::move(program);
        }
        return e.rates;
    }

    // pmspike NWIIU_TEX_FAST_DECODE=1: decoders read the surface from one bulk
    // copy (src8) and large BC textures decode in block-row bands on threads.
    struct DecodeSrc {
        uint32_t base = 0, size = 0;
        const uint8_t* data = nullptr;
        uint32_t lo = 0, hi = 0xFFFFFFFFu;
    };
    static DecodeSrc& decode_src() {
        static thread_local DecodeSrc s;
        return s;
    }
    static uint32_t band_lo() { return decode_src().lo; }
    static uint32_t band_hi() { return decode_src().hi; }
    uint8_t src8(uint32_t address) const {
        const DecodeSrc& s = decode_src();
        if (s.data != nullptr && address - s.base < s.size) return s.data[address - s.base];
        return mem_.read8(address, 0);
    }
    static uint64_t count_byte_diffs(const std::vector<uint8_t>& a,
                                     const std::vector<uint8_t>& b) {
        return framecost::count_byte_diffs(a.data(), a.size(), b.data(), b.size());
    }
    static bool tex_fast_decode_on() {
        static const bool on = [] {
            const char* v = NWII_CACHED_GETENV("NWIIU_TEX_FAST_DECODE");
            return v != nullptr && v[0] != '\0' && v[0] != '0';  // =0 opts out of the profile
        }();
        return on;
    }

    // pmvisual NWIIU_TEX_SNORM=1: BC5 with the GX2 snorm number format (0x200).
    static bool snorm_bc5(const Surface& surface) {
        static const bool on = NWII_CACHED_GETENV("NWIIU_TEX_SNORM") != nullptr;
        return on && (surface.format & 0x3Fu) == 0x35 &&
               (surface.format & 0x200u) != 0;
    }

    void decode_bc5(const Surface& surface, std::vector<uint8_t>& pixels) const {
        const uint32_t block_width = (surface.width + 3) / 4;
        const uint32_t block_height = (surface.height + 3) / 4;
        for (uint32_t by = band_lo(); by < std::min(block_height, band_hi()); ++by) {
            for (uint32_t bx = 0; bx < block_width; ++bx) {
                const uint32_t offset = tiled_offset(
                    bx, by, surface.pitch, surface.mode, surface.swizzle, 16);
                if (offset + 16 > surface.image_size) {
                    throw std::runtime_error("BC5 block exceeds GX2 surface");
                }
                std::array<uint8_t, 16> block{};
                for (uint32_t i = 0; i < block.size(); ++i) {
                    block[i] =
                        src8(surface.image + offset + i);
                }
                const auto channel = [&block](uint32_t base) {
                    std::array<uint8_t, 8> values{
                        block[base], block[base + 1]};
                    if (values[0] > values[1]) {
                        for (uint32_t i = 1; i <= 6; ++i) {
                            values[i + 1] = static_cast<uint8_t>(
                                ((7u - i) * values[0] + i * values[1]) / 7u);
                        }
                    } else {
                        for (uint32_t i = 1; i <= 4; ++i) {
                            values[i + 1] = static_cast<uint8_t>(
                                ((5u - i) * values[0] + i * values[1]) / 5u);
                        }
                        values[6] = 0;
                        values[7] = 255;
                    }
                    uint64_t indices = 0;
                    for (uint32_t i = 0; i < 6; ++i) {
                        indices |= static_cast<uint64_t>(block[base + 2 + i])
                                   << (8u * i);
                    }
                    return std::pair{values, indices};
                };
                if (snorm_bc5(surface)) {
                    // pmvisual NWIIU_TEX_SNORM: BC5_SNORM normal map -> int8
                    // bytes for an R8G8B8A8_SNORM upload.
                    const auto r = decode_bcn_channel(block.data(), true);
                    const auto g = decode_bcn_channel(block.data() + 8, true);
                    for (uint32_t y = 0; y < 4; ++y) {
                        for (uint32_t x = 0; x < 4; ++x) {
                            const uint32_t px = bx * 4 + x;
                            const uint32_t py = by * 4 + y;
                            if (px >= surface.width || py >= surface.height) {
                                continue;
                            }
                            const size_t d =
                                (static_cast<size_t>(py) * surface.width + px) * 4;
                            pixels[d + 0] = r[y * 4 + x];
                            pixels[d + 1] = g[y * 4 + x];
                            pixels[d + 2] = 0;
                            pixels[d + 3] = 127;
                        }
                    }
                    continue;
                }
                const auto [red, red_indices] = channel(0);
                const auto [green, green_indices] = channel(8);
                for (uint32_t y = 0; y < 4; ++y) {
                    for (uint32_t x = 0; x < 4; ++x) {
                        const uint32_t px = bx * 4 + x;
                        const uint32_t py = by * 4 + y;
                        if (px >= surface.width || py >= surface.height) {
                            continue;
                        }
                        const uint32_t shift = 3u * (y * 4 + x);
                        const size_t destination =
                            (static_cast<size_t>(py) * surface.width + px) * 4;
                        pixels[destination + 0] =
                            red[(red_indices >> shift) & 7u];
                        pixels[destination + 1] =
                            green[(green_indices >> shift) & 7u];
                        pixels[destination + 2] = 0;
                        pixels[destination + 3] = 255;
                    }
                }
            }
        }
    }

    void decode_rgba8(const Surface& surface,
                      std::vector<uint8_t>& pixels) const {
        for (uint32_t y = 0; y < surface.height; ++y) {
            for (uint32_t x = 0; x < surface.width; ++x) {
                const uint32_t source = tiled_offset(
                    x, y, surface.pitch, surface.mode, surface.swizzle, 4);
                if (source + 4 > surface.image_size) {
                    throw std::runtime_error(
                        "RGBA8 pixel exceeds GX2 surface");
                }
                const size_t destination =
                    (static_cast<size_t>(y) * surface.width + x) * 4;
                const uint8_t c0 =
                    src8(surface.image + source);
                const uint8_t c1 =
                    src8(surface.image + source + 1);
                const uint8_t c2 =
                    src8(surface.image + source + 2);
                pixels[destination] =
                    (surface.format & 0x3Fu) == 0x19 ? c2 : c0;
                pixels[destination + 1] = c1;
                pixels[destination + 2] =
                    (surface.format & 0x3Fu) == 0x19 ? c0 : c2;
                pixels[destination + 3] =
                    src8(surface.image + source + 3);
            }
        }
    }

    void decode_rg8(const Surface& surface,
                    std::vector<uint8_t>& pixels) const {
        for (uint32_t y = 0; y < surface.height; ++y) {
            for (uint32_t x = 0; x < surface.width; ++x) {
                const uint32_t source = tiled_offset(
                    x, y, surface.pitch, surface.mode, surface.swizzle, 2);
                if (source + 2 > surface.image_size) {
                    throw std::runtime_error("RG8 pixel exceeds GX2 surface");
                }
                const size_t destination =
                    (static_cast<size_t>(y) * surface.width + x) * 4;
                pixels[destination + 0] =
                    mem_.read8(surface.image + source, 0);
                pixels[destination + 1] =
                    mem_.read8(surface.image + source + 1, 0);
                pixels[destination + 2] = 0;
                pixels[destination + 3] = 255;
            }
        }
    }

    // tphd-gx2: R4_G4 (0x02) / R5_G6_B5 (0x08), gx2_format.h converters.
    void decode_r4g4(const Surface& surface, std::vector<uint8_t>& pixels) const {
        for (uint32_t y = 0; y < surface.height; ++y) {
            for (uint32_t x = 0; x < surface.width; ++x) {
                const uint32_t source = tiled_offset(
                    x, y, surface.pitch, surface.mode, surface.swizzle, 1);
                if (source >= surface.image_size) {
                    throw std::runtime_error("R4G4 pixel exceeds GX2 surface");
                }
                const uint8_t texel = src8(surface.image + source);
                const auto rgba = tex_r4g4_swap_ ? r4g4_to_rgba8_sampled(texel) : r4g4_to_rgba8(texel);
                std::memcpy(pixels.data() + (static_cast<size_t>(y) * surface.width + x) * 4,
                            rgba.data(), 4);
            }
        }
    }

    void decode_r5g6b5(const Surface& surface, std::vector<uint8_t>& pixels) const {
        for (uint32_t y = 0; y < surface.height; ++y) {
            for (uint32_t x = 0; x < surface.width; ++x) {
                const uint32_t source = tiled_offset(
                    x, y, surface.pitch, surface.mode, surface.swizzle, 2);
                if (source + 2 > surface.image_size) {
                    throw std::runtime_error("R5G6B5 pixel exceeds GX2 surface");
                }
                const auto texel = static_cast<uint16_t>(
                    src8(surface.image + source) | (src8(surface.image + source + 1) << 8));
                const auto rgba = r5g6b5_to_rgba8(texel);
                std::memcpy(pixels.data() + (static_cast<size_t>(y) * surface.width + x) * 4,
                            rgba.data(), 4);
            }
        }
    }

    void decode_r16(const Surface& surface,
                    std::vector<uint8_t>& pixels) const {
        for (uint32_t y = 0; y < surface.height; ++y) {
            for (uint32_t x = 0; x < surface.width; ++x) {
                const uint32_t source = tiled_offset(
                    x, y, surface.pitch, surface.mode, surface.swizzle, 2);
                if (source + 2 > surface.image_size) {
                    throw std::runtime_error("R16 pixel exceeds GX2 surface");
                }
                const size_t destination =
                    (static_cast<size_t>(y) * surface.width + x) * 4;
                pixels[destination + 0] = unorm16_to_8(
                    mem_.read8(surface.image + source, 0),
                    mem_.read8(surface.image + source + 1, 0));
                pixels[destination + 1] = 0;
                pixels[destination + 2] = 0;
                pixels[destination + 3] = 255;
            }
        }
    }

    void decode_r8(const Surface& surface,
                   std::vector<uint8_t>& pixels) const {
        for (uint32_t y = 0; y < surface.height; ++y) {
            for (uint32_t x = 0; x < surface.width; ++x) {
                const uint32_t source = tiled_offset(
                    x, y, surface.pitch, surface.mode, surface.swizzle, 1);
                if (source >= surface.image_size) {
                    throw std::runtime_error("R8 pixel exceeds GX2 surface");
                }
                const size_t destination =
                    (static_cast<size_t>(y) * surface.width + x) * 4;
                pixels[destination + 0] =
                    src8(surface.image + source);
                pixels[destination + 1] = 0;
                pixels[destination + 2] = 0;
                pixels[destination + 3] = 255;
            }
        }
    }

    void decode_r32_float(const Surface& surface,
                          std::vector<uint8_t>& pixels) const {
        for (uint32_t y = 0; y < surface.height; ++y) {
            for (uint32_t x = 0; x < surface.width; ++x) {
                const uint32_t source = tiled_offset(
                    x, y, surface.pitch, surface.mode, surface.swizzle, 4);
                if (source + 4 > surface.image_size) {
                    throw std::runtime_error(
                        "R32 float pixel exceeds GX2 surface");
                }
                const float sample = std::bit_cast<float>(
                    mem_.read32(surface.image + source, 0));
                const uint8_t value = static_cast<uint8_t>(
                    std::clamp(sample, 0.0f, 1.0f) * 255.0f);
                const size_t destination =
                    (static_cast<size_t>(y) * surface.width + x) * 4;
                pixels[destination + 0] = value;
                pixels[destination + 1] = 0;
                pixels[destination + 2] = 0;
                pixels[destination + 3] = 255;
            }
        }
    }

    static float decode_half_float(uint16_t value) {
        const bool negative = (value & 0x8000u) != 0;
        const uint32_t exponent = (value >> 10) & 0x1Fu;
        const uint32_t mantissa = value & 0x3FFu;
        float decoded{};
        if (exponent == 0) {
            decoded = std::ldexp(static_cast<float>(mantissa), -24);
        } else if (exponent == 0x1Fu) {
            decoded = mantissa == 0
                          ? std::numeric_limits<float>::infinity()
                          : std::numeric_limits<float>::quiet_NaN();
        } else {
            decoded = std::ldexp(
                1.0f + static_cast<float>(mantissa) / 1024.0f,
                static_cast<int>(exponent) - 15);
        }
        return negative ? -decoded : decoded;
    }

    void decode_r16g16_float(const Surface& surface,
                             std::vector<uint8_t>& pixels) const {
        for (uint32_t y = 0; y < surface.height; ++y) {
            for (uint32_t x = 0; x < surface.width; ++x) {
                const uint32_t source = tiled_offset(
                    x, y, surface.pitch, surface.mode, surface.swizzle, 4);
                if (source + 4 > surface.image_size) {
                    throw std::runtime_error(
                        "RG16 float pixel exceeds GX2 surface");
                }
                const size_t destination =
                    (static_cast<size_t>(y) * surface.width + x) * 4;
                pixels[destination + 0] = float_to_unorm8(decode_half_float(
                    mem_.read16(surface.image + source, 0)));
                pixels[destination + 1] = float_to_unorm8(decode_half_float(
                    mem_.read16(surface.image + source + 2, 0)));
                pixels[destination + 2] = 0;
                pixels[destination + 3] = 255;
            }
        }
    }

    void decode_r24_unorm_x8(const Surface& surface,
                             std::vector<uint8_t>& pixels) const {
        for (uint32_t y = 0; y < surface.height; ++y) {
            for (uint32_t x = 0; x < surface.width; ++x) {
                const uint32_t source = tiled_offset(
                    x, y, surface.pitch, surface.mode, surface.swizzle, 4);
                if (source + 4 > surface.image_size) {
                    throw std::runtime_error(
                        "R24_UNORM_X8 pixel exceeds GX2 surface");
                }
                const uint32_t packed =
                    mem_.read32(surface.image + source, 0);
                const uint8_t depth = static_cast<uint8_t>(
                    ((packed >> 8) * 255u + 0x7FFFFFu) / 0xFFFFFFu);
                const size_t destination =
                    (static_cast<size_t>(y) * surface.width + x) * 4;
                pixels[destination + 0] = depth;
                pixels[destination + 1] = 0;
                pixels[destination + 2] = 0;
                pixels[destination + 3] = 255;
            }
        }
    }

    static float decode_unsigned_float(uint32_t value,
                                       uint32_t mantissa_bits) {
        const uint32_t mantissa_mask = (1u << mantissa_bits) - 1u;
        const uint32_t mantissa = value & mantissa_mask;
        const uint32_t exponent = (value >> mantissa_bits) & 0x1Fu;
        if (exponent == 0) {
            return std::ldexp(static_cast<float>(mantissa),
                              -14 - static_cast<int>(mantissa_bits));
        }
        if (exponent == 0x1Fu) {
            return mantissa == 0 ? std::numeric_limits<float>::infinity()
                                 : std::numeric_limits<float>::quiet_NaN();
        }
        const float significand =
            1.0f + static_cast<float>(mantissa) /
                       static_cast<float>(1u << mantissa_bits);
        return std::ldexp(significand, static_cast<int>(exponent) - 15);
    }

    static uint8_t float_to_unorm8(float value) {
        if (std::isnan(value)) {
            return 0;
        }
        return static_cast<uint8_t>(
            std::clamp(value, 0.0f, 1.0f) * 255.0f);
    }

    void decode_r11g11b10_float(const Surface& surface,
                                std::vector<uint8_t>& pixels) const {
        // GX2_SURFACE_FORMAT_FLOAT_R11_G11_B10 (0x816) packs unsigned R11,
        // G11, and B10 floating-point channels into one 32-bit word.
        for (uint32_t y = 0; y < surface.height; ++y) {
            for (uint32_t x = 0; x < surface.width; ++x) {
                const uint32_t source = tiled_offset(
                    x, y, surface.pitch, surface.mode, surface.swizzle, 4);
                if (source + 4 > surface.image_size) {
                    throw std::runtime_error(
                        "R11G11B10 pixel exceeds GX2 surface");
                }
                const uint32_t packed = mem_.read32(surface.image + source, 0);
                const float red =
                    decode_unsigned_float(packed & 0x7FFu, 6);
                const float green =
                    decode_unsigned_float((packed >> 11) & 0x7FFu, 6);
                const float blue =
                    decode_unsigned_float((packed >> 22) & 0x3FFu, 5);
                const size_t destination =
                    (static_cast<size_t>(y) * surface.width + x) * 4;
                pixels[destination + 0] = float_to_unorm8(red);
                pixels[destination + 1] = float_to_unorm8(green);
                pixels[destination + 2] = float_to_unorm8(blue);
                pixels[destination + 3] = 255;
            }
        }
    }

    static void apply_component_map(uint32_t component_map,
                                    std::vector<uint8_t>& pixels,
                                    uint8_t one = 255) {
        // pmspike2 NWIIU_TEX_COMP_FAST=1: identity maps return at once, others
        // remap whole texel words (gx2_bcn.h; byte-identical to the reference).
        static const bool fast = [] {
            const char* v = NWII_CACHED_GETENV("NWIIU_TEX_COMP_FAST");
            return v != nullptr && v[0] != '\0' && v[0] != '0';
        }();
        if (fast) {
            component_map_fast(component_map, pixels.data(), pixels.size(), one);
        } else {
            component_map_reference(component_map, pixels.data(), pixels.size(), one);
        }
    }

    SDL_Texture* sampled_texture(uint32_t descriptor) {
        if (descriptor == 0) {
            return nullptr;
        }
        const auto value = surface(descriptor);
        if (const auto target = targets_.find(target_key(value));
            target != targets_.end()) {
            return target->second.texture;
        }
        const auto key = texture_key(value);
        if (const auto texture = textures_.find(key);
            texture != textures_.end()) {
            return texture->second;
        }
        std::vector<uint8_t> pixels(
            static_cast<size_t>(value.width) * value.height * 4);
        switch (value.format & 0x3Fu) {
        case 0x01:
            decode_r8(value, pixels);
            break;
        case 0x07:
            decode_rg8(value, pixels);
            break;
        case 0x02:
            decode_r4g4(value, pixels);
            break;
        case 0x08:
            decode_r5g6b5(value, pixels);
            break;
        case 0x05:
            if (!tex_r16_on_ || (value.format & ~0x3Fu) != 0) {
                throw std::runtime_error("unsupported sampled GX2 texture format " + std::to_string(value.format));
            }
            decode_r16(value, pixels);
            break;
        case 0x19:
        case 0x1A:
            decode_rgba8(value, pixels);
            break;
        case 0x0E:
            decode_r32_float(value, pixels);
            break;
        case 0x11:
            decode_r24_unorm_x8(value, pixels);
            break;
        case 0x10:
            decode_r16g16_float(value, pixels);
            break;
        case 0x16:
            decode_r11g11b10_float(value, pixels);
            break;
        case 0x31:
            decode_bc_blocks<8>(value, pixels, bc1_block_rgba);
            break;
        case 0x32:
            decode_bc_blocks<16>(value, pixels, bc2_block_rgba);
            break;
        case 0x33:
            decode_bc3(value, pixels);
            break;
        case 0x34:
            decode_bc4(value, pixels);
            break;
        case 0x35:
            decode_bc5(value, pixels);
            break;
        default:
            throw std::runtime_error(
                "unsupported sampled GX2 texture format " +
                std::to_string(value.format));
        }
        apply_component_map(value.component_map, pixels);
        if (value.image == 0x1EB65000 &&
            NWII_CACHED_GETENV("NWIIU_SHADER_DUMP") != nullptr &&
            dumped_.insert("splash-texture").second) {
            std::ofstream out(
                std::filesystem::path(NWII_CACHED_GETENV("NWIIU_SHADER_DUMP")) /
                    "splash.ppm",
                std::ios::binary);
            out << "P6\n" << value.width << ' ' << value.height << "\n255\n";
            for (size_t i = 0; i < pixels.size(); i += 4) {
                out.write(reinterpret_cast<const char*>(pixels.data() + i), 3);
            }
        }
        if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr) {
            uint64_t sum_rgb = 0;
            uint64_t sum_a = 0;
            for (size_t i = 0; i < pixels.size(); i += 4) {
                sum_rgb += pixels[i] + pixels[i + 1] + pixels[i + 2];
                sum_a += pixels[i + 3];
            }
            const size_t count = pixels.size() / 4;
            std::fprintf(stderr,
                         "TEXDECODE image=%08X %ux%u fmt=%08X comp=%08X "
                         "mean_rgb=%llu mean_a=%llu\n",
                         value.image, value.width, value.height, value.format,
                         value.component_map,
                         static_cast<unsigned long long>(
                             count ? sum_rgb / (3 * count) : 0),
                         static_cast<unsigned long long>(
                             count ? sum_a / count : 0));
        }
        SDL_Texture* texture = SDL_CreateTexture(
            renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC,
            static_cast<int>(value.width), static_cast<int>(value.height));
        if (texture == nullptr ||
            !SDL_UpdateTexture(texture, nullptr, pixels.data(),
                               static_cast<int>(value.width * 4)) ||
            !SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR) ||
            !SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND)) {
            SDL_DestroyTexture(texture);
            fail("SDL GX2 texture upload");
        }
        textures_.emplace(key, texture);
        if (snapshot_async()) {
            // this key is re-decoded after a GX2Invalidate, so the
            // guest must copy its image again (see async_record).
            std::lock_guard lock(async_mutex_);
            async_software_keys_.insert(key);
        }
        return texture;
    }

    void trace_shader(const Gx2State& state) {
        if (NWII_CACHED_GETENV("NWIIU_SHADER_TRACE") == nullptr ||
            state.vertex_shader_address == 0 ||
            state.pixel_shader_address == 0 ||
            state.fetch_shader_address == 0) {
            return;
        }
        const auto key = std::tuple{
            state.vertex_shader_address, state.pixel_shader_address,
            state.fetch_shader_address};
        if (shader_traces_.size() >= 256 || !shader_traces_.insert(key).second) {
            return;
        }
        const auto words = [this](uint32_t address, uint32_t count) {
            std::vector<uint32_t> values(count);
            for (uint32_t i = 0; i < count; ++i) {
                values[i] = mem_.read32(address + i * 4, 0);
            }
            return values;
        };
        const auto bytes = [this](uint32_t descriptor, uint32_t size_offset,
                                  uint32_t data_offset) {
            const uint32_t size =
                mem_.read32(descriptor + size_offset, 0);
            const uint32_t data =
                mem_.read32(descriptor + data_offset, 0);
            std::vector<uint8_t> values(size);
            mem_.read_bytes(data, values, 0);
            return values;
        };
        try {
            const auto vs_regs = words(state.vertex_shader_address, 0xD0 / 4);
            const auto ps_regs = words(state.pixel_shader_address, 0xA4 / 4);
            const auto vs =
                bytes(state.vertex_shader_address, 0xD0, 0xD4);
            const auto ps =
                bytes(state.pixel_shader_address, 0xA4, 0xA8);
            const auto fs =
                bytes(state.fetch_shader_address, 0x08, 0x0C);
            const auto translated = translate_latte(
                {vs_regs, vs, ps_regs, ps, fs});
            if (const char* dir = NWII_CACHED_GETENV("NWIIU_SHADER_DUMP");
                dir != nullptr) {
                std::filesystem::create_directories(dir);
                const auto stem =
                    std::filesystem::path(dir) /
                    ("translated_" +
                     std::to_string(state.vertex_shader_address) + "_" +
                     std::to_string(state.pixel_shader_address));
                if (dumped_.insert(stem.string()).second) {
                    std::ofstream(stem.string() + ".vert.glsl")
                        << translated.vertex_glsl;
                    std::ofstream(stem.string() + ".frag.glsl")
                        << translated.fragment_glsl;
                    std::ofstream uniforms(
                        stem.string() + ".uniforms.bin", std::ios::binary);
                    uniforms.write(
                        reinterpret_cast<const char*>(
                            state.vertex_uniform_registers.data()),
                        static_cast<std::streamsize>(
                            state.vertex_uniform_registers.size() *
                            sizeof(state.vertex_uniform_registers[0])));
                    std::ofstream pixel_uniforms(
                        stem.string() + ".pixel-uniforms.bin",
                        std::ios::binary);
                    pixel_uniforms.write(
                        reinterpret_cast<const char*>(
                            state.pixel_uniform_registers.data()),
                        static_cast<std::streamsize>(
                            state.pixel_uniform_registers.size() *
                            sizeof(state.pixel_uniform_registers[0])));
                }
            }
            std::fprintf(stderr,
                         "SHADER-OK vs=%08X ps=%08X fs=%08X inputs=%zu "
                         "samplers=%zu\n",
                         state.vertex_shader_address,
                         state.pixel_shader_address,
                         state.fetch_shader_address,
                         translated.vertex_inputs.size(),
                         translated.ps_sampler_slots.size());
            if (dumped_.insert("shader-ok-glsl").second) {
                std::fprintf(stderr, "VERTEX-GLSL\n%sFRAGMENT-GLSL\n%s",
                             translated.vertex_glsl.c_str(),
                             translated.fragment_glsl.c_str());
            }
        } catch (const std::exception& error) {
            std::fprintf(stderr, "SHADER-FAIL vs=%08X ps=%08X fs=%08X %s [vs_size=%X vs_ptr=%08X ps_size=%X ps_ptr=%08X fs_size=%X fs_ptr=%08X]\n",
                         state.vertex_shader_address,
                         state.pixel_shader_address,
                         state.fetch_shader_address, error.what(),
                         mem_.read32(state.vertex_shader_address + 0xD0, 0),
                         mem_.read32(state.vertex_shader_address + 0xD4, 0),
                         mem_.read32(state.pixel_shader_address + 0xA4, 0),
                         mem_.read32(state.pixel_shader_address + 0xA8, 0),
                         mem_.read32(state.fetch_shader_address + 8, 0),
                         mem_.read32(state.fetch_shader_address + 0xC, 0));
        }
    }

    Target& target(uint32_t descriptor) {
        const auto value = color_surface(descriptor);
        if (auto found = targets_.find(target_key(value));
            found != targets_.end()) {
            return found->second;
        }
        SDL_Texture* texture = SDL_CreateTexture(
            renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET,
            static_cast<int>(value.width), static_cast<int>(value.height));
        if (texture == nullptr ||
            !SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR) ||
            !SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND)) {
            SDL_DestroyTexture(texture);
            fail("SDL GX2 color target");
        }
        return targets_
            .emplace(target_key(value),
                     Target{texture, value.width, value.height})
            .first->second;
    }

    static void append_triangle(std::vector<int>& triangles, uint32_t a,
                                uint32_t b, uint32_t c) {
        triangles.push_back(static_cast<int>(a));
        triangles.push_back(static_cast<int>(b));
        triangles.push_back(static_cast<int>(c));
    }

    std::vector<uint32_t> draw_indices(const Gx2DrawState& draw) {
        std::vector<uint32_t> indices(draw.count);
        if (!draw.indexed) {
            for (uint32_t index = 0; index < draw.count; ++index) {
                indices[index] = index + draw.offset;
            }
            return indices;
        }
        const uint32_t size =
            draw.index_type == 0 || draw.index_type == 4 ? 2u : 4u;
        for (uint32_t index = 0; index < draw.count; ++index) {
            const uint32_t address = draw.indices + index * size;
            if (draw.index_type == 0) {
                indices[index] = mem_.read8(address, 0) |
                                 (mem_.read8(address + 1, 0) << 8);
            } else if (draw.index_type == 4) {
                indices[index] = mem_.read16(address, 0);
            } else if (draw.index_type == 1) {
                indices[index] = mem_.read8(address, 0) |
                                 (mem_.read8(address + 1, 0) << 8) |
                                 (mem_.read8(address + 2, 0) << 16) |
                                 (mem_.read8(address + 3, 0) << 24);
            } else {
                indices[index] = mem_.read32(address, 0);
            }
            indices[index] += draw.offset;
        }
        return indices;
    }

    static std::vector<int>
    triangle_indices(uint32_t mode, const std::vector<uint32_t>& source) {
        std::vector<int> triangles;
        if (mode == 4) {
            triangles.reserve(source.size());
            for (uint32_t index : source) {
                triangles.push_back(static_cast<int>(index));
            }
        } else if (mode == 6) {
            for (size_t i = 2; i < source.size(); ++i) {
                if ((i & 1u) == 0) {
                    append_triangle(triangles, source[i - 2], source[i - 1],
                                    source[i]);
                } else {
                    append_triangle(triangles, source[i - 1], source[i - 2],
                                    source[i]);
                }
            }
        } else if (mode == 0x13 || mode == 0x11) {
            // This GX2 rect path supplies four VertexID positions on the
            // native host; triangulate each four-vertex rectangle as a quad.
            for (size_t i = 0; i + 3 < source.size(); i += 4) {
                append_triangle(triangles, source[i], source[i + 1],
                                source[i + 2]);
                append_triangle(triangles, source[i], source[i + 2],
                                source[i + 3]);
            }
        } else if (mode == 5 || mode == 0x14) {
            // triangle fan / quad strip: same expansion as drawprep
            std::vector<uint32_t> expanded;
            drawprep::expand_triangles(mode, source, 0, expanded);
            for (const uint32_t index : expanded) {
                triangles.push_back(static_cast<int>(index));
            }
        } else if (drawprep::line_expandable(mode)) {
            // lines have no triangle form (the 2D software path draws none)
        } else {
            throw std::runtime_error("unsupported GX2 primitive mode " +
                                     std::to_string(mode));
        }
        return triangles;
    }

    static bool uses_constant_indexed_rect_shader(
        const LatteTranslation& translated) {
        return translated.vertex_inputs.empty() &&
               translated.vertex_glsl.find(
                   "R[0] = vec4(intBitsToFloat(gl_VertexIndex)") !=
                   std::string::npos &&
               translated.vertex_glsl.find(
                   "c[0 + int(AR.x)].x") != std::string::npos &&
               translated.vertex_glsl.find(
                   "c[4 + int(AR.x)].x") != std::string::npos;
    }

    static std::optional<std::vector<SplashGpu::RectQuad>>
    expand_constant_rects(const std::vector<uint32_t>& indices,
                          std::span<const uint32_t> uniforms) {
        if (uniforms.size() < 256 * 4 || indices.size() < 3) {
            return std::nullopt;
        }
        std::vector<SplashGpu::RectQuad> rects;
        rects.reserve(indices.size() / 3);
        const auto read_vector = [uniforms](uint32_t index) {
            std::array<uint32_t, 4> result{};
            std::copy_n(uniforms.begin() + index * 4, 4, result.begin());
            return result;
        };
        const auto generate = [](const auto& a, const auto& b,
                                 const auto& c, char variant) {
            std::array<uint32_t, 4> result{};
            for (size_t lane = 0; lane < result.size(); ++lane) {
                const float av = std::bit_cast<float>(a[lane]);
                const float bv = std::bit_cast<float>(b[lane]);
                const float cv = std::bit_cast<float>(c[lane]);
                float value{};
                if (variant == 'A') {
                    value = bv - (cv - av);
                } else if (variant == 'B') {
                    value = cv - (bv - av);
                } else {
                    value = cv + (bv - av);
                }
                result[lane] = std::bit_cast<uint32_t>(value);
            }
            return result;
        };
        for (size_t offset = 0; offset + 2 < indices.size(); offset += 3) {
            const auto i0 = indices[offset];
            const auto i1 = indices[offset + 1];
            const auto i2 = indices[offset + 2];
            if (std::max({i0, i1, i2}) >= 252) {
                return std::nullopt;
            }
            const std::array<uint32_t, 3> ids{i0, i1, i2};
            std::array<SplashGpu::RectVertex, 3> input{};
            for (size_t vertex = 0; vertex < input.size(); ++vertex) {
                input[vertex].position = read_vector(ids[vertex]);
                input[vertex].varying = read_vector(ids[vertex] + 4);
            }
            const auto distance_squared = [](const auto& a, const auto& b) {
                const float dx = std::bit_cast<float>(a.position[0]) -
                                 std::bit_cast<float>(b.position[0]);
                const float dy = std::bit_cast<float>(a.position[1]) -
                                 std::bit_cast<float>(b.position[1]);
                return dx * dx + dy * dy;
            };
            const float d01 = distance_squared(input[0], input[1]);
            const float d02 = distance_squared(input[0], input[2]);
            const float d12 = distance_squared(input[1], input[2]);

            SplashGpu::RectQuad rect{};
            if (d01 > d02 && d01 > d12) {
                rect = {input[2], input[1], input[0],
                        {generate(input[0].position, input[1].position,
                                  input[2].position, 'A'),
                         generate(input[0].varying, input[1].varying,
                                  input[2].varying, 'A')}};
            } else if (d02 > d01 && d02 > d12) {
                rect = {input[1], input[2], input[0],
                        {generate(input[0].position, input[1].position,
                                  input[2].position, 'B'),
                         generate(input[0].varying, input[1].varying,
                                  input[2].varying, 'B')}};
            } else {
                rect = {input[0], input[1], input[2],
                        {generate(input[0].position, input[1].position,
                                  input[2].position, 'C'),
                         generate(input[0].varying, input[1].varying,
                                  input[2].varying, 'C')}};
            }
            rects.push_back(rect);
        }
        return rects;
    }

    // NWIIU_RT_FORMATS=1: host format of a colour surface (RGBA8 when off,
    // for depth / block formats, and for formats we do not model).
    HostFormat host_format_of(const Surface& value) {
        if (!rt_formats_on_) {
            return HostFormat::rgba8;
        }
        const auto info = gx2_color_format_info(value.format);
        if (!info || info->block_compressed) {
            return HostFormat::rgba8;
        }
        if (!info->exact) {
            static std::set<uint32_t> logged;
            if (logged.insert(value.format).second) {
                std::fprintf(stderr,
                             "RT-FORMAT unknown GX2 format %X: RGBA8 fallback\n",
                             value.format);
            }
        }
        return info->host;
    }

    // MRT colour targets 1..7 (NWIIU_RT_FORMATS=1): created empty, rendered
    // by the GPU path only.
    SplashGpu::Texture& gpu_target_unseeded(uint32_t descriptor) {
        const auto value = color_surface(descriptor);
        const auto key = target_key(value);
        if (const auto found = gpu_targets_.find(key);
            found != gpu_targets_.end()) {
            return found->second;
        }
        return gpu_targets_
            .emplace(key, gpu_->create_target(value.width, value.height, {},
                                              host_format_of(value),
                                              rs(value.width, value.height)))
            .first->second;
    }

    SplashGpu::Texture& gpu_target(uint32_t descriptor,
                                 SDL_Texture* software_target) {
        const auto value = color_surface(descriptor);
        const auto key = target_key(value);
        if (const auto found = gpu_targets_.find(key);
            found != gpu_targets_.end()) {
            return found->second;
        }
        std::vector<uint8_t> pixels(static_cast<size_t>(value.width) *
                                    value.height * 4);
        if (!SDL_SetRenderTarget(renderer_, software_target)) {
            fail("SDL_SetRenderTarget");
        }
        SDL_Surface* snapshot = SDL_RenderReadPixels(renderer_, nullptr);
        if (snapshot == nullptr) {
            fail("SDL_RenderReadPixels");
        }
        SDL_Surface* rgba =
            SDL_ConvertSurface(snapshot, SDL_PIXELFORMAT_RGBA32);
        SDL_DestroySurface(snapshot);
        if (rgba == nullptr) {
            fail("SDL_ConvertSurface");
        }
        if (rgba->w != static_cast<int>(value.width) ||
            rgba->h != static_cast<int>(value.height)) {
            SDL_DestroySurface(rgba);
            throw std::runtime_error("SDL GPU seed dimensions");
        }
        for (uint32_t row = 0; row < value.height; ++row) {
            std::memcpy(pixels.data() + static_cast<size_t>(row) *
                                            value.width * 4,
                        static_cast<const uint8_t*>(rgba->pixels) +
                            static_cast<size_t>(row) * rgba->pitch,
                        static_cast<size_t>(value.width) * 4);
        }
        SDL_DestroySurface(rgba);
        return gpu_targets_
            .emplace(key, gpu_->create_target(value.width, value.height, pixels,
                                              host_format_of(value),
                                              rs(value.width, value.height)))
            .first->second;
    }

    // Native movie: the tag the H.264 HLE left at the start of a plane image,
    // if any (reads 8 bytes through mem_, so it works on the async snapshot).
    std::optional<native_movie::Tag> movie_tag(const Surface& value) {
        if (!native_movie::enabled() || !native_movie::store().active() ||
            value.image == 0) {
            return std::nullopt;
        }
        std::array<uint8_t, native_movie::kTagSize> bytes{};
        try {
            mem_.read_bytes(value.image, bytes, 0);
        } catch (const std::exception&) {
            return std::nullopt;
        }
        const auto tag = native_movie::decode_tag(bytes);
        if (tag.has_value()) {
            movie_tag_seen_ = true;
        }
        return tag;
    }

    // Substitute tier: texture bytes from the host frame named by the tag.
    // Returns true when `pixels` was produced (or the frame is gone: then
    // `pixels` is left empty and the caller keeps its previous upload).
    void trace_movie_upload(const Surface& value, const native_movie::Tag& tag) {
        if (tag.plane != 0 ||
            NWII_CACHED_GETENV("NWIIU_MOVIE_UPLOAD_TRACE") == nullptr) {
            return;
        }
        const auto frame = native_movie::store().find(tag.serial);
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        std::fprintf(stderr,
                     "MOVIE-UPLOAD wall_ms=%llu swap=%llu image=%08X "
                     "serial=%u pts_ms=%.3f available=%u\n",
                     static_cast<unsigned long long>(now),
                     static_cast<unsigned long long>(swap_count_), value.image,
                     tag.serial, frame ? frame->timestamp : -1.0, frame ? 1u : 0u);
    }

    bool movie_pixels(const Surface& value, std::vector<uint8_t>& pixels) {
        const auto tag = movie_tag(value);
        if (!tag.has_value()) {
            return false;
        }
        const uint32_t format = value.format & 0x3Fu;
        if (format != (tag->plane == 0 ? 0x01u : 0x07u)) {
            return false;
        }
        const auto frame = native_movie::store().find(tag->serial);
        if (frame == nullptr) {
            flightrec::rec(flightrec::EvMovie, tag->serial, 5, swap_count_);
            pixels.clear();
            return true;
        }
        const uint32_t width = tag->plane == 0 ? frame->width : frame->width / 2;
        const uint32_t height =
            tag->plane == 0 ? frame->height : frame->height / 2;
        if (value.width != width || value.height != height) {
            return false;
        }
        native_movie::expand_plane(tag->plane == 0 ? frame->luma()
                                                   : frame->chroma(),
                                   frame->pitch, width, height,
                                   tag->plane == 0 ? 1 : 2, pixels);
        native_movie::store().note_identified(tag->serial);
        flightrec::rec(flightrec::EvMovie, tag->serial, 3, swap_count_);
        apply_component_map(value.component_map, pixels);
        return true;
    }

    // pmsblock NWIIU_TEX_RAW_DUMP=<image hex>[,<hex>..]: once per image, write
    // the guest bytes (<= 1 MiB), our decoded RGBA8 (before the component map)
    // and the surface fields + block offsets (legacy and addrlib tiling) to
    // NWIIU_TEX_RAW_DUMP_DIR (default "."). Diagnostic only.
    static bool tex_raw_listed(const char* list, uint32_t image) {
        for (const char* p = list; *p;) {
            const char* e = std::strchr(p, ',');
            const size_t n = e ? size_t(e - p) : std::strlen(p);
            if (std::strtoul(std::string(p, n).c_str(), nullptr, 16) == image) return true;
            p += n + (e ? 1 : 0);
        }
        return false;
    }
    void tex_raw_dump(const Surface& value, const std::vector<uint8_t>& pixels) {
        const char* list = NWII_CACHED_GETENV("NWIIU_TEX_RAW_DUMP");
        if (list == nullptr) return;
        char want[16];
        std::snprintf(want, sizeof(want), "%X", value.image);
        const bool hit = tex_raw_listed(list, value.image);
        static std::set<uint32_t> done;
        if (!hit || !done.insert(value.image).second) return;
        const char* d = NWII_CACHED_GETENV("NWIIU_TEX_RAW_DUMP_DIR");
        const std::filesystem::path dir = d ? d : ".";
        std::filesystem::create_directories(dir);
        const std::string base = (dir / ("texraw_" + std::string(want))).string();
        std::vector<uint8_t> raw(std::min<uint32_t>(value.image_size, 1u << 20));
        mem_.read_bytes(value.image, raw, 0);
        std::ofstream(base + ".bin", std::ios::binary)
            .write(reinterpret_cast<const char*>(raw.data()), static_cast<std::streamsize>(raw.size()));
        std::ofstream(base + ".rgba", std::ios::binary)
            .write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
        std::ofstream txt(base + ".txt");
        txt << std::hex << "image=" << value.image << " size=" << value.image_size
            << " fmt=" << value.format << std::dec << " w=" << value.width << " h=" << value.height
            << " mode=" << value.mode << " swizzle=" << std::hex
            << value.swizzle << std::dec << " pitch=" << value.pitch << " comp=" << std::hex
            << value.component_map << std::dec << " legacy=" << latte::tile_legacy() << "\n";
        const uint32_t hw = value.format & 0x3Fu;
        const bool bc = hw >= 0x31 && hw <= 0x35;
        const uint32_t bpe = !bc ? 4u : (hw == 0x31 || hw == 0x34) ? 8u : 16u;
        const uint32_t bw = bc ? (value.width + 3) / 4 : value.width;
        const uint32_t bh = bc ? (value.height + 3) / 4 : value.height;
        for (uint32_t by = 0; by < std::min(bh, 64u); ++by) {
            for (uint32_t bx = 0; bx < std::min(bw, 16u); ++bx) {
                txt << "blk " << bx << "," << by << " off=" << tiled_offset(bx, by, value.pitch, value.mode, value.swizzle, bpe)
                    << " legacy=" << latte::legacy_renderer_offset(bx, by, value.pitch, value.mode, value.swizzle, bpe)
                    << " addrlib=" << latte::tiled_offset(bx, by, value.pitch, value.mode, value.swizzle, bpe) << "\n";
            }
        }
        std::fprintf(stderr, "TEX-RAW-DUMP image=%08X %ux%u fmt=%X mode=%u pitch=%u size=%u -> %s.*\n",
                     value.image, value.width, value.height, value.format, value.mode, value.pitch,
                     value.image_size, base.c_str());
    }

    // csplazapre NWIIU_TEX_PRELOAD (runtime/tex_preload.h).
    struct TexPreloadJob {
        TextureKey key;
        Surface value;
        uint32_t descriptor{};
        uint64_t sig{};
        bool ok{};
        std::vector<uint8_t> pixels;
        uint64_t hash{};       // texpre-fix: full hash of the raw snapshot
        uint64_t raw_bytes{};  // snapshot size (queued-bytes accounting)
        uint32_t mips{};       // descriptor mip count at scan time
    };
    struct TexPreloadAdopted {
        uint64_t bytes{};
        uint64_t hash{};
        uint64_t swap{};  // push18: swap_count_ at adoption (age-out)
    };
    // Worker thread: decode `value` from a snapshot of its image bytes.
    bool decode_snapshot(const Surface& value, const std::vector<uint8_t>& raw,
                         std::vector<uint8_t>& pixels) const {
        pixels.assign(static_cast<size_t>(value.width) * value.height * 4, 0);
        struct Use {
            Use(uint32_t base, uint32_t size, const uint8_t* data) {
                decode_src() = {base, size, data, 0, 0xFFFFFFFFu};
            }
            ~Use() { decode_src() = {}; }
        } use(value.image, static_cast<uint32_t>(raw.size()), raw.data());
        try {
            decode_format(value, pixels);
        } catch (const std::exception&) {
            return false;
        }
        apply_component_map(comp_replicate_on()
                                ? comp_map_replicate(value.format & 0x3Fu,
                                                     value.component_map,
                                                     comp_replicate_mask())
                                : value.component_map,
                            pixels, snorm_bc5(value) ? 127 : 255);
        return true;
    }
    // Draw path, texture not in the cache: was it announced by an init?
    // hitches: journal next to the pipeline journal unless a list is named.
    texpreload::UseList& tex_preload_list() {
        static texpreload::UseList list{[] {
            std::string dir;
            if (auto* cache = shcache::ShaderCache::instance(); cache != nullptr) {
                dir = cache->disk().dir().string();
            }
            return texpreload::choose_list(NWII_CACHED_GETENV("NWIIU_TEX_PRELOAD_LIST"), dir);
        }()};
        static const bool logged = [] {
            const auto& l = list;
            std::fprintf(stderr, "TEX-PRELOAD-LIST mode=%s keys=%zu stale_dropped=%d path=%s\n",
                         l.mode() == texpreload::ListMode::journal ? "journal"
                         : l.mode() == texpreload::ListMode::all  ? "all"
                                                                   : "none",
                         l.size(), l.stale_dropped() ? 1 : 0, l.path().c_str());
            return true;
        }();
        static_cast<void>(logged);
        return list;
    }
    uint64_t tex_content_key(const Surface& v, uint64_t sig) const {
        return texpreload::content_key(sig, v.width, v.height, v.format, v.image_size, v.mode,
                                       v.swizzle, v.pitch, v.component_map);
    }
    static uint64_t tex_shape_key(const Surface& v) {
        return texpreload::shape_key(v.width, v.height, v.format, v.image_size, v.mode, v.swizzle,
                                     v.pitch, v.component_map);
    }
    void tex_preload_first_use(const TextureKey& key, const Surface& value) {
        if (tex_preload_list().enabled() && !snapshot_async()) {
            tex_preload_list().add(tex_content_key(value, content_signature(mem_, value)),
                                   tex_shape_key(value));
        }
        if (const auto it = tex_preload_seen_.find(key); it != tex_preload_seen_.end()) {
            ++tex_preload_stats_.miss_announced;
            ++tex_preload_stats_.lead[texpreload::lead_bucket(swap_count_ - it->second)];
            tex_preload_seen_.erase(it);
        } else {
            ++tex_preload_stats_.miss_unknown;
        }
    }
    void tex_preload_swap() {
        const int mode = texpreload::mode();
        // texpre-fix: the per-swap budget starts before the journal append, so
        // that append counts in scan_ms and eats into the budget.
        const auto t_scan0 = std::chrono::steady_clock::now();
        texpreload::TimeBudget swap_budget(texpreload::budget_ns(), texpreload::steady_ns);
        texpreload::TimeBudget scan_budget(texpreload::budget_ns() / 2, texpreload::steady_ns);
        tex_preload_list().flush();  // hitches: last frame's new first uses, one append
        // plazacombo: the live render thread (NWIIU_RENDER_THREAD) owns the
        // texture cache and reads guest memory like sync mode, so only the
        // snapshot ring (NWIIU_ASYNC_RENDER) skips the preload.
        if (snapshot_async() || gpu_ == nullptr) return;
        // texpre: per-swap time budget; the scan gets half, the checks + uploads the rest
        const uint64_t queue_cap = texpreload::queue_cap_bytes(texpreload::budget_bytes());
        const uint64_t unused_cap = texpreload::unused_cap_bytes(texpreload::budget_bytes());
        // bytes held: raw snapshots in flight + decoded results waiting
        uint64_t held = tex_preload_queued_raw_;
        for (const auto& j : tex_preload_ready_) held += j.pixels.size();
        const std::vector<uint32_t> announced = texpreload::feed().drain();
        const auto scan_one = [&](uint32_t d) {
            ++tex_preload_stats_.inits;
            texpreload::SurfaceDesc sd;
            Surface value;
            uint32_t mips = 0;
            try {
                value = surface(d);  // GX2Surface: imageSize 0x20, image 0x24
                sd = {mem_.read32(d + 0x00, 0), value.width, value.height,
                      mem_.read32(d + 0x0C, 0), mem_.read32(d + 0x18, 0), mem_.read32(d + 0x1C, 0),
                      value.format, value.image, value.image_size};
                mips = mem_.read32(d + 0x10, 0);
            } catch (const std::exception&) {
                ++tex_preload_stats_.ineligible;
                return;
            }
            if (!texpreload::eligible(sd) ||
                (texpreload::is_bc(value.format) && tex_bc_native_mode() != 0)) {
                if (++tex_preload_stats_.ineligible <= 12 && mode == 2) {
                    std::fprintf(stderr,
                                 "TEX-PRELOAD-SKIP tex=%08X dim=%u %ux%u depth=%u aa=%u use=%X "
                                 "fmt=%X image=%08X size=%u\n",
                                 d, sd.dim, sd.width, sd.height, sd.depth, sd.aa, sd.use,
                                 sd.format, sd.image, sd.image_size);
                }
                return;
            }
            const auto key = texture_key(value);
            if (gpu_textures_.count(key) != 0 || tex_preload_seen_.count(key) != 0) {
                ++tex_preload_stats_.known;
                return;
            }
            if (mode == 2) {  // trace: remember the announcement only
                tex_preload_seen_.emplace(key, swap_count_);
                return;
            }
            if (movie_tag(value)) {
                ++tex_preload_stats_.ineligible;
                return;
            }
            if (tex_preload_list().mode() == texpreload::ListMode::none) {
                ++tex_preload_stats_.unlisted;  // no list: nothing to preload
                return;
            }
            uint64_t sig = 0;
            uint64_t unlisted_id = 0;
            std::vector<uint8_t> raw;
            try {
                // texpre: no content signature (a guest-memory read) for a
                // texture that cannot be listed (shape) or failed lately.
                if (texpreload::prefilter_on() && tex_preload_list().mode() == texpreload::ListMode::journal) {
                    const uint64_t shape = tex_shape_key(value);
                    unlisted_id = texpreload::UnlistedCache::id(value.image, shape);
                    if (!tex_preload_list().shape_may_match(shape) ||
                        tex_preload_unlisted_.recent(unlisted_id, swap_count_)) {
                        ++tex_preload_stats_.prefiltered;
                        return;
                    }
                }
                sig = content_signature(mem_, value);
                if (!tex_preload_list().preload(tex_content_key(value, sig))) {
                    ++tex_preload_stats_.unlisted;
                    if (unlisted_id != 0) tex_preload_unlisted_.note(unlisted_id, swap_count_);
                    return;
                }
                // texpre-fix: memory caps. Past a cap the texture simply keeps
                // the first-use decode (it is not marked as announced).
                if (!texpreload::within_cap(held, texpreload::job_cost(value.image_size, value.width, value.height), queue_cap) ||
                    tex_preload_adopted_bytes_ > unused_cap) {
                    ++tex_preload_stats_.capped;
                    return;
                }
                raw.resize(value.image_size);
                mem_.read_bytes(value.image, raw, 0);
            } catch (const std::exception&) {
                ++tex_preload_stats_.ineligible;
                return;
            }
            tex_preload_seen_.emplace(key, swap_count_);
            ++tex_preload_stats_.queued;
            const uint64_t cost = texpreload::job_cost(raw.size(), value.width, value.height);
            held += cost;
            tex_preload_queued_raw_ += cost;
            if (!tex_preload_pool_) {
                tex_preload_pool_ = std::make_unique<texpreload::Pool<TexPreloadJob>>(
                    texpreload::parse_threads(NWII_CACHED_GETENV("NWIIU_TEX_PRELOAD_THREADS")));
            }
            tex_preload_pool_->submit(
                [this, key, value, d, sig, mips, cost, raw = std::move(raw)]() {
                    TexPreloadJob job{key, value, d, sig, false, {}};
                    job.mips = mips;
                    job.raw_bytes = cost;
                    job.hash = texpreload::full_hash(raw.data(), raw.size());
                    job.ok = decode_snapshot(value, raw, job.pixels);
                    return job;
                });
        };
        const auto scanned = texpreload::scan_budgeted(
            announced, scan_budget, scan_one,
            [](const uint32_t* first, const uint32_t* last) {
                texpreload::feed().requeue_front(first, last);
            });
        if (scanned.deferred) ++tex_preload_stats_.deferred_scans;
        const auto t_scan1 = std::chrono::steady_clock::now();
        if (tex_preload_pool_) {
            for (auto& job : tex_preload_pool_->take_ready()) {
                tex_preload_queued_raw_ -= std::min(tex_preload_queued_raw_, job.raw_bytes);
                tex_preload_ready_.push_back(std::move(job));
            }
        }
        const auto tally = texpreload::adopt_budgeted(
            tex_preload_ready_, texpreload::budget_bytes(), swap_budget,
            [](const TexPreloadJob& j) { return static_cast<uint64_t>(j.pixels.size()); },
            // late: the draw won (key no longer announced) or the cache has it
            [&](const TexPreloadJob& j) {
                if (tex_preload_seen_.count(j.key) == 0) return true;
                if (gpu_textures_.count(j.key) != 0) {
                    tex_preload_seen_.erase(j.key);
                    return true;
                }
                return false;
            },
            [&](const TexPreloadJob& job) {
                tex_preload_seen_.erase(job.key);
                if (!job.ok) return texpreload::Verdict::failed;
                try {
                    if (texture_key(surface(job.descriptor)) != job.key) {
                        return texpreload::Verdict::moved;
                    }
                    if (content_signature(mem_, job.value) != job.sig) {
                        return texpreload::Verdict::stale;
                    }
                    if (mem_.read32(job.descriptor + 0x10, 0) != job.mips) {
                        return texpreload::Verdict::mips;
                    }
                } catch (const std::exception&) {
                    return texpreload::Verdict::moved;
                }
                return texpreload::Verdict::adopt;
            },
            [&](const TexPreloadJob& job) {
                create_static_texture(job.key, job.value, job.descriptor, job.pixels);
                tex_preload_adopted_[job.key] = {job.pixels.size(), job.hash, swap_count_};
                tex_preload_adopted_bytes_ += job.pixels.size();
            });
        tex_preload_stats_.late += tally.late;
        tex_preload_stats_.failed += tally.failed;
        tex_preload_stats_.moved += tally.moved;
        tex_preload_stats_.stale += tally.stale;
        tex_preload_stats_.mips += tally.mips;
        tex_preload_stats_.adopted += tally.adopted;
        tex_preload_stats_.adopted_bytes += tally.adopted_bytes;
        tex_preload_sweep();
        if (tally.deferred) ++tex_preload_stats_.deferred_adopts;
        {
            // texpre: what the swap-time work costs (scan = journal append + announcements, adopt = checks + uploads)
            const auto t_end = std::chrono::steady_clock::now();
            const uint64_t scan = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(t_scan1 - t_scan0).count());
            const uint64_t adopt = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(t_end - t_scan1).count());
            tex_preload_stats_.ns_scan += scan;
            tex_preload_stats_.ns_adopt += adopt;
            if (scan + adopt > 500000) {
                ++tex_preload_stats_.slow_swaps;
                if (mode == 1 && NWII_CACHED_GETENV("NWIIU_TEX_PRELOAD_SLOWLOG") != nullptr) {
                    std::fprintf(stderr, "TEX-PRELOAD-SLOW swap=%llu scan_ms=%.2f adopt_ms=%.2f adopted=%llu\n",
                                 static_cast<unsigned long long>(swap_count_), scan / 1e6, adopt / 1e6,
                                 static_cast<unsigned long long>(tally.adopted));
                }
            }
        }
        // the timing fields change every swap: print only when a count moved
        if (swap_count_ % 60 == 0 && !tex_preload_stats_.same_counts(tex_preload_logged_)) {
            tex_preload_logged_ = tex_preload_stats_;
            std::fprintf(stderr, "%s\n",
                         tex_preload_stats_
                             .line(swap_count_, tex_preload_pool_ ? tex_preload_pool_->pending() : 0,
                                   tex_preload_adopted_.size(), tex_preload_list().size(),
                                   tex_preload_list().failed_flushes())
                             .c_str());
        }
    }

    // First draw of an adopted texture: is the guest memory still what the
    // preload decoded? The content signature samples <= 4096 words, so compare
    // a full hash of the live bytes with the hash of the snapshot. On a
    // mismatch the adopted texture is dropped and the caller decodes the
    // normal way. Returns true when the adopted texture may be used.
    // Frees an adopted texture exactly like the stale path (never just forgets
    // it: a kept GPU texture would skip the first-draw full-hash check).
    void tex_preload_release(const TextureKey& key) {
        if (const auto found = gpu_textures_.find(key); found != gpu_textures_.end()) {
            gpu_->release(found->second);
            gpu_textures_.erase(found);
        }
        guest_mips_.erase(key);
        gpu_texture_sigs_.erase(key);
    }
    void tex_preload_sweep() {
        if (tex_preload_adopted_.empty() || swap_count_ % texpreload::kAdoptedSweepEvery != 0) return;
        static const uint64_t max_age = texpreload::parse_adopted_age(NWII_CACHED_GETENV("NWIIU_TEX_PRELOAD_AGE"));
        tex_preload_stats_.aged += texpreload::age_out_adopted(
            tex_preload_adopted_, swap_count_, max_age,
            [this](const TextureKey& k, const TexPreloadAdopted& a) {
                tex_preload_release(k);
                tex_preload_adopted_bytes_ -= std::min(tex_preload_adopted_bytes_, a.bytes);
            });
    }
    bool tex_preload_verify(const TextureKey& key, const Surface& value, const TexPreloadAdopted& adopted) {
        std::vector<uint8_t>& live = tex_preload_verify_buf_;
        try {
            live.resize(value.image_size);
            mem_.read_bytes(value.image, live, 0);
        } catch (const std::exception&) {
            return true;  // unreadable: nothing better to compare
        }
        if (texpreload::full_hash(live.data(), live.size()) == adopted.hash) return true;
        ++tex_preload_stats_.stale_full;
        tex_preload_release(key);
        return false;
    }

    // The CPU decode of one sampled surface into RGBA8 (level 0), by format.
    // Reads only through src8 (+ members fixed at start): with decode_src()
    // set to a snapshot it is safe on any thread (csplazapre).
    void decode_format(const Surface& value, std::vector<uint8_t>& pixels) const {
        switch (value.format & 0x3Fu) {
        case 0x01: decode_r8(value, pixels); break;
        case 0x07: decode_rg8(value, pixels); break;
        case 0x02: decode_r4g4(value, pixels); break;
        case 0x08: decode_r5g6b5(value, pixels); break;
        case 0x05:
            if (!tex_r16_on_ || (value.format & ~0x3Fu) != 0) {
                throw std::runtime_error("unsupported sampled GX2 texture format " + std::to_string(value.format));
            }
            decode_r16(value, pixels);
            break;
        case 0x19:
        case 0x1A: decode_rgba8(value, pixels); break;
        case 0x0E: decode_r32_float(value, pixels); break;
        case 0x11: decode_r24_unorm_x8(value, pixels); break;
        case 0x10: decode_r16g16_float(value, pixels); break;
        case 0x16: decode_r11g11b10_float(value, pixels); break;
        case 0x31: decode_bc_blocks<8>(value, pixels, bc1_block_rgba); break;
        case 0x32: decode_bc_blocks<16>(value, pixels, bc2_block_rgba); break;
        case 0x33: decode_bc3(value, pixels); break;
        case 0x34: decode_bc4(value, pixels); break;
        case 0x35: decode_bc5(value, pixels); break;
        default:
            throw std::runtime_error(
                "unsupported sampled GX2 texture format " +
                std::to_string(value.format));
        }
    }

    std::vector<uint8_t> decoded_pixels(const Surface& value) {
        framecost::Scope dec_cost(framecost::TexDecode);
        std::vector<uint8_t> pixels(
            static_cast<size_t>(value.width) * value.height * 4);
        if (movie_pixels(value, pixels)) {
            return pixels;
        }
        const auto decode = [&] { decode_format(value, pixels); };
        const uint32_t hw_format = value.format & 0x3Fu;
        const bool bc = hw_format >= 0x31 && hw_format <= 0x35;
        if (tex_fast_decode_on() &&
            (bc || hw_format == 0x1A || hw_format == 0x19 || hw_format == 0x01) &&
            value.image_size != 0 && value.image_size <= (64u << 20)) {
            std::vector<uint8_t> bulk(value.image_size);
            mem_.read_bytes(value.image, bulk, 0);
            struct Use {
                Use(uint32_t base, uint32_t size, const uint8_t* data, uint32_t lo, uint32_t hi) {
                    decode_src() = {base, size, data, lo, hi};
                }
                ~Use() { decode_src() = {}; }
            };
            const uint32_t bands = bc ? bcn_decode_bands(value.width, value.height) : 1u;
            if (bands <= 1) {
                Use use(value.image, value.image_size, bulk.data(), 0, 0xFFFFFFFFu);
                decode();
            } else {
                std::vector<std::thread> workers;
                std::vector<std::exception_ptr> errors(bands);
                for (uint32_t t = 1; t < bands; ++t) {
                    workers.emplace_back([&, t] {
                        const auto [lo, hi] = bcn_band(t, bands, value.height);
                        Use use(value.image, value.image_size, bulk.data(), lo, hi);
                        try {
                            decode();
                        } catch (...) {
                            errors[t] = std::current_exception();
                        }
                    });
                }
                {
                    const auto [lo, hi] = bcn_band(0, bands, value.height);
                    Use use(value.image, value.image_size, bulk.data(), lo, hi);
                    try {
                        decode();
                    } catch (...) {
                        errors[0] = std::current_exception();
                    }
                }
                for (auto& w : workers) w.join();
                for (const auto& e : errors)
                    if (e) std::rethrow_exception(e);
            }
            // NWIIU_TEX_FAST_DECODE_VERIFY=1: decode again on the slow path
            // (per-byte guest reads, one thread) and count differing bytes.
            if (NWII_CACHED_GETENV("NWIIU_TEX_FAST_DECODE_VERIFY") != nullptr) {
                std::vector<uint8_t> fast = pixels;
                std::fill(pixels.begin(), pixels.end(), uint8_t{0});
                decode();
                const uint64_t diff = count_byte_diffs(fast, pixels);
                static uint64_t checked = 0, bad = 0, bytes = 0;
                ++checked;
                bad += diff != 0;
                bytes += diff;
                if (diff != 0 || (checked & (checked - 1)) == 0) {
                    std::fprintf(stderr,
                                 "TEX-FAST-VERIFY checked=%llu mismatched=%llu bytes=%llu "
                                 "last fmt=0x%x %ux%u bands=%u diff=%llu\n",
                                 static_cast<unsigned long long>(checked),
                                 static_cast<unsigned long long>(bad),
                                 static_cast<unsigned long long>(bytes),
                                 value.format, value.width, value.height, bands,
                                 static_cast<unsigned long long>(diff));
                }
            }
        } else {
            decode();
        }
        tex_raw_dump(value, pixels);
        apply_component_map(comp_replicate_on()
                                ? comp_map_replicate(value.format & 0x3Fu,
                                                     value.component_map,
                                                     comp_replicate_mask())
                                : value.component_map,
                            pixels, snorm_bc5(value) ? 127 : 255);
        return pixels;
    }

    // tphd-perf NWIIU_RT_SNAPSHOT_GPU=1: the legacy CPU snapshot (download
    // with a wait for GPU idle, then upload) of `source` into the snapshot
    // texture of `key`, done as a GPU copy recorded at the same point of the
    // command stream when that is byte-identical (rt_snapshot_gpu_exact).
    // nullopt = take the CPU path (also under NWIIU_GPU_SOURCE_TRACE, which
    // prints downloaded pixels).
    std::optional<SplashGpu::Texture> rt_snapshot_gpu(const TargetKey& key,
                                                    const SplashGpu::Texture& source) {
        if (!rt_snapshot_gpu_on_ ||
            NWII_CACHED_GETENV("NWIIU_GPU_SOURCE_TRACE") != nullptr) {
            return std::nullopt;
        }
        const RtSnapshotShape target{source.format == HostFormat::rgba8,
                                     source.width, source.height, source.scale,
                                     source.levels};
        auto snapshot = gpu_sample_copies_.find(key);
        std::optional<RtSnapshotShape> existing;
        if (snapshot != gpu_sample_copies_.end()) {
            const auto& t = snapshot->second;
            existing = RtSnapshotShape{t.format == HostFormat::rgba8, t.width,
                                       t.height, t.scale, t.levels};
        }
        if (!rt_snapshot_gpu_exact(true, target,
                                   existing ? &*existing : nullptr)) {
            if (++rt_snapshot_cpu_copies_ <= 4) {
                std::fprintf(stderr,
                             "RT-SNAPSHOT-GPU CPU snapshot kept: target %ux%u format=%u "
                             "scale=%u snapshot=%s (NWIIU_RT_SNAPSHOT_GPU=1)\n",
                             source.width, source.height,
                             static_cast<unsigned>(source.format), source.scale,
                             existing ? "other shape" : "none");
            }
            return std::nullopt;
        }
        if (snapshot == gpu_sample_copies_.end()) {
            snapshot = gpu_sample_copies_
                           .emplace(key, gpu_->create_texture(source.width,
                                                              source.height, {}))
                           .first;
        }
        gpu_->copy(source, snapshot->second, stream::CopyWhy::rt_snapshot);
        last_sample_src_ = TexSource::rt_gpucopy;
        if (++rt_snapshot_gpu_copies_ == 1) {
            std::fprintf(stderr, "RT-SNAPSHOT-GPU first GPU copy %ux%u (NWIIU_RT_SNAPSHOT_GPU=1)\n",
                         source.width, source.height);
        }
        return snapshot->second;
    }

    // Samples a live GPU render target without leaving the GPU
    // (NWIIU_RT_DIRECT_SAMPLE=1): the target itself is bound, or a GPU copy
    // of it when it is also the colour output of this draw. Returns a null
    // texture when the legacy CPU snapshot must be used.
    SplashGpu::Texture gpu_direct_target_sample(
        const TargetKey& sampled_key, const TargetKey& live_key,
        SplashGpu::Texture live, const TargetKey* output_key,
        const Surface& value) {
        const RtSamplePath sample_path =
            mrt_active_on_
                ? rt_sample_path(rt_direct_sample_, live_key,
                                 std::span<const Gx2RtKey>(sample_outputs_))
                : rt_sample_path(rt_direct_sample_, live_key, output_key);
        last_sample_src_ = sample_path == RtSamplePath::bind_target
                               ? TexSource::rt_bind
                           : sample_path == RtSamplePath::gpu_snapshot
                               ? TexSource::rt_gpucopy
                               : TexSource::rt_cpucopy;
        switch (sample_path) {
        case RtSamplePath::cpu_snapshot:
            flightrec::rec_verbose(flightrec::EvTexture, value.image,
                                   uint64_t{live.width} << 32 | live.height,
                                   value.format, 5);
            return {};
        case RtSamplePath::bind_target:
            flightrec::rec_verbose(flightrec::EvTexture, value.image,
                                   uint64_t{live.width} << 32 | live.height,
                                   value.format, 3);
            return live;
        case RtSamplePath::gpu_snapshot: break;
        }
        flightrec::rec_verbose(flightrec::EvTexture, value.image,
                               uint64_t{live.width} << 32 | live.height,
                               value.format, 4);
        auto snapshot = gpu_sample_copies_.find(sampled_key);
        if (snapshot != gpu_sample_copies_.end() &&
            (snapshot->second.width != live.width ||
             snapshot->second.height != live.height ||
             snapshot->second.scale != live.scale ||
             snapshot->second.format != live.format)) {
            gpu_->release(snapshot->second);
            gpu_sample_copies_.erase(snapshot);
            snapshot = gpu_sample_copies_.end();
        }
        if (snapshot == gpu_sample_copies_.end()) {
            snapshot = gpu_sample_copies_
                           .emplace(sampled_key,
                                    gpu_->create_texture(live.width,
                                                         live.height, {},
                                                         live.format, 1,
                                                         live.scale))
                           .first;
        }
        gpu_->copy(live, snapshot->second, stream::CopyWhy::rt_snapshot);
        return snapshot->second;
    }

    SplashGpu::Texture gpu_sampled_texture(
        uint32_t descriptor, const TargetKey* output_key = nullptr,
        uint32_t sampler_address = 0) {
        last_sample_src_ = TexSource::null_texture;
        if (descriptor == 0) {
            return {};
        }
        auto value = surface(descriptor);
        if (rt_mip_on_ && sampler_address != 0) {
            // wwhd6 NWIIU_RT_MIP: a sampler pinned to one LOD (or a view that
            // starts at a deeper mip) reads that level's own host target.
            const auto desc = decode_gx2_sampler(
                mem_.read32(sampler_address, 0),
                mem_.read32(sampler_address + 4, 0), 0);
            const uint32_t level = rt_mip_sample_level(
                mem_.read32(descriptor + 0x74, 0),
                mem_.read32(descriptor + 0x78, 0), desc.min_lod, desc.max_lod);
            if (level > 0) {
                const auto level_value = surface_level(descriptor, level);
                if (gpu_targets_.find(target_key(level_value)) !=
                    gpu_targets_.end()) {
                    value = level_value;
                }
            }
        }
        const auto target_key_value = target_key(value);
        // NWIIU_SURFACE_CACHE=1: the cache decides which GPU-resident
        // surface backs this sample (exact key, else same backing image);
        // the map walk below is the legacy equivalent.
        std::optional<TargetKey> cached_source;
        if (surface_cache_on_) {
            cached_source = surface_cache_.gpu_source(target_key_value);
            if (cached_source) {
                surface_cache_.touch(*cached_source).roles |= kRoleSampled;
            }
        }
        if (gpu_copy_on_) {
            if (const auto found = surface_cache_.gpu_source(target_key_value)) {
                flush_gpu_clear(*found);
            }
        }
        if (const auto target = gpu_targets_.find(target_key_value);
            target != gpu_targets_.end() &&
            (!surface_cache_on_ || cached_source == target_key_value)) {
            if (const auto direct = gpu_direct_target_sample(
                    target_key_value, target->first, target->second,
                    output_key, value);
                direct.handle != nullptr) {
                return direct;
            }
            // ponytail: CPU snapshot avoids render-target sampling hazards;
            // replace with a GPU copy when this path is performance-critical.
            if (const auto gpu = rt_snapshot_gpu(target_key_value, target->second)) {
                return *gpu;
            }
            last_sample_src_ = TexSource::rt_cpucopy;
            const auto pixels = gpu_->download(target->second);
            if (NWII_CACHED_GETENV("NWIIU_GPU_SOURCE_TRACE") != nullptr) {
                std::fprintf(stderr,
                             "GPU-SOURCE target image=%08X first=%u,%u,%u,%u\n",
                             value.image, pixels[0], pixels[1], pixels[2],
                             pixels[3]);
            }
            if (auto snapshot = gpu_sample_copies_.find(target_key_value);
                snapshot != gpu_sample_copies_.end()) {
                gpu_->upload(snapshot->second, pixels);
                return snapshot->second;
            }
            return gpu_sample_copies_
                .emplace(target_key_value,
                         gpu_->create_texture(value.width, value.height, pixels))
                .first->second;
        }
        // Only targets with this view's image address can share its backing
        // (rt_same_backing); walk that key range, not the whole map.
        std::optional<SplashGpu::Texture> aliased;
        for_each_same_backing(
            gpu_targets_, target_key_value,
            [&](const TargetKey& candidate_key, const SplashGpu::Texture& candidate) {
            if (surface_cache_on_ &&
                !(cached_source && *cached_source == candidate_key)) {
                return false;
            }
            aliased = [&]() -> SplashGpu::Texture {
                // A GX2 texture view can describe the same backing image with
                // reduced logical dimensions while preserving its full pitch and
                // allocation size. Sample the live GPU target instead of stale
                // guest memory, retaining the dimensions of the backing image.
                if (const auto direct = gpu_direct_target_sample(
                        target_key_value, candidate_key, candidate, output_key,
                        value);
                    direct.handle != nullptr) {
                    return direct;
                }
                if (const auto gpu = rt_snapshot_gpu(target_key_value, candidate)) {
                    return *gpu;
                }
                last_sample_src_ = TexSource::rt_cpucopy;
                const auto pixels = gpu_->download(candidate);
                if (auto snapshot = gpu_sample_copies_.find(target_key_value);
                    snapshot != gpu_sample_copies_.end()) {
                    gpu_->upload(snapshot->second, pixels);
                    return snapshot->second;
                }
                if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr) {
                    std::fprintf(stderr,
                                 "GPU-SOURCE-ALIAS image=%08X view=%ux%u backing=%ux%u\n",
                                 value.image, value.width, value.height,
                                 std::get<1>(candidate_key),
                                 std::get<2>(candidate_key));
                }
                return gpu_sample_copies_
                    .emplace(target_key_value,
                             gpu_->create_texture(std::get<1>(candidate_key),
                                                  std::get<2>(candidate_key),
                                                  pixels))
                    .first->second;
            }();
            return true;
        });
        if (aliased) return *aliased;
        if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr) {
            static uint32_t miss_logs = 0;
            if (miss_logs++ < 12) {
                std::fprintf(stderr,
                             "GPU-SOURCE-MISS image=%08X %ux%u size=%08X fmt=%08X pitch=%u mode=%u targets=",
                             value.image, value.width, value.height,
                             value.image_size, value.format, value.pitch,
                             value.mode);
                for (const auto& [key, target] : gpu_targets_) {
                    static_cast<void>(target);
                    if (std::get<0>(key) == value.image) {
                        std::fprintf(stderr, " %ux%u,size=%08X,fmt=%08X",
                                     std::get<1>(key), std::get<2>(key),
                                     std::get<4>(key), std::get<3>(key));
                    }
                }
                std::fputc('\n', stderr);
            }
        }
        if (latte_cube_enabled() && mem_.read32(descriptor, 0) == 3u &&
            mem_.read32(descriptor + 0x0C, 0) == 6u && value.image != 0) {
            // pmfix2: cube map = 6-layer array, static content, cached by key
            const auto key = texture_key(value);
            if (const auto found = gpu_cube_textures_.find(key);
                found != gpu_cube_textures_.end()) {
                last_sample_src_ = TexSource::static_upload;
                return found->second;
            }
            const uint32_t slice = value.image_size / 6u;
            std::vector<uint8_t> all;
            for (uint32_t face = 0; face < 6; ++face) {
                Surface s = value;
                s.image = value.image + face * slice;
                s.image_size = slice;
                // macro-tiled array slices rotate the bank/pipe swizzle by 2
                // per slice (fitted on the harbour cube maps, faces 0..5 =
                // 0,2,4,6,0,2)
                s.swizzle = gx2_array_slice_swizzle(value.swizzle, face);
                auto px = decoded_pixels(s);
                px.resize(static_cast<size_t>(value.width) * value.height * 4, 0);
                all.insert(all.end(), px.begin(), px.end());
            }
            const uint32_t guest_mips = mem_.read32(descriptor + 0x10, 0);
            if (NWII_CACHED_GETENV("NWIIU_VISUAL_TRACE") != nullptr) {
                uint64_t sum = 0;
                for (const uint8_t b : all) sum += b;
                std::fprintf(stderr, "CUBE tex image=%08X %ux%u fmt=%X slice=%u mips=%u mean=%.1f\n",
                             value.image, value.width, value.height, value.format,
                             slice, guest_mips,
                             all.empty() ? 0.0 : double(sum) / double(all.size()));
            }
            if (const char* d = NWII_CACHED_GETENV("NWIIU_TARGET_DUMP_DIR");
                d != nullptr && NWII_CACHED_GETENV("NWIIU_VISUAL_TRACE") != nullptr) {
                std::filesystem::create_directories(d);
                for (uint32_t face = 0; face < 6; ++face) {
                    const auto png = png_encode_rgba8(
                        all.data() + static_cast<size_t>(face) * value.width *
                                         value.height * 4,
                        value.width, value.height);
                    char name[96];
                    std::snprintf(name, sizeof(name), "cube_%08X_f%u.png",
                                  value.image, face);
                    std::ofstream out(std::filesystem::path(d) / name,
                                      std::ios::binary);
                    out.write(reinterpret_cast<const char*>(png.data()),
                              static_cast<std::streamsize>(png.size()));
                }
                std::vector<uint8_t> raw(value.image_size);
                mem_.read_bytes(value.image, raw, 0);
                char rname[96];
                std::snprintf(rname, sizeof(rname), "cube_%08X_%x_%x_%x.raw",
                              value.image, value.pitch, value.mode, value.swizzle);
                std::ofstream rout(std::filesystem::path(d) / rname,
                                   std::ios::binary);
                rout.write(reinterpret_cast<const char*>(raw.data()),
                           static_cast<std::streamsize>(raw.size()));
            }
            last_sample_src_ = TexSource::static_upload;
            return gpu_cube_textures_
                .emplace(key, gpu_->create_texture_array(
                                  value.width, value.height, 6, all,
                                  guest_mips > 1 ? guest_mips : 1u,
                                  cube_format(value)))
                .first->second;
        }
        if (const auto depth_array = gpu_depth_array(descriptor)) {
            // wwhd4 NWIIU_DEPTH_ARRAY: GPU-rendered depth slices as one array
            // (the mask made this slot a sampler2DArray: gpu_depth_array_slot)
            last_sample_src_ = TexSource::depth_gpu;
            return *depth_array;
        }
        if (static_array_texture(descriptor)) {
            // wwhd2 NWIIU_TEX_ARRAY: 2D array (dim 5) = every slice uploaded
            // into one array texture, static content, cached by key like the
            // cube maps (the PS samples it as sampler2DArray at (s, t, slice)).
            const auto key = texture_key(value);
            if (const auto found = gpu_cube_textures_.find(key);
                found != gpu_cube_textures_.end()) {
                last_sample_src_ = TexSource::static_upload;
                return found->second;
            }
            auto slices = gx2_array_slices(value.image, value.image_size,
                                           mem_.read32(descriptor + 0x0C, 0),
                                           value.swizzle);
            if (slices.empty()) {  // uneven size: one slice, as before
                slices.push_back({value.image, value.image_size, value.swizzle});
            }
            std::vector<uint8_t> all;
            for (const auto& slice : slices) {
                Surface s = value;
                s.image = slice.image;
                s.image_size = slice.size;
                s.swizzle = slice.swizzle;
                auto px = decoded_pixels(s);
                px.resize(static_cast<size_t>(value.width) * value.height * 4, 0);
                all.insert(all.end(), px.begin(), px.end());
            }
            const uint32_t guest_mips = mem_.read32(descriptor + 0x10, 0);
            if (NWII_CACHED_GETENV("NWIIU_VISUAL_TRACE") != nullptr) {
                std::fprintf(stderr, "TEX-ARRAY image=%08X %ux%u fmt=%X slices=%zu mips=%u\n",
                             value.image, value.width, value.height, value.format,
                             slices.size(), guest_mips);
            }
            last_sample_src_ = TexSource::static_upload;
            return gpu_cube_textures_
                .emplace(key, gpu_->create_texture_array(
                                  value.width, value.height,
                                  static_cast<uint32_t>(slices.size()), all,
                                  guest_mips > 1 ? guest_mips : 1u,
                                  cube_format(value)))
                .first->second;
        }
        if (const auto depth = gpu_sampled_depth(value)) {
            last_sample_src_ = TexSource::depth_gpu;
            return *depth;
        }
        last_sample_src_ = gx2_is_depth_format(value.format)
                               ? TexSource::depth_ram_fallback
                               : TexSource::static_upload;
        if (value.image == 0) {
            if (gpu_null_texture_.handle == nullptr) {
                static constexpr std::array<uint8_t, 4> transparent{};
                gpu_null_texture_ = gpu_->create_texture(1, 1, transparent);
            }
            last_sample_src_ = TexSource::null_texture;
            return gpu_null_texture_;
        }
        const auto key = texture_key(value);
        if (const auto found = gpu_textures_.find(key);
            found != gpu_textures_.end()) {
            bool use_cached = true;
            if (!tex_preload_adopted_.empty()) {
                if (const auto ad = tex_preload_adopted_.find(key); ad != tex_preload_adopted_.end()) {
                    const TexPreloadAdopted info = ad->second;
                    tex_preload_adopted_.erase(ad);
                    tex_preload_adopted_bytes_ -= std::min(tex_preload_adopted_bytes_, info.bytes);
                    if (tex_preload_verify(key, value, info)) {
                        ++tex_preload_stats_.hits;
                    } else {
                        use_cached = false;
                    }
                }
            }
            if (use_cached) {
                refresh_gpu_texture(key, value, found->second);
                if (NWII_CACHED_GETENV("NWIIU_GPU_SOURCE_TRACE") != nullptr) {
                    std::fprintf(stderr, "GPU-SOURCE cached image=%08X\n",
                                 value.image);
                }
                return found->second;
            }
            // else: the adopted texture was dropped (stale); decode below
        }
        framecost::Scope tex_cost(framecost::Texture);
        if (texpreload::mode() != 0) tex_preload_first_use(key, value);
        // cscemu NWIIU_TEX_BC_NATIVE: BCn as native GPU BC (detile only).
        if (tex_bc_native_mode() != 0 && !movie_tag(value)) {
            if (auto native = create_bc_native(key, value, descriptor)) {
                if (texture_revalidate_ && !snapshot_async()) {
                    validate_texture_signature(
                        gpu_texture_sigs_[key], swap_count_,
                        [&] { return content_signature(mem_, value); });
                }
                flightrec::rec(flightrec::EvTexture, value.image,
                               uint64_t{value.width} << 32 | value.height,
                               value.format, 1);
                return gpu_textures_.emplace(key, *native).first->second;
            }
        }
        auto pixels = decoded_pixels(value);
        if (pixels.empty()) {  // movie frame no longer in the store
            pixels.assign(static_cast<size_t>(value.width) * value.height * 4, 0);
        }
        if (const auto tag = movie_tag(value)) {
            movie_tex_serials_[key] = tag->serial;
            trace_movie_upload(value, *tag);
        }
        if (NWII_CACHED_GETENV("NWIIU_GPU_DEBUG_SAMPLE") != nullptr &&
            value.image == 0x1EB65000) {
            for (size_t offset = 0; offset < pixels.size(); offset += 4) {
                pixels[offset] = 255;
                pixels[offset + 1] = 0;
                pixels[offset + 2] = 0;
                pixels[offset + 3] = 255;
            }
        }
        if (NWII_CACHED_GETENV("NWIIU_GPU_SOURCE_TRACE") != nullptr) {
            std::fprintf(stderr,
                         "GPU-SOURCE static image=%08X first=%u,%u,%u,%u\n",
                         value.image, pixels[0], pixels[1], pixels[2],
                         pixels[3]);
        }
        // pmgrain NWIIU_TEX_DUMP_DIR=<dir>: write every decoded static texture
        // (level 0, RGBA8) as <dir>/tex_<image>_<w>x<h>_<fmt>.pam. Diagnostic.
        if (const char* dir = NWII_CACHED_GETENV("NWIIU_TEX_DUMP_DIR");
            dir != nullptr && pixels.size() >= size_t{value.width} * value.height * 4) {
            char path[512];
            std::snprintf(path, sizeof(path), "%s/tex_%08X_%ux%u_%X.pam", dir,
                          value.image, value.width, value.height, value.format);
            if (FILE* f = std::fopen(path, "wb")) {
                std::fprintf(f, "P7\nWIDTH %u\nHEIGHT %u\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n",
                             value.width, value.height);
                std::fwrite(pixels.data(), 1, size_t{value.width} * value.height * 4, f);
                std::fclose(f);
            }
        }
        return create_static_texture(key, value, descriptor, pixels);
    }

    // First-use creation of a static (CPU-decoded) sampled texture from its
    // level-0 RGBA8 pixels: signature record, mips, sRGB/snorm format,
    // upload. Shared by the draw path and NWIIU_TEX_PRELOAD adoption.
    SplashGpu::Texture& create_static_texture(const TextureKey& key, const Surface& value,
                                            uint32_t descriptor,
                                            const std::vector<uint8_t>& pixels) {
        if (texture_revalidate_ && !snapshot_async()) {
            validate_texture_signature(
                gpu_texture_sigs_[key], swap_count_,
                [&] { return content_signature(mem_, value); });
        }
        flightrec::rec(flightrec::EvTexture, value.image,
                       uint64_t{value.width} << 32 | value.height,
                       value.format, 1);
        // pmvisual: NWIIU_TEX_MIPS=1 builds a GPU mip chain for textures the
        // guest gave mips (only level 0 is decoded); NWIIU_TEX_SRGB=1 (needs
        // RT_FORMATS) uploads GX2 sRGB-typed (0x400) RGBA8 / BC1-3 data as an
        // sRGB texture so sampling linearises like the console.
        static const bool tex_mips =
            NWII_CACHED_GETENV("NWIIU_TEX_MIPS") != nullptr;
        static const bool tex_srgb =
            NWII_CACHED_GETENV("NWIIU_TEX_SRGB") != nullptr;
        const uint32_t guest_mips = mem_.read32(descriptor + 0x10, 0);
        HostFormat tex_format = HostFormat::rgba8;
        if (tex_srgb && rt_formats_on_ && (value.format & 0x400u) != 0) {
            const uint32_t hw = value.format & 0x3Fu;
            if (hw == 0x1A || hw == 0x31 || hw == 0x32 || hw == 0x33) {
                tex_format = HostFormat::rgba8_srgb;
            }
        }
        if (snorm_bc5(value)) {
            tex_format = HostFormat::rgba8_snorm;
        }
        if (tex_mips && guest_mips > 1 && tex_guest_mips_on() && !movie_tag(value)) {
            auto texture = gpu_->create_texture(value.width, value.height, {},
                                                tex_format, guest_mips);
            if (texture.levels > 1) {
                const auto g = guest_mips_of(descriptor, value, texture.levels);
                const auto levels = guest_mip_pixels(value, g);
                if (!levels.empty()) {
                    guest_mips_[key] = g;
                }
                gpu_->upload_levels(texture, pixels, levels);  // empty: generated
                if (NWII_CACHED_GETENV("NWIIU_TEX_MIPS_LOG") != nullptr) {
                    std::fprintf(stderr, "TEX-MIPS image=%08X %ux%u fmt=%X guest=%u host=%u guest_levels=%zu\n",
                                 value.image, value.width, value.height, value.format,
                                 guest_mips, texture.levels, levels.size());
                }
            } else {
                gpu_->upload(texture, pixels);
            }
            return gpu_textures_.emplace(key, texture).first->second;
        }
        auto& created = gpu_textures_
            .emplace(key, gpu_->create_texture(
                              value.width, value.height, pixels, tex_format,
                              tex_mips && guest_mips > 1 ? guest_mips : 1u))
            .first->second;
        if (NWII_CACHED_GETENV("NWIIU_TEX_MIPS_LOG") != nullptr) {
            std::fprintf(stderr, "TEX-MIPS image=%08X %ux%u fmt=%X guest=%u host=%u guest_levels=0\n",
                         value.image, value.width, value.height, value.format,
                         guest_mips, created.levels);
        }
        return created;
    }

    // Content signature of a guest-memory image (bounded read, one span).
    template <typename Memory>
    static uint64_t content_signature(const Memory& memory,
                                      const Surface& value,
                                      TextureSampleSignature* sample_cache = nullptr) {
        constexpr uint32_t kMaxBytes = 16u << 20;
        const uint32_t bytes = std::min<uint32_t>(
            value.image_size != 0 ? value.image_size
                                  : value.pitch * value.height,
            kMaxBytes);
        if (tex_sig_fast_sample()) {
            // pmspeed3: the signature samples <= 4096 words, so read just those
            // words in place instead of copying the whole texture.
            if constexpr (requires(const Memory& m) {
                              m.visit_bytes(uint32_t{0}, uint64_t{0},
                                            uint32_t{0},
                                            [](const uint8_t*, size_t) {});
                          }) {
                if (bytes != 0) {
                    // One pass collects the chunk pointers (no copy): a single
                    // contiguous chunk for a flat mapping, one per 4 KiB page
                    // (first one starts at the image) for paged memory.
                    thread_local std::vector<const uint8_t*> chunks;
                    chunks.clear();
                    const size_t lead = value.image & 0xFFFu;
                    bool ok = false;
                    try {
                        ok = memory.visit_bytes(
                            value.image, bytes, 0,
                            [&](const uint8_t* p, size_t) {
                                chunks.push_back(p);
                            });
                    } catch (const std::exception&) {
                        return 0;  // same as the copy path
                    }
                    if (ok && !chunks.empty()) {
                        if (sample_cache != nullptr && chunks.size() == 1)
                            return sample_cache->signature({chunks[0], bytes});
                        return texture_signature_chunks(bytes, lead, chunks);
                    }
                }
            }
        }
        thread_local std::vector<uint8_t> buffer;
        buffer.resize(bytes);
        try {
            memory.read_bytes(value.image, buffer, 0);
        } catch (const std::exception&) {
            return 0;  // unreadable: stable signature, never "changed"
        }
        return texture_signature(buffer);
    }

    // The guest may rewrite a sampled image in place (video planes) and
    // GX2Invalidate often has no usable range, so the cached upload is
    // validated against a content signature, once per swap per texture.
    // Async mode: the guest thread decides (it owns live memory) and lists
    // the changed keys in the command; the render thread only sees snapshots.
    // pmgrain NWIIU_TEX_GUEST_MIPS=1: decode the guest's authored mip levels
    // 1..n-1 (the console samples those; the generated chain is a box filter
    // of level 0 and keeps detail the game's own mips fade out). Empty when
    // any level cannot be laid out or decoded (caller keeps generated mips).
    // pmgrain NWIIU_TEX_GUEST_MIPS: where a static texture's own mip levels live
    struct GuestMips {
        uint32_t base1{};                      // level 1 address
        std::array<uint32_t, 13> offsets{};    // level n>=2 at base1 + offsets[n-1]
        uint32_t levels{};
    };
    static bool tex_guest_mips_on() {
        static const bool on = [] {
            const char* v = NWII_CACHED_GETENV("NWIIU_TEX_GUEST_MIPS");
            return v != nullptr && v[0] != '\0' && v[0] != '0';
        }();
        return on;
    }
    GuestMips guest_mips_of(uint32_t descriptor, const Surface& value,
                            uint32_t levels) const {
        GuestMips g;
        const uint32_t mip_ptr = mem_.read32(descriptor + 0x2C, 0);
        const uint32_t offset0 = mem_.read32(descriptor + 0x40, 0);
        g.base1 = mip_ptr != 0 ? mip_ptr
                               : value.image + (offset0 != 0 ? offset0 : value.image_size);
        for (uint32_t i = 1; i < 13; ++i) {
            g.offsets[i] = mem_.read32(descriptor + 0x40 + 4u * i, 0);
        }
        // 2D textures only (dim 1); arrays / 3D / cube keep generated mips
        g.levels = mem_.read32(descriptor + 0x00, 0) == 1 ? levels : 0u;
        return g;
    }
    std::vector<std::vector<uint8_t>> guest_mip_pixels(const Surface& value,
                                                       const GuestMips& g) {
        std::vector<std::vector<uint8_t>> out;
        if (g.levels <= 1) {
            return out;
        }
        try {
            for (uint32_t level = 1; level < g.levels && level < 14; ++level) {
                const auto lay = latte_mip_level_layout(value.mode, value.format,
                                                        value.width, value.height, level);
                if (!lay) {
                    return {};
                }
                Surface s = value;
                s.width = std::max<uint32_t>(1u, value.width >> level);
                s.height = std::max<uint32_t>(1u, value.height >> level);
                s.mode = lay->tile_mode;
                s.pitch = lay->pitch;
                s.image = g.base1 + (level == 1 ? 0u : g.offsets[level - 1]);
                s.image_size = lay->size;
                out.push_back(decoded_pixels(s));
                // pmsblock: with NWIIU_TEX_RAW_DUMP naming the base image, print
                // each authored level's first column (narrow ramps).
                if (const char* l = NWII_CACHED_GETENV("NWIIU_TEX_RAW_DUMP");
                    l != nullptr && tex_raw_listed(l, value.image)) {
                    std::string col;
                    const auto& px = out.back();
                    for (uint32_t y = 0; y < s.height && y < 32; ++y) {
                        char h[12];
                        const size_t o = static_cast<size_t>(y) * s.width * 4;
                        std::snprintf(h, sizeof(h), " %02x%02x%02x%02x", px[o], px[o + 1], px[o + 2], px[o + 3]);
                        col += h;
                    }
                    std::fprintf(stderr, "TEX-GUEST-MIP image=%08X level=%u %ux%u mode=%u at=%08X col0:%s\n",
                                 value.image, level, s.width, s.height, s.mode, s.image, col.c_str());
                }
            }
        } catch (const std::exception& error) {
            static int logged = 0;
            if (logged++ < 8) {
                std::fprintf(stderr, "TEX-GUEST-MIPS fallback image=%08X: %s\n",
                             value.image, error.what());
            }
            return {};
        }
        return out;
    }
    // cscemu NWIIU_TEX_BC_NATIVE (default off): sampled BC1/BC3/BC4/BC5
    // textures go to the GPU as native BC blocks, detiled on the CPU (Cemu:
    // LatteToMtl BC pixel formats + TextureDecoder_BC* block detile), instead
    // of a CPU decode to RGBA8 (4-8x the bytes). Only where the RGBA8 path's
    // component map is a no-op for that format (gx2_bcn.h bc_native_map_ok),
    // whole-block sizes, unorm (or sRGB like the RGBA8 path) and a supported
    // GPU format; anything else keeps the CPU decode. 1 = mipped textures get
    // the guest's own BC mip levels (Cemu, the console) instead of a GPU
    // generated chain; 2 = single-level textures only.
    static uint32_t tex_bc_native_mode() {
        static const uint32_t mode = [] {
            const char* v = NWII_CACHED_GETENV("NWIIU_TEX_BC_NATIVE");
            if (v == nullptr || v[1] != '\0') return 0u;
            return v[0] == '1' ? 1u : v[0] == '2' ? 2u : 0u;
        }();
        return mode;
    }
    struct BcNative {
        GuestMips mips;  // levels <= 1: single level
    };
    // Level 0 (+ guest mips 1..levels-1) as packed BC blocks.
    bool bc_native_levels(const Surface& value, const BcNative& bc, uint32_t levels,
                          std::vector<std::vector<uint8_t>>& out) {
        framecost::Scope dec_cost(framecost::TexDecode);
        const uint32_t bb = bc_native_block_bytes(value.format);
        if (bb == 0) return false;
        out.assign(std::max<uint32_t>(1u, levels), {});
        std::vector<uint8_t> bulk;
        const auto level = [&](const Surface& s, std::vector<uint8_t>& dst) {
            if (s.image_size == 0 || s.image_size > (64u << 20)) return false;
            bulk.resize(s.image_size);
            mem_.read_bytes(s.image, bulk, 0);
            return bc_detile_blocks(
                s.width, s.height, bb, bulk.data(), bulk.size(),
                [&](uint32_t bx, uint32_t by) -> size_t {
                    return tiled_offset(bx, by, s.pitch, s.mode, s.swizzle, bb);
                },
                dst);
        };
        if (!level(value, out[0])) return false;
        for (uint32_t i = 1; i < out.size(); ++i) {
            if (bc.mips.levels <= i) return false;
            const auto lay = latte_mip_level_layout(value.mode, value.format, value.width,
                                                    value.height, i);
            if (!lay) return false;
            Surface s = value;
            s.width = std::max<uint32_t>(1u, value.width >> i);
            s.height = std::max<uint32_t>(1u, value.height >> i);
            s.mode = lay->tile_mode;
            s.pitch = lay->pitch;
            s.image = bc.mips.base1 + (i == 1 ? 0u : bc.mips.offsets[i - 1]);
            s.image_size = lay->size;
            if (!level(s, out[i])) return false;
        }
        return true;
    }
    std::optional<SplashGpu::Texture> create_bc_native(const TextureKey& key, const Surface& value,
                                                     uint32_t descriptor) {
        static const bool tex_mips = NWII_CACHED_GETENV("NWIIU_TEX_MIPS") != nullptr;
        static const bool tex_srgb = NWII_CACHED_GETENV("NWIIU_TEX_SRGB") != nullptr;
        const uint32_t hw = value.format & 0x3Fu;
        const uint32_t map = comp_replicate_on()
                                 ? comp_map_replicate(hw, value.component_map, comp_replicate_mask())
                                 : value.component_map;
        const auto host = bc_native_host(value.format, map, value.width, value.height,
                                         tex_srgb && rt_formats_on_);
        if (!host || !gpu_->bc_supported(*host)) return std::nullopt;
        BcNative bc;
        uint32_t levels = 1;
        const uint32_t guest_mips = mem_.read32(descriptor + 0x10, 0);
        if (tex_mips && guest_mips > 1) {
            // the RGBA8 path would build a mip chain: take the guest's levels
            if (tex_bc_native_mode() == 2) return std::nullopt;
            levels = std::min<uint32_t>(guest_mips,
                                        SplashGpu::mip_levels_for(value.width, value.height));
            bc.mips = guest_mips_of(descriptor, value, levels);
            if (bc.mips.levels <= 1) return std::nullopt;  // not a plain 2D texture
        }
        std::vector<std::vector<uint8_t>> data;
        try {
            if (!bc_native_levels(value, bc, levels, data)) return std::nullopt;
        } catch (const std::exception&) {
            return std::nullopt;
        }
        auto texture = gpu_->create_bc_texture(value.width, value.height, *host, data);
        if (texture.handle == nullptr) return std::nullopt;
        bc_native_[key] = bc;
        ++bc_native_count_;
        if ((bc_native_count_ & (bc_native_count_ - 1)) == 0) {
            std::fprintf(stderr, "TEX-BC-NATIVE textures=%llu last image=%08X %ux%u fmt=%X levels=%u\n",
                         static_cast<unsigned long long>(bc_native_count_), value.image,
                         value.width, value.height, value.format, texture.levels);
        }
        return texture;
    }

    void refresh_gpu_texture(const TextureKey& key, const Surface& value,
                             SplashGpu::Texture& texture) {
        if (const auto tag = movie_tag(value)) {
            // The guest bytes behind a tag never change (only the tag does),
            // so the content signature cannot see a new frame: compare serials.
            auto& last = movie_tex_serials_[key];
            if (last == tag->serial) {
                return;
            }
            framecost::Scope tex_cost(framecost::Texture);
            auto pixels = decoded_pixels(value);
            if (pixels.empty()) {
                return;  // frame gone: keep the previous picture
            }
            last = tag->serial;
            trace_movie_upload(value, *tag);
            flightrec::rec(flightrec::EvTexture, value.image,
                           uint64_t{value.width} << 32 | value.height,
                           value.format, 2);
            gpu_->upload(texture, pixels);
            return;
        }
        if (!texture_revalidate_) {
            return;
        }
        bool changed = false;
        if (snapshot_async()) {
            changed = current_async_ != nullptr &&
                      current_async_->refresh.count(key) != 0;
        } else {
            changed = validate_texture_signature(
                          gpu_texture_sigs_[key], swap_count_,
                          [&] { return content_signature(mem_, value); }) ==
                      TextureValidation::changed;
        }
        if (!changed) {
            return;
        }
        flightrec::rec(flightrec::EvTexture, value.image,
                       uint64_t{value.width} << 32 | value.height,
                       value.format, 2);
        try {
            if (const auto bc = bc_native_.find(key); bc != bc_native_.end()) {
                std::vector<std::vector<uint8_t>> levels;
                if (bc_native_levels(value, bc->second, texture.levels, levels)) {
                    gpu_->upload_bc_levels(texture, levels);
                } else {
                    std::fprintf(stderr, "TEX-BC-NATIVE refresh failed image=%08X\n", value.image);
                }
                return;
            }
            const auto guest = guest_mips_.find(key);
            if (guest != guest_mips_.end() && texture.levels > 1) {
                const auto level0 = decoded_pixels(value);
                gpu_->upload_levels(texture, level0,
                                    guest_mip_pixels(value, guest->second));
            } else {
                gpu_->upload(texture, decoded_pixels(value));
            }
        } catch (const std::exception& error) {
            std::fprintf(stderr, "GPU texture refresh failed image=%08X: %s\n",
                         value.image, error.what());
        }
    }
    std::vector<uint32_t> gpu_uniforms(
        std::span<const uint32_t> registers,
        std::span<const Gx2UniformBlockState> blocks,
        std::span<const LatteUniformBlockRef> refs,
        std::span<const uint32_t> fetch_blocks = {},
        const char* stage = "shader") {
        CostScope cost(render_timing_ ? &render_cost_.uniform_ns : nullptr);
        static_cast<void>(stage);
        std::vector<uint32_t> values;
        if (uniform_reserve_) {
            // Growing for block/fetch data otherwise reallocates and recopies
            // register words. Include room for the pixel alpha-test suffix.
            values.reserve(registers.size() + std::max<size_t>(1, refs.size()) * 4 +
                           fetch_blocks.size() * kLatteFetchBlockVectors * 4 + 4);
        }
        values.insert(values.end(), registers.begin(), registers.end());
        const auto append_fetch_blocks = [&] {
            for (const uint32_t block : fetch_blocks) {
                const size_t first = values.size();
                values.resize(first + kLatteFetchBlockVectors * 4);
                if (block < blocks.size() && blocks[block].valid) {
                    const uint32_t words = std::min<uint32_t>(
                        blocks[block].size / 4, kLatteFetchBlockVectors * 4);
                    for (uint32_t i = 0; i < words; ++i) {
                        values[first + i] = SDL_Swap32(mem_.read32(
                            blocks[block].address + i * 4, 0));
                    }
                }
            }
        };
        if (refs.empty()) {
            values.resize(values.size() + 4);
            append_fetch_blocks();
            return values;
        }
        if (!uniform_reserve_) values.reserve(values.size() + refs.size() * 4);
        for (const auto ref : refs) {
            // unbound / out-of-range uniform blocks read as zero (hardware and
            // Cemu behaviour); never a reason to fall back off the GPU path.
            const auto vec = read_uniform_vector(
                blocks, ref, [this](uint32_t address) {
                    return static_cast<uint32_t>(
                        SDL_Swap32(mem_.read32(address, 0)));
                });
            values.insert(values.end(), vec.begin(), vec.end());
        }
        append_fetch_blocks();
        return values;
    }


    // Guest shader program bytes copied out, so a translation can run on a
    // worker thread without touching guest memory (pmasync).
    struct OwnedShaderInput {
        std::vector<uint32_t> vs_regs, ps_regs;
        std::vector<uint8_t> vs, ps, fs;
        uint32_t ps_cube_mask{};
        LatteShaderInput view() const {
            LatteShaderInput input{vs_regs, vs, ps_regs, ps, fs};
            input.ps_cube_mask = ps_cube_mask;
            return input;
        }
    };

    OwnedShaderInput read_shader_input(const Gx2State& state) {
        const auto words = [this](uint32_t address, uint32_t count) {
            std::vector<uint32_t> values(count);
            for (uint32_t i = 0; i < count; ++i) {
                values[i] = mem_.read32(address + i * 4, 0);
            }
            return values;
        };
        const auto bytes = [this](uint32_t descriptor, uint32_t size_offset,
                                  uint32_t data_offset) {
            const uint32_t size =
                mem_.read32(descriptor + size_offset, 0);
            const uint32_t data =
                mem_.read32(descriptor + data_offset, 0);
            std::vector<uint8_t> values(size);
            mem_.read_bytes(data, values, 0);
            return values;
        };
        OwnedShaderInput in;
        in.vs_regs = words(state.vertex_shader_address, 0xD0 / 4);
        in.ps_regs = words(state.pixel_shader_address, 0xA4 / 4);
        in.vs = bytes(state.vertex_shader_address, 0xD0, 0xD4);
        in.ps = bytes(state.pixel_shader_address, 0xA4, 0xA8);
        in.fs = bytes(state.fetch_shader_address, 0x08, 0x0C);
        in.ps_cube_mask = ps_cube_mask(state);
        return in;
    }

    static LatteTranslation translate_input(const LatteShaderInput& input,
                                              bool bypass_cache = false) {
        if (auto* cache = shcache::ShaderCache::instance();
            cache != nullptr && !bypass_cache) {
            return cache->translate(input);  // disk cache, else translate
        }
        return translate_latte(input);
    }

    // NWIIU_GLSL_DUMP_PS=<hex,hex>: write the translated GLSL of these pixel
    // shader addresses (cache hits do not keep GLSL). Diagnostics only.
    static void glsl_dump_ps(uint32_t ps_address, const LatteShaderInput& input) {
        const char* list = NWII_CACHED_GETENV("NWIIU_GLSL_DUMP_PS");
        if (list == nullptr) {
            return;
        }
        char needle[16];
        std::snprintf(needle, sizeof(needle), "%X", ps_address);
        if ((std::string(",") + list + ",").find(std::string(",") + needle + ",") ==
            std::string::npos) {
            return;
        }
        const auto t = translate_latte(input);
        const char* dir = NWII_CACHED_GETENV("NWIIU_SHADER_DUMP");
        const auto stem = std::filesystem::path(dir != nullptr ? dir : ".") /
                          (std::string("glsl_") + needle);
        std::filesystem::create_directories(stem.parent_path());
        std::ofstream(stem.string() + ".vert.glsl") << t.vertex_glsl;
        std::ofstream(stem.string() + ".frag.glsl") << t.fragment_glsl;
    }

    LatteTranslation translate_shader(const Gx2State& state,
                                      bool bypass_cache = false) {
        const auto owned = read_shader_input(state);
        glsl_dump_ps(state.pixel_shader_address, owned.view());
        if (const char* v = NWII_CACHED_GETENV("NWIIU_FRAGDEPTH_LOG"); v != nullptr && v[0] == '1') {
            // address -> content hash, for building a NWIIU_DISCARD_FRAGDEPTH_PS list
            static std::mutex m;
            static std::unordered_set<uint32_t> seen;
            std::lock_guard lock(m);
            if (seen.insert(state.pixel_shader_address).second)
                std::fprintf(stderr, "PS-HASH addr=%X hash=%016llx\n", state.pixel_shader_address,
                             static_cast<unsigned long long>(
                                 latte_ps_program_hash(owned.view().ps_program)));
        }
        return translate_input(owned.view(), bypass_cache);
    }

    // Startup prewarm: replay the pipeline journal on worker threads and hold
    // the game behind the progress card until it is done (or the time cap).
    void run_startup_prewarm() {
        auto* cache = shcache::ShaderCache::instance();
        const char* enable = NWII_CACHED_GETENV("NWIIU_SHADER_PREWARM");
        if (cache == nullptr || (enable != nullptr && enable[0] == '0')) {
            return;
        }
        const char* hold_env = NWII_CACHED_GETENV("NWIIU_SHADER_PREWARM_HOLD");
        const bool hold = hold_env == nullptr || hold_env[0] != '0';
        const char* max_env = NWII_CACHED_GETENV("NWIIU_SHADER_PREWARM_MAX_S");
        const uint64_t max_ms =
            (max_env != nullptr ? std::strtoull(max_env, nullptr, 10) : 180) *
            1000;
        const uint64_t start = SDL_GetTicks();
        progress::Overlay overlay;
        // Card loop: draws the card until done() (window events stay pumped).
        const auto hold_card = [&](const auto& done, const auto& wait) {
            while (!done()) {
                SDL_Event event;
                while (SDL_PollEvent(&event)) {
                    handle_audio_button(event);
                    if (event.type == SDL_EVENT_QUIT) {
                        SDL_PushEvent(&event);  // pump_events() sees it later
                        wait();
                        break;
                    }
                }
                if (!present_geometry::window_presentable(SDL_GetWindowFlags(window_))) {
                    SDL_Delay(16);
                    continue;
                }
                auto view = overlay.step(progress::read(), progress::now_ms());
                if (view.mode != progress::Mode::Card) {
                    view.mode = progress::Mode::Card;  // job still starting
                }
                SDL_SetRenderTarget(renderer_, nullptr);
                SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
                SDL_RenderClear(renderer_);
                if (progress::card_enabled()) {
                    progress::draw_card(renderer_, view, progress::now_ms());
                }
                if (!draw_audio_button()) fail("SDL audio button");
                SDL_RenderPresent(renderer_);
                SDL_Delay(16);
            }
        };
        // csshaderlist S2: first launch with a shipped list = scan the
        // player's dump first (phase "SCANNING SHADERS").
        uint64_t scan_ms = 0;
        // The scan marker of a first launch, committed only after the prewarm that used the
        // catalog completed (first_launch.h): a launch cut short scans again next time.
        std::string scan_marker_pending;
        // NWIIU_SHADER_PRETRANSLATE: translate every scanned program the list did not cover
        // (after the list prewarm below). Needs the scan's PS catalog, so a launch whose scan
        // marker matches but whose pretranslate marker does not rescans (cheap).
        bool pretr_pending = false;
        std::string pretr_want;
        uint64_t vs_programs = 0;
        const bool pretr_on = pretranslate::enabled() && !cache->read_only();
        if (titlecfg::shader_list_enabled() && !cache->read_only()) {
            const char* list = NWII_CACHED_GETENV("NWIIU_PREWARM_LIST");
            const char* toml = NWII_CACHED_GETENV("NWIIU_TITLE_CONFIG");
            const char* scan_env = NWII_CACHED_GETENV("NWIIU_SHADER_SCAN");
            if (list != nullptr && list[0] != '\0' && list[0] != '0' && toml != nullptr &&
                (scan_env == nullptr || scan_env[0] != '0')) {
                const auto prof = scan::load_profile(toml);
                if (!prof.profile) {
                    std::fprintf(stderr, "SHADER-PREPARE-SCAN ran=0 why=\"%s\"\n",
                                 prof.error.c_str());
                } else {
                    firstlaunch::Request req;
                    req.title_root = titlecfg::title_root();
                    req.cache_dir = cache->disk().dir();
                    req.list = list;
                    if (const char* sigs = NWII_CACHED_GETENV("NWIIU_PREWARM_SIGS")) req.sigs = sigs;
                    req.profile = *prof.profile;
                    req.stamp = cache->stamp();
                    req.defer_marker = true;
                    if (const char* t = NWII_CACHED_GETENV("NWIIU_SHADER_SCAN_THREADS")) {
                        req.threads = static_cast<unsigned>(std::strtoul(t, nullptr, 10));
                    }
                    firstlaunch::Outcome outcome;
                    const uint64_t t0 = SDL_GetTicks();
                    const std::string scan_marker = firstlaunch::marker(req.stamp, req.list, req.sigs);
                    bool scan_needed = firstlaunch::needs_scan(req.cache_dir, scan_marker);
                    if (pretr_on) {
                        pretr_want = pretranslate::marker(scan_marker, pretranslate::options_from_env(*cache));
                        if (pretranslate::needs_run(req.cache_dir, pretr_want)) {
                            pretr_pending = true;
                            if (!scan_needed) req.force = true;  // the catalog only exists in memory
                            scan_needed = true;
                        }
                    }
                    if (!scan_needed) {
                        outcome.skipped = true;
                        outcome.why = "marker";
                    } else {
                        progress::counters().phase.store(progress::kPhaseScan);
                        std::atomic<bool> scan_done{false};
                        std::thread scan_thread([&] {
                            outcome = firstlaunch::run(req);
                            scan_done.store(true, std::memory_order_release);
                        });
                        hold_card([&] { return scan_done.load(std::memory_order_acquire); },
                                  [&] { scan_thread.join(); });
                        if (scan_thread.joinable()) scan_thread.join();
                        progress::counters().phase.store(progress::kPhaseBuild);
                    }
                    scan_ms = SDL_GetTicks() - t0;
                    scan_marker_pending = outcome.marker_pending;
                    if (outcome.catalog) cache->set_ps_catalog(outcome.catalog);
                    vs_programs = outcome.report.unique_vs;
                    if (!outcome.catalog || !outcome.why.empty()) pretr_pending = false;  // scan refused / interrupted
                    std::fprintf(stderr, "%s\n", firstlaunch::log_line(outcome).c_str());
                }
            }
        }
        const uint64_t prewarm_start = SDL_GetTicks();
        const auto build_fn = [this](const shcache::PipelineRecord& record,
                                     const LatteTranslation& translated) {
            return gpu_->prewarm_pipeline(record, translated);
        };
        // NWIIU_SHADER_PREWARM_PRIORITY (default off): tiered prewarm. Tier 1 = the records the
        // resume tag's harvest journal used; the card closes once they are built and the rest of
        // the list finishes behind the game (badge). Everything not yet built when a draw needs it
        // takes the normal on-demand path, so a wrong or missing tag only costs the early close.
        std::string prio_tag;
        size_t prio_ids = 0;
        if (hold && !pretr_on && !cache->read_only()) {
            const char* spec = NWII_CACHED_GETENV("NWIIU_SHADER_PREWARM_PRIORITY");
            const char* list = NWII_CACHED_GETENV("NWIIU_PREWARM_LIST");
            if (spec != nullptr && spec[0] != '\0' && spec[0] != '0' && list != nullptr &&
                list[0] != '\0' && list[0] != '0') {
                const char* f = NWII_CACHED_GETENV("NWIIU_PREWARM_PRIORITY_FILE");
                const char* save_root = NWII_CACHED_GETENV("NWIIU_SAVE_ROOT");  // set by the runner (--save-root)
                const auto sel = plist::select_priority(spec, list, f != nullptr ? f : "",
                                                        save_root != nullptr ? save_root : "");
                if (sel.on) {
                    prio_tag = sel.tag;
                    prio_ids = sel.ids.size();
                    cache->set_prewarm_priority(sel.ids);
                    std::fprintf(stderr, "SHADER-PREWARM-PRIORITY-SETUP on tag=%s ids=%zu\n",
                                 prio_tag.c_str(), prio_ids);
                } else if (sel.tag.empty()) {
                    std::fprintf(stderr, "SHADER-PREWARM-PRIORITY-SETUP off why=\"%s\"\n", sel.why.c_str());
                } else {
                    std::fprintf(stderr, "SHADER-PREWARM-PRIORITY-SETUP off tag=%s why=\"%s\"\n",
                                 sel.tag.c_str(), sel.why.c_str());
                }
            }
        }
        const bool prio_mode = !prio_tag.empty();
        const auto log_prewarm = [hold, start](const shcache::PrewarmResult& done) {
            std::fprintf(stderr,
                         "SHADER-PREWARM entries=%llu built=%llu skipped=%llu "
                         "failed=%llu hold=%d ms=%llu opt_runs=%llu opt_cache=%d\n",
                         static_cast<unsigned long long>(done.entries),
                         static_cast<unsigned long long>(done.built),
                         static_cast<unsigned long long>(done.skipped),
                         static_cast<unsigned long long>(done.failed), hold ? 1 : 0,
                         static_cast<unsigned long long>(SDL_GetTicks() - start),
                         static_cast<unsigned long long>(spirvopt::runs()),
                         msl::opt_cache_enabled() ? 1 : 0);
        };
        const auto commit_scan_marker = [pending = scan_marker_pending,
                                         dir = cache->disk().dir()](const shcache::PrewarmResult& r) {
            if (pending.empty()) return;
            const bool ok = firstlaunch::commit_after_prewarm(pending, r, dir);
            std::fprintf(stderr, "SHADER-PREPARE-SCAN-MARKER %s\n",
                         ok ? "committed"
                            : (r.complete() ? "write failed"
                                            : "deferred (prewarm cut short: the next launch scans again)"));
        };
        if (prio_mode) {
            // The job logs its own SHADER-PREWARM line: this function returns before it ends.
            prewarm_job_ = std::make_unique<shcache::PrewarmJob>(
                [cache, build_fn, max_ms, log_prewarm, commit_scan_marker](const std::atomic<bool>* cancel) {
                    const auto r = cache->prewarm(build_fn, 0, max_ms, cancel);
                    log_prewarm(r);
                    commit_scan_marker(r);
                    return r;
                });
        } else {
            prewarm_job_ = cache->prewarm_async(build_fn, 0, max_ms);
        }
        if (prio_mode) {
            // Tail guard: a room load whose draws would compile on demand while the background tail
            // still runs waits for the tail behind the compile card (this thread presents it).
            cache->set_tail_hold_pump([this] { return pump_tail_hold_card(); });
        }
        const auto card_done = [&] {
            return prewarm_job_->done() || (prio_mode && cache->prewarm_priority_done());
        };
        if (hold) {
            while (!card_done()) {
                SDL_Event event;
                while (SDL_PollEvent(&event)) {
                    handle_audio_button(event);
                    if (event.type == SDL_EVENT_QUIT) {
                        SDL_PushEvent(&event);  // pump_events() sees it later
                        prewarm_job_->cancel();  // quit now, not after the whole list (the marker waits)
                        prewarm_job_->wait();
                        break;
                    }
                }
                if (!present_geometry::window_presentable(SDL_GetWindowFlags(window_))) {
                    SDL_Delay(16);
                    continue;
                }
                auto view = overlay.step(progress::read(), progress::now_ms());
                if (view.mode != progress::Mode::Card) {
                    view.mode = progress::Mode::Card;  // job still starting
                }
                SDL_SetRenderTarget(renderer_, nullptr);
                SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
                SDL_RenderClear(renderer_);
                if (progress::card_enabled()) {
                    progress::draw_card(renderer_, view, progress::now_ms());
                }
                if (!draw_audio_button()) fail("SDL audio button");
                SDL_RenderPresent(renderer_);
                SDL_Delay(16);
            }
        }
        if (!prio_mode) {
            const auto r = prewarm_job_->wait();
            log_prewarm(r);
            commit_scan_marker(r);
        }
        uint64_t pretr_ms = 0;
        if (pretr_pending) {
            auto popts = pretranslate::options_from_env(*cache);
            popts.catalog = cache->ps_catalog().get();
            {  // the cube masks harvested play bound (the mask is draw state; the list records it)
                std::set<uint32_t> masks;
                for (const auto& rec : cache->replay_records())
                    if (!(rec.ps_full == shcache::ShaderKey{})) masks.insert(rec.ps_cube);
                popts.cube_masks.assign(masks.begin(), masks.end());
            }
            plist::StageIndex index;
            if (index.load(plist::StageIndex::path(cache->disk().dir()), cache->stamp())) {
                popts.ps_stage_keys = index.ps_stage_keys();
                popts.vs_stage_keys = index.vs_stage_keys();
            }
            auto& pc = progress::counters();
            popts.progress_done = &pc.pretr_done;
            popts.progress_total = &pc.pretr_total;
            std::atomic<bool> cancel{false};
            popts.cancel = &cancel;
            pc.phase.store(progress::kPhasePretranslate);
            std::atomic<bool> pretr_done{false};
            pretranslate::Result pres;
            const uint64_t pt0 = SDL_GetTicks();
            std::thread pretr_thread([&] {
                pres = pretranslate::run(popts);
                pretr_done.store(true, std::memory_order_release);
            });
            hold_card([&] { return pretr_done.load(std::memory_order_acquire); },
                      [&] {
                          cancel.store(true, std::memory_order_release);
                          pretr_thread.join();
                      });
            if (pretr_thread.joinable()) pretr_thread.join();
            pretr_ms = SDL_GetTicks() - pt0;
            if (!pres.cancelled) pretranslate::write_marker(cache->disk().dir(), pretr_want);
            std::fprintf(stderr, "%s\n", pretranslate::log_line(pres, vs_programs).c_str());
        }
        progress::counters().phase.store(progress::kPhaseNone);
        // csshaderlist: the whole startup prepare behind the card (scan +
        // prewarm), the number the cold/warm rehearsals report.
        std::fprintf(stderr, "SHADER-PREPARE scan_ms=%llu prewarm_ms=%llu total_ms=%llu hold=%d pretranslate_ms=%llu%s\n",
                     static_cast<unsigned long long>(scan_ms),
                     static_cast<unsigned long long>(SDL_GetTicks() - prewarm_start - pretr_ms),
                     static_cast<unsigned long long>(SDL_GetTicks() - start), hold ? 1 : 0,
                     static_cast<unsigned long long>(pretr_ms),
                     prio_mode ? (" priority=" + prio_tag + " tier1=" + std::to_string(prio_ids)).c_str() : "");
    }

    // One iteration of the tail-guard wait (ShaderCache::hold_for_prewarm_tail), on the renderer
    // thread: keep the window alive and show the compile card with the progress. Events stay
    // queued (nothing is drained, so no button-up is lost); a pending quit ends the wait.
    bool pump_tail_hold_card() {
        SDL_PumpEvents();
        if (SDL_HasEvent(SDL_EVENT_QUIT)) return false;  // stop holding; pump_events() handles the quit
        auto view = progress_overlay_.step(progress::read(), progress::now_ms());
        view.mode = progress::Mode::Card;
        SDL_SetRenderTarget(renderer_, nullptr);
        SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
        SDL_RenderClear(renderer_);
        if (progress::card_enabled()) {
            progress::draw_card(renderer_, view, progress::now_ms());
        }
        draw_audio_button();
        // Evidence for the leave gates: the card frames really are drawn (not a frozen frame).
        // SHADER-TAIL-CARD n=<frames> on the 1st and every 30th card frame; with NWIIU_PRESENT_DUMP
        // the 1st, 30th and 90th card frames are saved as tailcard_<n>.bmp.
        const uint64_t n = ++tail_card_frames_;
        if (n == 1 || n % 30 == 0) {
            std::fprintf(stderr, "SHADER-TAIL-CARD n=%llu frac=%.3f\n", static_cast<unsigned long long>(n),
                         static_cast<double>(view.fraction));
        }
        if (const char* dir = NWII_CACHED_GETENV("NWIIU_PRESENT_DUMP");
            dir != nullptr && (n == 1 || n == 30 || n == 90)) {
            std::filesystem::create_directories(dir);
            if (SDL_Surface* shot = SDL_RenderReadPixels(renderer_, nullptr)) {
                SDL_SaveBMP(shot, (std::filesystem::path(dir) / ("tailcard_" + std::to_string(n) + ".bmp")).string().c_str());
                SDL_DestroySurface(shot);
            }
        }
        SDL_RenderPresent(renderer_);
        SDL_Delay(16);
        return true;
    }
    uint64_t tail_card_frames_{};

    // Progress card / badge on top of the presented frame.
    bool draw_progress_overlay() {
        static bool first_frame = true;
        if (first_frame) {
            first_frame = false;
            std::fprintf(stderr, "SHADER-FIRSTFRAME ms=%llu\n",
                         static_cast<unsigned long long>(SDL_GetTicks()));
        }
        if (progress::card_enabled()) {
            const uint64_t now = progress::now_ms();
            progress::draw_card(
                renderer_, progress_overlay_.step(progress::read(), now), now);
        }
        return true;
    }

    // shader objects are re-loaded at recycled guest addresses
    // (Color Splash text/effect shaders), so the translation and pipeline
    // caches must be keyed by program content, not only by address.
    // pmfix2 NWIIU_CUBE: bit n = pixel texture slot n holds a GX2 cube map.
    // sRGB-typed (GX2 0x400) RGBA8 / BC1-3 cube faces follow NWIIU_TEX_SRGB.
    HostFormat cube_format(const Surface& value) const {
        static const bool tex_srgb = NWII_CACHED_GETENV("NWIIU_TEX_SRGB") != nullptr;
        if (tex_srgb && rt_formats_on_ && (value.format & 0x400u) != 0) {
            const uint32_t hw = value.format & 0x3Fu;
            if (hw == 0x1A || hw == 0x31 || hw == 0x32 || hw == 0x33) {
                return HostFormat::rgba8_srgb;
            }
        }
        return HostFormat::rgba8;
    }

    // wwhd2 NWIIU_TEX_ARRAY: a 2D array texture (dim 5) the array path
    // uploads from guest memory. A surface the GPU renders into (colour or
    // depth target with that image, e.g. a cascaded shadow map) keeps the old
    // single-slice path, and its slot stays a sampler2D: the mask and the
    // bound texture are decided by this one test.
    bool static_array_texture(uint32_t descriptor) const {
        if (!latte_tex_array_enabled() || descriptor == 0 ||
            mem_.read32(descriptor, 0) != 5u) {
            return false;
        }
        const uint32_t image = surface(descriptor).image;
        if (image == 0) {
            return false;
        }
        if (const auto it = gpu_targets_.lower_bound(TargetKey{image, 0, 0, 0, 0, 0, 0, 0});
            it != gpu_targets_.end() && std::get<0>(it->first) == image) {
            return false;
        }
        for (const auto& [key, entry] : depth_targets_) {
            static_cast<void>(entry);
            if (std::get<0>(std::get<0>(key)) == image) {
                return false;
            }
        }
        // wwhd4 NWIIU_DEPTH_ARRAY: a slice rendered as its own depth target
        if (depth_array_enabled() && gpu_depth_array_slot(descriptor)) {
            return false;
        }
        return true;
    }

    uint32_t ps_cube_mask(const Gx2State& state) const {
        const bool array_on = latte_tex_array_enabled();
        if (!latte_cube_enabled() && !array_on) {
            return 0;
        }
        // csrender stage 2d: taken by value when the draw was queued
        if (current_live_ != nullptr && current_live_->cube_valid &&
            &state == &current_live_->state)
            return current_live_->cube_mask;
        // wwhd2: cube slots (dim 3) and, with NWIIU_TEX_ARRAY, 2D array slots
        // (dim 5) in bits 16+ (latte_layer_mask); gate off = the old mask.
        return latte_layer_mask(
            state.pixel_texture_addresses.size(),
            [&](size_t slot) {
                const uint32_t d = state.pixel_texture_addresses[slot];
                if (d == 0) return 0u;
                const uint32_t dim = mem_.read32(d, 0);
                // a GPU-written 2D array stays a flat slot (static_array_texture)
                // unless NWIIU_DEPTH_ARRAY binds its slices as one depth array
                if (dim != kGx2SurfaceDim2DArray) return dim;
                const bool is_static = static_array_texture(d);
                return gx2_slot_layer_dim(dim, is_static,
                                          !is_static && gpu_depth_array_slot(d));
            },
            latte_cube_enabled(), array_on);
    }

    // NWIIU_SHADER_MEMO=1: at most one full hash per (vs, ps, fs) per swap
    // (cheap fingerprint check per draw; GX2Invalidate shader mode clears).
    uint64_t shader_content_hash(const Gx2State& state) {
        if (shader_memo_on_) {
            const auto t0 = prep_clock();
            const uint64_t hash = shader_memo_.resolve(
                mem_,
                drawprep::ShaderTriple{state.vertex_shader_address,
                                       state.pixel_shader_address,
                                       state.fetch_shader_address},
                swap_count_);
            prep_ns_shader_ += prep_since(t0);
            // pmspeed: the memo hashes program bytes only; the cube mask
            // changes the translation (NWIIU_CUBE), so mix it in.
            const uint32_t cube = ps_cube_mask(state);
            return cube == 0 ? hash : (hash ^ cube) * 1099511628211ull;
        }
        uint64_t h = 1469598103934665603ull;
        h ^= ps_cube_mask(state);
        h *= 1099511628211ull;
        const auto mix = [&h](uint32_t v) {
            h ^= v;
            h *= 1099511628211ull;
        };
        const auto program = [&](uint32_t descriptor, uint32_t size_offset,
                                 uint32_t data_offset, uint32_t regs_bytes) {
            for (uint32_t i = 0; i < regs_bytes / 4; ++i) {
                mix(mem_.read32(descriptor + i * 4, 0));
            }
            const uint32_t size =
                mem_.read32(descriptor + size_offset, 0);
            const uint32_t data =
                mem_.read32(descriptor + data_offset, 0);
            mix(size);
            for (uint32_t i = 0; i + 4 <= size && i < 0x10000; i += 4) {
                mix(mem_.read32(data + i, 0));
            }
        };
        program(state.vertex_shader_address, 0xD0, 0xD4, 0xD0);
        program(state.pixel_shader_address, 0xA4, 0xA8, 0xA4);
        program(state.fetch_shader_address, 0x08, 0x0C, 0);
        return h;
    }

    // ---- pmfix NWIIU_TARGET_DUMP ----------------------------------------
    struct DumpTarget {
        unsigned slot{};
        SplashGpu::Texture texture;
        uint32_t image{};
        uint32_t format{};
        bool active{true};
    };
    struct TargetDumpGroup {
        uint64_t swap{};
        uint64_t swap_index{};
        uint64_t last_draw{};
        uint32_t ps{};
        bool files{};  // write PNG/TDUMP
        bool range{};  // per-draw (range) mode
        bool probe{};  // TPROBE lines
        std::vector<DumpTarget> targets;
        SplashGpu::Texture depth{};
        uint32_t depth_image{};
        bool valid{};
        bool same_set(const TargetDumpGroup& other) const {
            if (targets.size() != other.targets.size() ||
                depth_image != other.depth_image) {
                return false;
            }
            for (size_t i = 0; i < targets.size(); ++i) {
                if (targets[i].texture.handle != other.targets[i].texture.handle) {
                    return false;
                }
            }
            return true;
        }
    };

    // NWIIU_TARGET_DUMP=<list>: PNG/TDUMP files; NWIIU_TARGET_PROBE=x,y;..
    // with NWIIU_TARGET_PROBE_AT=<list> (default: the dump list): TPROBE
    // float lines. List syntax: swap[:global_lo-hi | @index_lo-hi],... where
    // the '@' index is the 0-based draw index inside the swap (= Cemu idx).
    static const std::optional<TargetDumpList>& target_dump_list() {
        static const std::optional<TargetDumpList> list = [] {
            const char* text = NWII_CACHED_GETENV("NWIIU_TARGET_DUMP");
            auto parsed = parse_target_dump_list(text);
            if (text != nullptr && !parsed) {
                std::fprintf(stderr, "TDUMP bad NWIIU_TARGET_DUMP=%s (ignored)\n", text);
            }
            return parsed;
        }();
        return list;
    }
    static const std::optional<TargetDumpList>& target_probe_list() {
        static const std::optional<TargetDumpList> list = [] {
            const char* text = NWII_CACHED_GETENV("NWIIU_TARGET_PROBE_AT");
            if (text == nullptr) {
                return target_dump_list();
            }
            auto parsed = parse_target_dump_list(text);
            if (!parsed) {
                std::fprintf(stderr, "TPROBE bad NWIIU_TARGET_PROBE_AT=%s (ignored)\n", text);
            }
            return parsed;
        }();
        return list;
    }
    static const std::optional<std::vector<ProbePoint>>& target_probe_points() {
        static const std::optional<std::vector<ProbePoint>> points = [] {
            const char* text = NWII_CACHED_GETENV("NWIIU_TARGET_PROBE");
            auto parsed = parse_probe_points(text);
            if (text != nullptr && !parsed) {
                std::fprintf(stderr, "TPROBE bad NWIIU_TARGET_PROBE=%s (ignored)\n", text);
            }
            return parsed;
        }();
        return points;
    }
    static bool target_dump_pre() {
        static const bool on = mrt_active_enabled(NWII_CACHED_GETENV("NWIIU_TARGET_DUMP_PRE"));
        return on;
    }
    // 0-based index of the draw being issued inside the current swap.
    uint64_t swap_draw_index(const Gx2State& state) const {
        return state.draw_count > swap_base_draw_ ? state.draw_count - swap_base_draw_ - 1 : 0;
    }

    // Before the draw is issued. Group mode (no draw range): the previous
    // group is written now, before this draw can overwrite a shared target.
    bool target_dump_begin(const Gx2State& state, SplashGpu::Texture& output,
                           const std::vector<SplashGpu::Texture>& mrt,
                           const SplashGpu::Raster* raster,
                           TargetDumpGroup& group) {
        const auto& files = target_dump_list();
        const auto& probes = target_probe_list();
        const uint64_t index = swap_draw_index(state);
        const TargetDumpSpec* file_spec =
            files ? files->match(swap_count_, state.draw_count, index) : nullptr;
        const bool probe_here = target_probe_points() && probes &&
                                probes->match(swap_count_, state.draw_count, index) != nullptr;
        if (file_spec == nullptr && !probe_here) {
            return false;
        }
        group.swap = swap_count_;
        group.swap_index = index;
        group.valid = true;
        group.files = file_spec != nullptr;
        group.range = file_spec != nullptr && file_spec->has_range;
        group.probe = probe_here;
        group.last_draw = state.draw_count;
        group.ps = state.pixel_shader_address;
        const auto add = [&](unsigned slot, const SplashGpu::Texture& texture) {
            DumpTarget target;
            target.slot = slot;
            target.texture = texture;
            if (slot < state.color_buffers.size() &&
                state.color_buffers[slot].valid) {
                const auto value = color_surface(state.color_buffers[slot].args[0]);
                target.image = value.image;
                target.format = value.format;
            }
            group.targets.push_back(target);
        };
        add(0, output);
        for (size_t i = 0; i < mrt.size(); ++i) {
            add(static_cast<unsigned>(i + 1), mrt[i]);
        }
        if (raster != nullptr && raster->depth.handle != nullptr) {
            group.depth = raster->depth;
            if (state.depth_buffer_address != 0) {
                group.depth_image = surface(state.depth_buffer_address).image;
            }
        }
        if (group.files && !group.range && dump_pending_.valid &&
            dump_flush_needed(DumpEvent::draw, true, dump_pending_.same_set(group), false)) {
            target_dump_flush();
        }
        if (target_dump_pre() && (group.range || group.probe)) {
            // deferred fast clears of these targets are applied first, so
            // "pre" is what this draw will really see
            for (const auto& t : group.targets) {
                if (t.slot < state.color_buffers.size() && state.color_buffers[t.slot].valid &&
                    gpu_copy_on_) {
                    flush_gpu_clear(target_key(color_surface(state.color_buffers[t.slot].args[0])));
                }
            }
            if (group.probe) {
                target_probe(group, true);
            }
            if (group.range) {
                target_dump_write(group, true);
            }
        }
        return true;
    }

    void target_dump_end(const Gx2State& state, TargetDumpGroup& group) {
        group.last_draw = state.draw_count;
        if (group.probe) {
            target_probe(group, false);
        }
        if (!group.files) {
            return;
        }
        if (group.range) {
            target_dump_write(group, false);
            return;
        }
        dump_pending_ = group;
    }

    void target_dump_flush() {
        if (dump_pending_.valid) {
            const auto group = std::exchange(dump_pending_, TargetDumpGroup{});
            target_dump_write(group, false);
        }
    }

    // GPU-affecting event other than a draw (clear, surface/depth copy, scan
    // copy, swap): a pending group is written before the event changes it.
    void target_dump_event(DumpEvent event) {
        if (dump_flush_needed(event, dump_pending_.valid, true, false)) {
            target_dump_flush();
        }
    }

    // NWIIU_TARGET_PROBE: float RGBA of the probe pixels of every attached
    // colour slot (NWIIU_TARGET_PROBE_SLOTS = hex mask, default all).
    void target_probe(const TargetDumpGroup& group, bool pre) {
        static const uint32_t slot_mask = [] {
            const char* v = NWII_CACHED_GETENV("NWIIU_TARGET_PROBE_SLOTS");
            return v != nullptr ? static_cast<uint32_t>(std::strtoul(v, nullptr, 16)) : 0xFFu;
        }();
        const auto& points = *target_probe_points();
        for (const auto& target : group.targets) {
            if (((slot_mask >> target.slot) & 1u) == 0 || target.texture.handle == nullptr) {
                continue;
            }
            for (const auto& point : points) {
                try {
                    const auto& t = target.texture;
                    const ProbePoint at = clamp_probe(point, t.width, t.height);
                    const auto raw = gpu_->download_region_raw(t, at.x, at.y, 1, 1);
                    float rgba[4];
                    texel_to_float4(t.format, raw.data(), rgba);
                    std::fprintf(stderr, "%s\n",
                                 format_probe_line(group.swap, group.swap_index,
                                                   group.last_draw, target.slot, pre, point,
                                                   target.format, rgba,
                                                   group.ps).c_str());
                } catch (const std::exception& error) {
                    std::fprintf(stderr, "TPROBE c%u failed: %s\n", target.slot, error.what());
                }
            }
        }
    }

    void target_dump_write(const TargetDumpGroup& group, bool pre) {
        std::filesystem::path dir;
        if (const char* d = NWII_CACHED_GETENV("NWIIU_TARGET_DUMP_DIR")) {
            dir = d;
        } else if (const char* f = NWII_CACHED_GETENV("NWIIU_FRAME_DUMP")) {
            dir = std::filesystem::path(f) / "targets";
        } else {
            dir = "nwiiu-targets";
        }
        std::filesystem::create_directories(dir);
        const auto save = [&](const std::string& name,
                              const std::vector<uint8_t>& rgba, uint32_t w,
                              uint32_t h) {
            const auto png = png_encode_rgba8(rgba.data(), w, h);
            std::ofstream out(dir / name, std::ios::binary);
            out.write(reinterpret_cast<const char*>(png.data()),
                      static_cast<std::streamsize>(png.size()));
        };
        // NWIIU_TARGET_DUMP_SLOTS=<hex mask>: bit i = colour slot i, bit 8 = depth
        // (default all); keeps range dumps small.
        static const uint32_t slot_mask = [] {
            const char* v = NWII_CACHED_GETENV("NWIIU_TARGET_DUMP_SLOTS");
            return v != nullptr ? static_cast<uint32_t>(std::strtoul(v, nullptr, 16))
                                : 0x1FFu;
        }();
        static const bool raw_on = mrt_active_enabled(NWII_CACHED_GETENV("NWIIU_TARGET_DUMP_RAW"));
        for (const auto& target : group.targets) {
            if (((slot_mask >> target.slot) & 1u) == 0) {
                continue;
            }
            try {
                const auto& t = target.texture;
                const auto raw = gpu_->download_raw(t);
                DumpStats stats;
                const auto rgba = dump_rgba8(
                    t.format, SplashGpu::texel_bytes(t.format), raw.data(),
                    static_cast<size_t>(t.width) * t.height, &stats);
                const auto name = group.range
                    ? dump_file_name_indexed("t", group.swap, group.swap_index, target.slot,
                                             target.image, target.format, pre)
                    : dump_file_name("t", group.swap, group.last_draw, target.slot,
                                     target.image, target.format);
                save(name, rgba, t.width, t.height);
                if (raw_on) {
                    std::ofstream rawout(dir / (name + ".raw"), std::ios::binary);
                    rawout.write(reinterpret_cast<const char*>(raw.data()),
                                 static_cast<std::streamsize>(raw.size()));
                }
                std::fprintf(stderr,
                             "TDUMP swap=%llu i=%llu draw=%llu%s c%u %08X fmt=%X %ux%u "
                             "min=%g,%g,%g,%g max=%g,%g,%g,%g mean=%.4g,%.4g,%.4g,%.4g "
                             "nonfinite=%llu zero=%llu neg=%llu file=%s\n",
                             static_cast<unsigned long long>(group.swap),
                             static_cast<unsigned long long>(group.swap_index),
                             static_cast<unsigned long long>(group.last_draw),
                             pre ? " pre" : "",
                             target.slot, target.image, target.format, t.width,
                             t.height, stats.min[0], stats.min[1], stats.min[2],
                             stats.min[3], stats.max[0], stats.max[1],
                             stats.max[2], stats.max[3], stats.mean[0],
                             stats.mean[1], stats.mean[2], stats.mean[3],
                             static_cast<unsigned long long>(stats.nonfinite),
                             static_cast<unsigned long long>(stats.zero_texels),
                             static_cast<unsigned long long>(stats.negative_texels),
                             name.c_str());
            } catch (const std::exception& error) {
                std::fprintf(stderr, "TDUMP c%u failed: %s\n", target.slot,
                             error.what());
            }
        }
        if (group.depth.handle != nullptr && (slot_mask & 0x100u) != 0) {
            try {
                // pm-silhouette NWIIU_TARGET_DUMP_DEPTH_BITS=1: exact float depth
                // (<name>.f32 next to the PNG, little-endian floats, row-major).
                static const bool depth_bits =
                    mrt_active_enabled(NWII_CACHED_GETENV("NWIIU_TARGET_DUMP_DEPTH_BITS"));
                static const LatteTranslation view = depth_bits
                                                         ? latte_depth_bits_view_translation()
                                                         : latte_depth_view_translation();
                auto scratch = gpu_->create_target(group.depth.width,
                                                   group.depth.height);
                SplashGpu::Raster raster;
                raster.key = (uint64_t{1} << 63) | (uint64_t{0xF} << 34);
                const std::tuple<uint32_t, uint32_t, uint32_t> key{0xD0D0D0D0u,
                                                                   0xD0D0D0D1u, 0u};
                const std::array<uint32_t, 4> zero{};
                const std::array<uint32_t, 3> indices{0, 1, 2};
                const std::array<SplashGpu::Texture, 1> sampled{group.depth};
                gpu_->draw(key, view, scratch,
                           std::span<const SplashGpu::VertexStream>{}, indices,
                           zero, zero, std::span<const SplashGpu::Texture>{},
                           sampled, {}, &raster);
                auto view_pixels = gpu_->download(scratch);
                const size_t texels = static_cast<size_t>(scratch.width) * scratch.height;
                std::vector<float> exact;
                if (depth_bits) {
                    exact = depth_bits_to_floats(view_pixels.data(), texels);
                    view_pixels = depth_floats_to_view(exact);
                }
                float range[2];
                const auto grey = depth_to_grey(view_pixels.data(), texels, range);
                const auto name = group.range
                    ? dump_file_name_indexed("d", group.swap, group.swap_index, 0,
                                             group.depth_image, 0, pre)
                    : dump_file_name("d", group.swap, group.last_draw,
                                     0, group.depth_image, 0);
                if (depth_bits) {
                    std::ofstream f32(dir / (name + ".f32"), std::ios::binary);
                    f32.write(reinterpret_cast<const char*>(exact.data()),
                              static_cast<std::streamsize>(exact.size() * sizeof(float)));
                }
                save(name, grey, scratch.width, scratch.height);
                gpu_->release(scratch);
                std::fprintf(stderr,
                             "TDUMP swap=%llu draw=%llu depth %08X %ux%u "
                             "min=%g max=%g file=%s\n",
                             static_cast<unsigned long long>(group.swap),
                             static_cast<unsigned long long>(group.last_draw),
                             group.depth_image, group.depth.width,
                             group.depth.height, range[0], range[1], name.c_str());
            } catch (const std::exception& error) {
                std::fprintf(stderr, "TDUMP depth failed: %s\n", error.what());
            }
        }
    }

    // ---- pmfix3 NWIIU_DRAW_INPUT_DUMP ---------------------------------------
    // One JSON line per matching draw with everything the draw reads from guest
    // memory: state words, raw bytes of every referenced uniform block, the
    // sampled textures (descriptor fields + FNV-1a-64 of the first 16 KiB of the
    // raw image and of the whole image), vertex buffers and indices (hash of up
    // to 64 KiB). Same fields as the local Cemu-side hook, so the two can be
    // compared per draw index (tools/cmp_inputs.py).
    static const std::optional<TargetDumpList>& draw_input_list() {
        static const std::optional<TargetDumpList> list = [] {
            const char* text = NWII_CACHED_GETENV("NWIIU_DRAW_INPUT_DUMP");
            auto parsed = parse_target_dump_list(text);
            if (text != nullptr && !parsed) {
                std::fprintf(stderr, "INPUTDUMP bad NWIIU_DRAW_INPUT_DUMP=%s (ignored)\n", text);
            }
            return parsed;
        }();
        return list;
    }

    std::string hash_guest_range(uint32_t address, uint32_t size, uint32_t cap) {
        const uint32_t n = std::min(size, cap);
        if (address == 0 || n == 0) {
            return hex64(0);
        }
        try {
            std::vector<uint8_t> bytes(n);
            mem_.read_bytes(address, bytes, 0);
            return hex64(fnv1a64(bytes.data(), bytes.size()));
        } catch (const std::exception&) {
            return "unreadable";
        }
    }

    void draw_input_dump(const Gx2State& state, const LatteTranslation& translated) {
        const auto& list = draw_input_list();
        if (!list) {
            return;
        }
        const uint64_t index = swap_draw_index(state);
        if (list->match(swap_count_, state.draw_count, index) == nullptr) {
            return;
        }
        std::filesystem::path dir;
        if (const char* d = NWII_CACHED_GETENV("NWIIU_DRAW_INPUT_DUMP_DIR")) {
            dir = d;
        } else if (const char* f = NWII_CACHED_GETENV("NWIIU_FRAME_DUMP")) {
            dir = std::filesystem::path(f) / "inputs";
        } else {
            dir = "nwiiu-inputs";
        }
        std::filesystem::create_directories(dir);
        char head[512];
        std::snprintf(head, sizeof(head),
                      "{\"swap\":%llu,\"i\":%llu,\"d\":%llu,\"mode\":%u,\"count\":%u,"
                      "\"ps\":\"%08X\",\"vs\":\"%08X\",\"regs\":{\"cb_color_control\":\"%08X\","
                      "\"cb_target_mask\":\"%08X\",\"cb_blend\":[",
                      static_cast<unsigned long long>(swap_count_),
                      static_cast<unsigned long long>(index),
                      static_cast<unsigned long long>(state.draw_count),
                      state.last_draw.mode, state.last_draw.count,
                      state.pixel_shader_address, state.vertex_shader_address,
                      state.cb_color_control, state.cb_target_mask);
        std::string line = head;
        for (unsigned i = 0; i < 8; ++i) {
            char w[16];
            const uint32_t word = ((state.cb_blend_set >> i) & 1u) != 0
                                      ? state.cb_blend_words[i]
                                      : (i == 0 ? state.cb_blend0_control : 0u);
            std::snprintf(w, sizeof(w), "%s\"%08X\"", i ? "," : "", word);
            line += w;
        }
        line += "]}";
        const auto blocks_json = [&](const char* name,
                                     const std::vector<LatteUniformBlockRef>& refs,
                                     const std::array<Gx2UniformBlockState, 16>* blocks) {
            (void)blocks;
            line += std::string(",\"") + name + "\":[";
            std::set<uint32_t> seen;
            bool first = true;
            const auto& table = std::string(name) == "vub" ? state.vertex_uniform_blocks
                                                           : state.pixel_uniform_blocks;
            for (const auto& ref : refs) {
                if (ref.block >= table.size() || !table[ref.block].valid ||
                    !seen.insert(ref.block).second) {
                    continue;
                }
                const auto& b = table[ref.block];
                const uint32_t n = std::min<uint32_t>(b.size, 4096);
                std::string hex;
                try {
                    std::vector<uint8_t> bytes(n);
                    mem_.read_bytes(b.address, bytes, 0);
                    hex = hex_bytes(bytes.data(), bytes.size());
                } catch (const std::exception&) {
                    hex = "unreadable";
                }
                char part[96];
                std::snprintf(part, sizeof(part), "%s{\"b\":%u,\"addr\":\"%08X\",\"size\":%u,\"hex\":\"",
                              first ? "" : ",", ref.block, b.address, b.size);
                line += part;
                line += hex + "\"}";
                first = false;
            }
            line += "]";
        };
        blocks_json("vub", translated.vertex_uniform_blocks, nullptr);
        blocks_json("pub", translated.fragment_uniform_blocks, nullptr);
        const auto tex_json = [&](const char* name, const std::vector<uint32_t>& slots,
                                  const auto& addresses, const auto* samplers) {
            line += std::string(",\"") + name + "\":[";
            bool first = true;
            for (const uint32_t slot : slots) {
                if (slot >= addresses.size() || addresses[slot] == 0) {
                    continue;
                }
                const auto t = surface(addresses[slot]);
                char part[320];
                std::snprintf(part, sizeof(part),
                              "%s{\"slot\":%u,\"addr\":\"%08X\",\"w\":%u,\"h\":%u,"
                              "\"fmt\":\"%X\",\"tm\":%u,\"size\":%u,\"comp\":\"%08X\",",
                              first ? "" : ",", slot, t.image, t.width, t.height, t.format,
                              t.mode, t.image_size, t.component_map);
                line += part;
                if (samplers != nullptr && slot < samplers->size() && (*samplers)[slot] != 0) {
                    std::snprintf(part, sizeof(part), "\"smp\":[\"%08X\",\"%08X\",\"%08X\"],",
                                  mem_.read32((*samplers)[slot], 0),
                                  mem_.read32((*samplers)[slot] + 4, 0),
                                  mem_.read32((*samplers)[slot] + 8, 0));
                    line += part;
                }
                if (NWII_CACHED_GETENV("NWIIU_DRAW_INPUT_DUMP_TEX") != nullptr &&
                    dumped_.insert("tex" + std::to_string(t.image) + "_" + std::to_string(t.format)).second) {
                    // decoded RGBA8 of the sampled texture (our decoder), once per image
                    try {
                        const auto rgba = decoded_pixels(t);
                        const auto png = png_encode_rgba8(rgba.data(), t.width, t.height);
                        char tn[64];
                        std::snprintf(tn, sizeof(tn), "tex_%08X_%X.png", t.image, t.format);
                        std::ofstream(dir / tn, std::ios::binary)
                            .write(reinterpret_cast<const char*>(png.data()),
                                   static_cast<std::streamsize>(png.size()));
                    } catch (const std::exception& error) {
                        std::fprintf(stderr, "INPUTDUMP tex %08X failed: %s\n", t.image, error.what());
                    }
                }
                line += "\"hash16k\":\"" + hash_guest_range(t.image, t.image_size, 16384) +
                        "\",\"hash\":\"" + hash_guest_range(t.image, t.image_size, 0x1000000u) +
                        "\"}";
                first = false;
            }
            line += "]";
        };
        tex_json("tex_ps", translated.ps_sampler_slots, state.pixel_texture_addresses,
                 &state.pixel_sampler_addresses);
        tex_json("tex_vs", translated.vs_sampler_slots, state.vertex_texture_addresses,
                 static_cast<const std::array<uint32_t, 18>*>(nullptr));
        line += ",\"vtx\":[";
        {
            bool first = true;
            for (size_t i = 0; i < state.attribute_buffers.size(); ++i) {
                const auto& b = state.attribute_buffers[i];
                if (!b.valid) {
                    continue;
                }
                char part[160];
                std::snprintf(part, sizeof(part),
                              "%s{\"i\":%zu,\"addr\":\"%08X\",\"size\":%u,\"stride\":%u,\"hash\":\"",
                              first ? "" : ",", i, b.address, b.size, b.stride);
                line += part + hash_guest_range(b.address, b.size, 65536) + "\"";
                // tphd-ingame NWIIU_DRAW_INPUT_DUMP_VTX=<n>: the first n vertices
                // (n * stride bytes, at most 8 KiB) of every bound buffer, so a
                // vertex shader can be replayed offline with real inputs.
                static const uint32_t head_vertices = [] {
                    const char* v = NWII_CACHED_GETENV("NWIIU_DRAW_INPUT_DUMP_VTX");
                    return v != nullptr ? static_cast<uint32_t>(std::strtoul(v, nullptr, 10)) : 0u;
                }();
                if (head_vertices != 0 && b.size > 512 && b.stride != 0) {
                    const uint32_t n = std::min<uint32_t>(
                        {b.size, head_vertices * b.stride, 8192u});
                    try {
                        std::vector<uint8_t> bytes(n);
                        mem_.read_bytes(b.address, bytes, 0);
                        line += ",\"head\":\"" + hex_bytes(bytes.data(), bytes.size()) + "\"";
                    } catch (const std::exception&) {
                    }
                }
                if (b.size <= 512 && b.size != 0) {  // small (dynamic) buffers: raw bytes
                    try {
                        std::vector<uint8_t> bytes(b.size);
                        mem_.read_bytes(b.address, bytes, 0);
                        line += ",\"hex\":\"" + hex_bytes(bytes.data(), bytes.size()) + "\"";
                    } catch (const std::exception&) {
                    }
                }
                line += "}";
                first = false;
            }
        }
        line += "]";
        if (state.last_draw.indexed) {
            const uint32_t isz = state.last_draw.index_type == 0 || state.last_draw.index_type == 4 ? 2u : 4u;
            char part[160];
            std::snprintf(part, sizeof(part), ",\"idx\":{\"addr\":\"%08X\",\"count\":%u,\"hash\":\"",
                          state.last_draw.indices, state.last_draw.count);
            line += part + hash_guest_range(state.last_draw.indices,
                                            state.last_draw.count * isz, 65536) + "\"";
            if (state.last_draw.count <= 96) {
                try {
                    std::vector<uint8_t> bytes(state.last_draw.count * isz);
                    mem_.read_bytes(state.last_draw.indices, bytes, 0);
                    line += ",\"hex\":\"" + hex_bytes(bytes.data(), bytes.size()) + "\",\"isz\":" +
                            std::to_string(isz);
                } catch (const std::exception&) {
                }
            }
            line += "}";
        }
        line += "}\n";
        char name[48];
        std::snprintf(name, sizeof(name), "inputs_%llu.jsonl",
                      static_cast<unsigned long long>(swap_count_));
        std::ofstream out(dir / name, std::ios::app | std::ios::binary);
        out << line;
    }

    // ---- pmfix helpers ---------------------------------------------------
    // wwhd4 NWIIU_RT_COMP_MAP: sources bound without a CPU decode (the decode
    // applies the component select itself).
    static constexpr bool rt_comp_map_applies(TexSource source) {
        return source == TexSource::rt_bind || source == TexSource::rt_gpucopy ||
               source == TexSource::depth_gpu;
    }
    struct SampleTag {
        uint32_t slot{};
        TexSource source{};
        uint32_t image{};
    };

    // NWIIU_VISUAL_TRACE=<lo>-<hi> is active for the current swap.
    bool visual_trace_active() const {
        const char* vt = NWII_CACHED_GETENV("NWIIU_VISUAL_TRACE");
        if (vt == nullptr) {
            return false;
        }
        static const std::pair<uint64_t, uint64_t> range = [vt] {
            char* end = nullptr;
            const uint64_t lo = std::strtoull(vt, &end, 0);
            const uint64_t hi = (end && *end == '-')
                                    ? std::strtoull(end + 1, nullptr, 0)
                                    : lo;
            return std::pair{lo, hi};
        }();
        return swap_count_ >= range.first && swap_count_ <= range.second;
    }

    // Colour outputs the current pixel program exports (bit i = colour i),
    // memoised by shader content hash. Read from guest memory, not from the
    // translation: cache hits carry no program.
    uint32_t pixel_export_mask(const Gx2State& state) {
        if (const auto found = ps_export_masks_.find(current_shader_hash_);
            found != ps_export_masks_.end()) {
            return found->second;
        }
        const uint32_t size = mem_.read32(state.pixel_shader_address + 0xA4, 0);
        const uint32_t data = mem_.read32(state.pixel_shader_address + 0xA8, 0);
        uint32_t mask = 0xFFu;  // unknown program: treat every output as exported
        if (size != 0 && size <= (1u << 20)) {
            std::vector<uint8_t> program(size);
            mem_.read_bytes(data, program, 0);
            if (latte_shader_mask_enabled()) {
                uint8_t slots[8];
                latte_color_slot_map(
                    mem_.read32(state.pixel_shader_address + 0x94, 0), slots);
                mask = latte_pixel_output_mask(program, latte_export_burst_enabled(),
                                               slots);
            } else {
                mask = latte_pixel_output_mask(program);
            }
        }
        ps_export_masks_.emplace(current_shader_hash_, mask);
        return mask;
    }

    // Last GPU write of a surface (swap, draw), for VISUAL_TRACE v2 `w=`.
    void note_gpu_write(uint32_t image, const Gx2State& state) {
        if (visual_trace_on_) {
            gpu_write_stamps_[image] = {swap_count_, state.draw_count};
        }
    }

    // Unbound hole below an active colour slot: a same-size scratch target.
    // wwhd4 NWIIU_DEPTH_ONLY_PASS: never-written colour target of a depth-only
    // pass, sized like its depth buffer (format kept: same pipeline formats).
    SplashGpu::Texture depth_only_placeholder(uint32_t width, uint32_t height,
                                            HostFormat format) {
        const auto key = std::tuple{width, height, static_cast<uint32_t>(format)};
        auto found = depth_only_placeholders_.find(key);
        if (found == depth_only_placeholders_.end()) {
            found = depth_only_placeholders_
                        .emplace(key, gpu_->create_target(width, height, {}, format,
                                                          rs(width, height)))
                        .first;
        }
        return found->second;
    }

    SplashGpu::Texture mrt_placeholder(uint32_t width, uint32_t height) {
        const auto key = std::pair{width, height};
        auto found = mrt_placeholders_.find(key);
        if (found == mrt_placeholders_.end()) {
            found = mrt_placeholders_
                        .emplace(key, gpu_->create_target(
                                          width, height, {}, HostFormat::rgba8,
                                          rs(width, height)))
                        .first;
        }
        return found->second;
    }

    static drawprep::DrawDesc drawprep_desc(const Gx2DrawState& d) {
        return {d.indexed, d.mode, d.count, d.index_type, d.indices, d.offset};
    }

    // pm-prepdraw stage 0 (NWIIU_PREP_DRAW=profile): key every eligible draw
    // and count what a prepared-draw cache would reuse. Reads only; changes no
    // draw. Uses real attribute-buffer addresses and the index/descriptor
    // CONTENT, never a display-list arena address.
    // Returns false when the draw is not eligible; else fills `out`.
    bool prep_draw_key(const Gx2State& state, const LatteTranslation& translated,
                       prepdraw::Digest& out) {
        auto& st = prep_draw_.stats();
        ++st.draws;
        const auto& d = state.last_draw;
        prepdraw::Eligibility e;
        e.translated = true;
        e.rect_constant_index = d.mode == 0x13 && uses_constant_indexed_rect_shader(translated);
        e.instances = d.instances == 0 ? 1 : d.instances;
        e.indexed = d.indexed;
        const auto& rates = fetch_rates(state);
        for (const auto& input : translated.vertex_inputs) {
            e.instance_rate_input |= instance_rate_input(rates, input.semantic);
        }
        const uint32_t index_size = d.index_type == 0 || d.index_type == 4 ? 2u : 4u;
        const uint8_t* index_bytes = nullptr;
        if (d.indexed && d.count != 0) {
            const uint64_t n = uint64_t{d.count} * index_size;
            index_bytes = mem_.flat_span(d.indices, n);
            if (index_bytes == nullptr && n <= (4u << 20)) {
                // No flat mapping: one copy of the index bytes (profile only).
                prep_draw_index_copy_.resize(n);
                mem_.read_bytes(d.indices, prep_draw_index_copy_, 0);
                index_bytes = prep_draw_index_copy_.data();
                ++st.index_copied;
            }
            e.index_span_flat = index_bytes != nullptr;
        }
        if (!prepdraw::eligible(e)) {
            st.no_rect += e.rect_constant_index;
            st.no_instance += e.instance_rate_input || e.instances > 1;
            st.no_span += e.indexed && !e.index_span_flat;
            return false;
        }
        ++st.eligible;
        prepdraw::KeyBuilder k;
        k.word(0x50D0'0001ull ^ (uint64_t{vtx_int_on_} << 8) ^
               (uint64_t{instance_fetch_on()} << 9) ^ (uint64_t{instancing_on()} << 10));
        k.word(current_shader_hash_);
        k.word((uint64_t{d.indexed} << 63) ^ (uint64_t{d.mode} << 32) ^ d.count);
        k.word((uint64_t{d.index_type} << 32) ^ d.offset);
        k.word(e.instances);
        if (index_bytes != nullptr) {
            const size_t size = size_t{d.count} * index_size;
            if (prepdraw::fast_index_hash_enabled()) {
                prepdraw::add_index_hash(k, index_bytes, size);
            } else {
                k.bytes(index_bytes, size);
            }
        }
        for (const auto& input : translated.vertex_inputs) {
            if (input.buffer >= state.attribute_buffers.size()) return false;
            const auto& b = state.attribute_buffers[input.buffer];
            k.word((uint64_t{b.valid} << 63) ^ (uint64_t{input.buffer} << 56) ^ b.address);
            k.word((uint64_t{b.size} << 32) ^ b.stride);
        }
        const auto tex = [&](uint32_t descriptor) {
            if (descriptor == 0) {
                k.word(0);
                return;
            }
            for (const uint32_t off : {0x04u, 0x08u, 0x14u, 0x24u, 0x84u}) {
                k.word(mem_.read32(descriptor + off, 0));
            }
        };
        for (const uint32_t slot : translated.vs_sampler_slots) {
            tex(slot < state.vertex_texture_addresses.size() ? state.vertex_texture_addresses[slot] : 0);
        }
        for (const uint32_t slot : translated.ps_sampler_slots) {
            tex(slot < state.pixel_texture_addresses.size() ? state.pixel_texture_addresses[slot] : 0);
        }
        out = k.digest();
        return true;
    }
    void prep_draw_profile(const Gx2State& state, const LatteTranslation& translated) {
        prepdraw::Digest d;
        if (prep_draw_key(state, translated, d)) prep_draw_.probe(d, swap_count_);
    }

    // pm-prepdraw stage 1: one prepared record = the decoded geometry of a draw
    // (stream views + rebased triangle list) and the source spans it was
    // decoded from. Never uniforms, targets or state.
    struct PrepRecord {
        bool built{};
        uint8_t stale{};
        uint32_t max_index{}, range_first{};
        std::vector<SplashGpu::VertexStream> streams;  // view set, data empty
        std::shared_ptr<const std::vector<uint32_t>> indices;
        std::vector<std::pair<drawprep::StreamKey, uint64_t>> spans;
        size_t bytes{};
    };
    // Reuse is supported in one configuration only (design 3.1); diagnostics
    // keep the legacy path. Decided once, one log line.
    bool prep_reuse_allowed() {
        static const bool ok = [this] {
            const char* why = nullptr;
            if (snapshot_async()) why = "async render";
            else if (!vtx_range_on_ || !vtx_cache_on_ || !vtx_cache_fast_on_ || !shader_memo_on_)
                why = "needs VTX_RANGE + VTX_CACHE + VTX_CACHE_FAST + SHADER_MEMO";
            else if (instancing_on())
                why = "NWIIU_INSTANCING";
            else {
                for (const char* k : {"NWIIU_VISUAL_TRACE", "NWIIU_GPU_DRAW_TRACE", "NWIIU_RENDER_TRACE",
                                      "NWIIU_TARGET_DUMP", "NWIIU_DRAW_INPUT_DUMP", "NWIIU_VTX_CACHE_VERIFY",
                                      "NWIIU_RECT_DUMP", "NWIIU_FRAG_DUMP"}) {
                    if (std::getenv(k) != nullptr) { why = k; break; }
                }
            }
            if (why != nullptr) std::fprintf(stderr, "PREP-DRAW disabled: %s\n", why);
            else std::fprintf(stderr, "PREP-DRAW reuse mode=%s budget_mb=%zu\n",
                              prep_draw_mode_ == prepdraw::Mode::Verify ? "verify" : "1",
                              prep_draw_budget_ >> 20);
            return why == nullptr;
        }();
        return ok;
    }
    bool prep_spans_current(const PrepRecord& r) {
        for (const auto& [key, sig] : r.spans) {
            const bool fresh = stream_cache_.is_dynamic(key);
            if (stream_cache_.span_signature(mem_, key, swap_count_, fresh) != sig) return false;
        }
        return true;
    }

    // NWIIU_PREP_STATS=1: one stderr line per 150 swaps with the B gates'
    // counters (decoded vs legacy vertex counts, memo/cache hit rates).
    void prep_stats_tick(const Gx2State&) {
        ++prep_draws_;
        if (swap_count_ - prep_stats_swap_ < 150 ||
            NWII_CACHED_GETENV("NWIIU_PREP_STATS") == nullptr) {
            return;
        }
        prep_stats_swap_ = swap_count_;
        const auto& c = stream_cache_.stats();
        const auto& m = shader_memo_.stats();
        std::fprintf(
            stderr,
            "PREP-STATS swap=%llu draws=%llu fallback=%llu verts_decoded=%llu "
            "verts_legacy=%llu cache_hit=%llu cache_miss=%llu cache_stale=%llu "
            "cache_entries=%zu cache_bytes=%zu memo_hit=%llu memo_rehash=%llu "
            "memo_inval=%llu cache_inval=%llu cache_evict=%llu unbounded_inv=%llu "
            "span_hash=%llu span_memo=%llu ms_shader_hash=%.1f ms_stream_prep=%.1f\n",
            static_cast<unsigned long long>(swap_count_),
            static_cast<unsigned long long>(prep_draws_),
            static_cast<unsigned long long>(prep_fallback_draws_),
            static_cast<unsigned long long>(prep_verts_decoded_),
            static_cast<unsigned long long>(prep_verts_legacy_),
            static_cast<unsigned long long>(c.hits),
            static_cast<unsigned long long>(c.misses),
            static_cast<unsigned long long>(c.stale), stream_cache_.size(),
            stream_cache_.bytes(), static_cast<unsigned long long>(m.hits),
            static_cast<unsigned long long>(m.rehashes),
            static_cast<unsigned long long>(m.invalidated),
            static_cast<unsigned long long>(c.invalidated),
            static_cast<unsigned long long>(c.evicted),
            static_cast<unsigned long long>(prep_unbounded_invalidates_),
            static_cast<unsigned long long>(c.span_hashes),
            static_cast<unsigned long long>(c.span_memo_hits),
            prep_ns_shader_ / 1e6, prep_ns_streams_ / 1e6);
    }

    // GX2Invalidate calls since the last draw -> memo / cache invalidation by
    // range (shader bit -> memo, attribute bit -> stream cache).
    void prep_drain_invalidates(const Gx2State& state) {
        if (!shader_memo_on_ && !vtx_cache_on_) {
            return;
        }
        if (prep_stats_on_ && prep_inv_logged_ < 80 &&
            prep_seen_invalidates_ != state.invalidate_seq) {
            for (uint64_t i = prep_seen_invalidates_;
                 i < state.invalidate_seq && prep_inv_logged_ < 80; ++i) {
                const auto& r = state.invalidate_ring[i % state.invalidate_ring.size()];
                if (swap_count_ >= 4460) {
                    std::fprintf(stderr, "PREP-INV swap=%llu draw=%llu mode=%X buf=%08X size=%X\n",
                                 static_cast<unsigned long long>(swap_count_),
                                 static_cast<unsigned long long>(state.draw_count),
                                 r.mode, r.buffer, r.size);
                    ++prep_inv_logged_;
                }
            }
        }
        drawprep::drain_invalidates(
            prep_seen_invalidates_, state.invalidate_seq,
            state.invalidate_ring,
            [&](uint32_t mode, uint32_t begin, uint32_t end) {
                if ((mode & 0x8u) != 0) {
                    shader_memo_.invalidate_range(begin, end);
                }
                if ((mode & 0x1u) != 0) {
                    stream_cache_.invalidate_range(begin, end);
                }
            },
            [&](uint32_t mode) {
                if ((mode & 0x8u) != 0) {
                    shader_memo_.invalidate_all();
                }
                if ((mode & 0x1u) != 0) {
                    stream_cache_.invalidate_all();
                }
            },
            [&](uint32_t mode) {
                if ((mode & 0x9u) != 0) {
                    ++prep_unbounded_invalidates_;
                }
            });
    }

    // pmspeed: in-memory translation memo size. Default 512 (legacy). Color
    // Splash draws ~500+ distinct programs per frame; over the cap every draw
    // re-reads its translation from the disk cache (10 % of the main thread).
    // NWIIU_TRANSLATION_CAP=<n> raises it (default off = 512).
    static size_t translation_cap() {
        static const size_t cap = [] {
            return drawprep::parse_translation_cap(
                NWII_CACHED_GETENV("NWIIU_TRANSLATION_CAP"));
        }();
        return cap;
    }

    const LatteTranslation& cached_shader(const Gx2State& state) {
        prep_drain_invalidates(state);
        const uint64_t content = shader_content_hash(state);
        current_shader_hash_ = content;
        const auto key = std::tuple{
            state.vertex_shader_address, state.pixel_shader_address,
            state.fetch_shader_address, content};
        return *drawprep::memo_get_capped(
            shader_translations_, key, translation_cap(), uncached_shader_,
            [&]() -> SharedTranslation {
                framecost::Scope miss_cost(framecost::XlateMiss);
                // pmspike NWIIU_SHADER_CONTENT_MEMO=1: the same shader bytes
                // at new descriptor addresses (scene loads) reuse the
                // translation instead of a disk-cache load / translate. The
                // content hash covers both programs' registers and bytes, the
                // fetch shader and the cube mask = everything translate reads.
                // The memo shares the stored translation (csshaderlist task 4).
                if (shader_content_memo_on()) {
                    const bool stored = shader_content_memo_.count(content) != 0;
                    const auto t = drawprep::content_memo_get_shared(
                        shader_content_memo_, content, kShaderContentMemoCap,
                        [&] {
                            framecost::Scope disk_cost(framecost::XlateDisk);
                            return translate_shader(state);
                        });
                    // NWIIU_SHADER_CONTENT_MEMO_VERIFY=1: every memo hit is
                    // translated again and compared field by field.
                    static const bool verify =
                        NWII_CACHED_GETENV("NWIIU_SHADER_CONTENT_MEMO_VERIFY") != nullptr;
                    if (verify && stored) {
                        static uint64_t checked = 0, bad = 0;
                        const auto fresh = translate_shader(state);
                        const bool same = fresh == *t;
                        const int spirv_same = fresh.vertex_spirv == t->vertex_spirv &&
                                               fresh.fragment_spirv == t->fragment_spirv;
                        // bit per differing field (declaration order of LatteTranslation)
                        const unsigned diff =
                            (fresh.vertex_spirv != t->vertex_spirv) << 0 |
                            (fresh.fragment_spirv != t->fragment_spirv) << 1 |
                            (fresh.vertex_inputs != t->vertex_inputs) << 2 |
                            (fresh.vs_sampler_slots != t->vs_sampler_slots) << 3 |
                            (fresh.ps_sampler_slots != t->ps_sampler_slots) << 4 |
                            (fresh.vertex_uniform_blocks != t->vertex_uniform_blocks) << 5 |
                            (fresh.fragment_uniform_blocks != t->fragment_uniform_blocks) << 6 |
                            (fresh.vertex_fetch_blocks != t->vertex_fetch_blocks) << 7 |
                            (fresh.fragment_fetch_blocks != t->fragment_fetch_blocks) << 8 |
                            (fresh.cache_key != t->cache_key) << 9 |
                            (fresh.vertex_glsl != t->vertex_glsl) << 10 |
                            (fresh.fragment_glsl != t->fragment_glsl) << 11;
                        ++checked;
                        bad += !same;
                        if (!same || (checked & (checked - 1)) == 0) {
                            std::fprintf(stderr,
                                         "SHADER-CMEMO-VERIFY checked=%llu mismatched=%llu "
                                         "vs=%08X ps=%08X fs=%08X same=%d spirv_same=%d diff=%03X\n",
                                         static_cast<unsigned long long>(checked),
                                         static_cast<unsigned long long>(bad),
                                         state.vertex_shader_address, state.pixel_shader_address,
                                         state.fetch_shader_address, same ? 1 : 0, spirv_same, diff);
                        }
                    }
                    return t;
                }
                framecost::Scope disk_cost(framecost::XlateDisk);
                return std::make_shared<const LatteTranslation>(translate_shader(state));
            });
    }
    static bool shader_content_memo_on() {
        static const bool on = [] {
            const char* v = NWII_CACHED_GETENV("NWIIU_SHADER_CONTENT_MEMO");
            return v != nullptr && v[0] != '\0' && v[0] != '0';  // =0 opts out of the profile
        }();
        return on;
    }
    static constexpr size_t kShaderContentMemoCap = 8192;

    // pmasync (NWIIU_SHADER_ASYNC=1): a memo miss queues the translation on
    // the worker pool and returns nullptr (the caller skips the draw); the
    // finished translation is adopted into the memo on a later call. Gate off
    // = cached_shader() unchanged, never nullptr.
    const LatteTranslation* cached_shader_or_null(const Gx2State& state) {
        // The sync path caps the memo at 512 and re-translates beyond it; a
        // cold run passes that, so async keeps a larger memo (no in-line
        // translate at the cap).
        constexpr size_t kAsyncMemoCap = 4096;
        if (!shader_async::enabled()) {
            return &cached_shader(state);
        }
        const uint64_t content = shader_content_hash(state);
        current_shader_hash_ = content;
        const auto key = std::tuple{
            state.vertex_shader_address, state.pixel_shader_address,
            state.fetch_shader_address, content};
        if (const auto found = shader_translations_.find(key);
            found != shader_translations_.end()) {
            return found->second.get();
        }
        const auto adopt = [&]() -> const LatteTranslation* {
            std::lock_guard lock(ready_translations_mutex_);
            const auto ready = ready_translations_.find(key);
            if (ready == ready_translations_.end()) {
                return nullptr;
            }
            const LatteTranslation* result;
            auto adopted = std::make_shared<const LatteTranslation>(std::move(ready->second));
            if (shader_translations_.size() >= kAsyncMemoCap) {
                uncached_shader_ = std::move(adopted);
                result = uncached_shader_.get();
            } else {
                result = shader_translations_.emplace(key, std::move(adopted)).first->second.get();
            }
            ready_translations_.erase(ready);
            return result;
        };
        if (const auto* hit = adopt()) {
            return hit;
        }
        if (shader_translations_.size() >= kAsyncMemoCap) {
            return &cached_shader(state);
        }
        // wwhd3 NWIIU_SHADER_ASYNC_DISK_HIT: a disk-cache hit is adopted in-line
        // (bounded per swap); a miss falls through to the queue unchanged.
        if (async_disk_hit_budget_ != 0 &&
            async_disk_hit_swap_.take(swap_count_, async_disk_hit_budget_)) {
            if (auto* cache = shcache::ShaderCache::instance(); cache != nullptr) {
                const auto owned = read_shader_input(state);
                LatteTranslation loaded;
                if (cache->load_hit(owned.view(), loaded)) {
                    shader_async::queue().note_disk_hit();
                    return shader_translations_
                        .emplace(key, std::make_shared<const LatteTranslation>(std::move(loaded)))
                        .first->second.get();
                }
            }
        }
        const shader_async::Key akey{
            shader_async::kKindTranslate,
            static_cast<uint64_t>(state.vertex_shader_address) |
                static_cast<uint64_t>(state.pixel_shader_address) << 32,
            state.fetch_shader_address, content, 0};
        auto owned = std::make_shared<OwnedShaderInput>(read_shader_input(state));
        const uint32_t pixel_address = state.pixel_shader_address;
        auto job = [this, key, owned, pixel_address] {
            progress::t_replay_thread = true;  // not a render-thread stall
            glsl_dump_ps(pixel_address, owned->view());
            auto translated = translate_input(owned->view());
            std::lock_guard lock(ready_translations_mutex_);
            ready_translations_.emplace(key, std::move(translated));
        };
        const auto probe = [&] {
            std::lock_guard lock(ready_translations_mutex_);
            return ready_translations_.count(key) != 0;
        };
        switch (shader_async::queue().request(akey, std::move(job), probe)) {
        case shader_async::Verdict::skip:
            return nullptr;
        case shader_async::Verdict::ready:
            if (const auto* hit = adopt()) {
                return hit;
            }
            break;
        case shader_async::Verdict::inline_build:
            break;
        }
        return &cached_shader(state);  // skip cap: translate in-line
    }

    static std::pair<SDL_GPUVertexElementFormat, uint32_t>
    gpu_vertex_format(uint32_t format) {
        switch (format) {
        case 13:
        case 14: return {SDL_GPU_VERTEXELEMENTFORMAT_FLOAT, 1};
        case 29:
        case 30: return {SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, 2};
        case 47:
        case 48: return {SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, 3};
        case 34:
        case 35: return {SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 4};
        default:
            throw std::runtime_error("unsupported GPU vertex format " +
                                     std::to_string(format));
        }
    }

    static void note_primitive_skip(uint32_t mode) {
        static std::array<uint64_t, 256> skipped{};
        if (skipped[mode & 0xFF]++ == 0) {
            std::fprintf(stderr,
                         "PRIM-SKIP mode=%u: no triangle-list form, draws of "
                         "this primitive mode are skipped\n",
                         mode);
        }
    }

    bool gpu_draw(const Gx2State& state, SDL_Texture* software_target) {
        CostScope cost(render_timing_ ? &render_cost_.draw_ns : nullptr);
        const bool color_writes = gx2_color_writes_enabled(state.cb_color_control);
        const uint32_t target_mask = color_writes ? state.cb_target_mask : 0;
        if (!color_writes && (!raster_on_ || !gpu_->depth_supported())) {
            return true;
        }
        // pmvisual NWIIU_SKIP_MASKED=1: a draw whose CB_TARGET_MASK is 0 writes
        // no colour (the game's depth-only pre-pass). Without RASTER_STATE there
        // is no depth attachment and no colour write mask, so such a draw would
        // paint its (depth, 0, 0, 1) output into the scene colour target (the red
        // cast of the harbour / title-loop floor). Nothing to draw.
        static const bool skip_masked =
            NWII_CACHED_GETENV("NWIIU_SKIP_MASKED") != nullptr;
        if (skip_masked && !raster_on_ && state.cb_target_mask == 0) {
            return true;
        }
        if (!drawprep::triangle_expandable(state.last_draw.mode) &&
            !draws_lines(state.last_draw.mode)) {
            // tphd: points / lines (Twilight Princess HD draws a line strip
            // at boot) have no triangle-list form; skip the draw (also on the
            // software path) instead of aborting the run. NWIIU_PRIM_LINES
            // draws the line modes with a line-list pipeline.
            note_primitive_skip(state.last_draw.mode);
            return true;
        }
        const auto fallback = [&](std::string_view reason,
                                  uint32_t input_buffer = UINT32_MAX) {
            // stage 2d: the software path reads whole buffers; this pair's
            // later draws are copied as stage 2c
            if (live_snap_level_ >= 2 && current_live_ != nullptr) live_use_mark_full(state);
            if (flightrec::on()) {
                flightrec::note_fallback(std::string(reason).c_str(),
                                         state.draw_count);
            }
            if (NWII_CACHED_GETENV("NWIIU_GPU_FALLBACK_TRACE") != nullptr) {
                static uint32_t reports = 0;
                if (reports++ < 128) {
                    std::fprintf(
                        stderr,
                        "GPU-FALLBACK-REASON draw#%llu reason=%.*s "
                        "vs=%08X ps=%08X fs=%08X mode=%u count=%u "
                        "input=%u source=%u/%08X+%u/%u attr0=%u/%08X+%u/%u\n",
                        static_cast<unsigned long long>(state.draw_count),
                        static_cast<int>(reason.size()), reason.data(),
                        state.vertex_shader_address,
                        state.pixel_shader_address,
                        state.fetch_shader_address, state.last_draw.mode,
                        state.last_draw.count, input_buffer,
                        input_buffer < state.attribute_buffers.size()
                            ? state.attribute_buffers[input_buffer].valid
                            : 0,
                        input_buffer < state.attribute_buffers.size()
                            ? state.attribute_buffers[input_buffer].address
                            : 0,
                        input_buffer < state.attribute_buffers.size()
                            ? state.attribute_buffers[input_buffer].size
                            : 0,
                        input_buffer < state.attribute_buffers.size()
                            ? state.attribute_buffers[input_buffer].stride
                            : 0,
                        state.attribute_buffers[0].valid,
                        state.attribute_buffers[0].address,
                        state.attribute_buffers[0].size,
                        state.attribute_buffers[0].stride);
                }
            }
            return false;
        };
        if (state.vertex_shader_address == 0 ||
            state.pixel_shader_address == 0 ||
            state.fetch_shader_address == 0) {
            return fallback("missing-shader-address");
        }
        if (const char* skip = NWII_CACHED_GETENV("NWIIU_GPU_SKIP_SHADER");
            skip != nullptr) {
            const uint32_t address =
                static_cast<uint32_t>(std::strtoul(skip, nullptr, 16));
            if (state.vertex_shader_address == address ||
                state.pixel_shader_address == address) {
                return fallback("shader-disabled-by-environment");
            }
        }
        const LatteTranslation* translated_ptr{};
        try {
            {
                framecost::Scope cost(framecost::Translate);
                translated_ptr = cached_shader_or_null(state);
            }
            if (translated_ptr == nullptr) {
                return true;  // NWIIU_SHADER_ASYNC: translating, skip the draw
            }
        } catch (const std::exception& error) {
            if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr &&
                state.draw_count <= 40) {
                std::fprintf(stderr, "GPU-FALLBACK draw#%llu %s\n",
                             static_cast<unsigned long long>(state.draw_count),
                             error.what());
                const uint32_t address = state.vertex_shader_address;
                const uint32_t size = mem_.read32(address + 0xD0, 0);
                const uint32_t data = mem_.read32(address + 0xD4, 0);
                std::fprintf(stderr,
                             "GPU-VS-DATA shader=%08X size=%08X data=%08X bytes=",
                             address, size, data);
                for (uint32_t i = 0; i < 16 && i < size; ++i) {
                    std::fprintf(stderr, "%02X",
                                 mem_.read8(data + i, 0));
                }
                std::fputc('\n', stderr);
                static bool shader_dumped = false;
                if (!shader_dumped) {
                    shader_dumped = true;
                    std::vector<uint8_t> bytes(size);
                    mem_.read_bytes(data, bytes, 0);
                    std::ofstream dump("/tmp/colorsplash-vs.bin",
                                       std::ios::binary);
                    dump.write(reinterpret_cast<const char*>(bytes.data()),
                               static_cast<std::streamsize>(bytes.size()));
                }
            }
            return fallback(error.what());
        }
        const LatteTranslation& translated = *translated_ptr;
        if (live_snap_level_ >= 2 && current_live_ != nullptr) live_use_publish(state, translated);
        if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr &&
            state.draw_count <= 40) {
            std::fprintf(
                stderr,
                "GPU-DRAW draw#%llu vs=%08X ps=%08X fs=%08X inputs=%zu "
                "samplers=%zu\n",
                static_cast<unsigned long long>(state.draw_count),
                state.vertex_shader_address, state.pixel_shader_address,
                state.fetch_shader_address, translated.vertex_inputs.size(),
                translated.ps_sampler_slots.size());
        }

        // NWIIU_VTX_RANGE=1: indices read once (min/max in the same pass), only
        // vertices [min_index, max_index] decoded, triangles rebased by
        // min_index. Falls back to the legacy whole-buffer path for a
        // pathological range.
        // pm-prepdraw stage 1 (NWIIU_PREP_DRAW=1|verify): look the draw up by
        // content. A hit with current source spans skips index read, stream
        // decode and triangle expansion (=1); verify also runs them and compares.
        PrepRecord* prep_rec = nullptr;
        prepdraw::Table<PrepRecord>::Entry* prep_entry = nullptr;
        bool prep_build = false;
        prepdraw::Digest prep_digest;
        const bool prep_reuse = (prep_draw_mode_ == prepdraw::Mode::Reuse ||
                                 prep_draw_mode_ == prepdraw::Mode::Verify) &&
                                prep_reuse_allowed();
        if (prep_reuse) {
            auto& st = prep_draw_.stats();
            if (prep_draw_key(state, translated, prep_digest) &&
                prep_blacklist_.count(prep_digest.a ^ prep_digest.b) == 0) {
                prepdraw::Table<PrepRecord>::Entry* entry = nullptr;
                const auto probe = prep_draw_.probe(prep_digest, swap_count_, &entry);
                prep_entry = entry;
                if (entry != nullptr && entry->payload.built) {
                    if (prep_spans_current(entry->payload)) {
                        prep_rec = &entry->payload;
                    } else {
                        ++st.stale;
                        const uint64_t tag = prep_digest.a ^ prep_digest.b;
                        if (++prep_stale_counts_[tag] >= 3) {
                            if (prep_blacklist_.size() >= 4096) prep_blacklist_.clear();
                            prep_blacklist_.insert(tag);
                        }
                        prep_draw_bytes_ -= entry->payload.bytes;
                        entry->payload = PrepRecord{};  // rebuilt below from the legacy path
                        prep_build = true;
                    }
                } else if (entry != nullptr && probe != decltype(probe)::Miss) {
                    prep_build = prep_draw_bytes_ < prep_draw_budget_;
                }
            }
        }
        const bool prep_skip = prep_rec != nullptr && prep_draw_mode_ == prepdraw::Mode::Reuse;
        prep_keys_.clear();
        std::vector<uint32_t> legacy_source_indices;
        drawprep::IndexRange index_range;
        bool range_mode = false;
        if (vtx_range_on_ && !prep_skip) {
            index_range = drawprep::read_indices(
                mem_, drawprep_desc(state.last_draw), prep_source_indices_);
            range_mode = !index_range.empty &&
                         index_range.max_index - index_range.min_index <
                             drawprep::max_range_vertices;
        }
        if (range_mode || vtx_cache_on_ || shader_memo_on_) {
            prep_stats_tick(state);
        }
        if (prep_draw_mode_ == prepdraw::Mode::Profile) {
            prep_draw_profile(state, translated);
        }
        if (!range_mode && !prep_skip) {
            legacy_source_indices = draw_indices(state.last_draw);
            if (vtx_range_on_) {
                ++prep_fallback_draws_;
            }
        }
        const std::vector<uint32_t>& source_indices =
            range_mode ? prep_source_indices_ : legacy_source_indices;
        uint32_t max_index = source_indices.empty()
                                       ? 0
                                       : (range_mode
                                              ? index_range.max_index
                                              : *std::max_element(
                                                    source_indices.begin(),
                                                    source_indices.end()));
        uint32_t range_first = range_mode ? index_range.min_index : 0;
        if (prep_skip) {
            max_index = prep_rec->max_index;
            range_first = prep_rec->range_first;
        }
        std::vector<SplashGpu::VertexStream> streams;
        streams.reserve(translated.vertex_inputs.size());
        const auto& rates = instance_fetch_on() ? fetch_rates(state)
                                                : no_fetch_rates();
        for (const auto& input : prep_skip ? no_vertex_inputs() : translated.vertex_inputs) {
            if (input.buffer >= state.attribute_buffers.size()) {
                return fallback("vertex-input-buffer-index-out-of-range");
            }
            auto source = state.attribute_buffers[input.buffer];
            // pmstreak NWIIU_INSTANCE_FETCH=1: an instance-rate input reads
            // instance 0's element for every vertex (the renderer draws one
            // instance), not element[vertex] of the instance buffer, which
            // stretched Color Splash effect quads into screen-wide beams.
            if (instance_rate_input(rates, input.semantic)) {
                source.stride = 0;
            }
            if (!source.valid) {
                return fallback("vertex-input-buffer-invalid", input.buffer);
            }
            if (source.stride == 0 && max_index >= 1000000) {
                return fallback("constant-attribute-index-too-large", input.buffer);
            }
            // 15 = 16_16 and 31 = 16_16_16_16 (integer, norm/scaled per
            // num_format; Color Splash UI quads), expanded to float4 below.
            // 1 = 8 (single unorm/uint/scaled byte, read by the narrow path
            // as a one-component attribute).
            const bool narrow = input.data_format == 1 ||
                                input.data_format == 25 ||
                                input.data_format == 32 ||
                                input.data_format == 16 ||
                                input.data_format == 26 ||
                                input.data_format == 7 ||
                                input.data_format == 15 ||
                                input.data_format == 31;
            const uint32_t narrow_n =
                input.data_format == 1
                    ? 1u
                : (input.data_format == 16 || input.data_format == 7 ||
                   input.data_format == 15)
                    ? 2u
                    : 4u;
            if (!narrow && input.data_format != 13 && input.data_format != 14 &&
                input.data_format != 29 && input.data_format != 30 &&
                input.data_format != 47 && input.data_format != 48 &&
                input.data_format != 34 && input.data_format != 35) {
                // Not expressible on the GPU path: use the software fallback
                // instead of aborting the whole run.
                return fallback("unsupported-vertex-format",
                                input.data_format);
            }
            const auto [format, components] =
                narrow ? std::pair{SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 4u}
                       : gpu_vertex_format(input.data_format);
            const uint32_t vertices = source.stride == 0
                                          ? max_index + 1
                                          : source.size / source.stride;
            SplashGpu::VertexStream stream{
                input.semantic, format, components * 4, {}};
            if (range_mode || vtx_cache_on_) {
                const auto prep_t0 = prep_clock();
                struct PrepTimer {
                    SplashRenderer* self;
                    std::chrono::steady_clock::time_point t0;
                    ~PrepTimer() { self->prep_ns_streams_ += self->prep_since(t0); }
                } prep_timer{this, prep_t0};
                // VTX_CACHE alone: whole bound buffer through the fast kernels
                // (legacy extent), cached by raw-byte signature.
                const uint32_t range_count =
                    range_mode ? max_index - range_first + 1 : vertices;
                const drawprep::InputFmt fmt{input.data_format, input.offset,
                                             input.endian, input.num_format,
                                             input.is_signed,
                                             vtx_int_on_ &&
                                                 vertex_attr_is_int(true, input.num_format)};
                const uint32_t available =
                    source.stride == 0 ? 0u : source.size / source.stride;
                const uint32_t stream_first = range_mode ? range_first : 0u;
                prep_verts_legacy_ += vertices;
                prep_verts_decoded_ += range_count;
                const auto decode_into = [&](std::vector<uint8_t>& out) {
                    out.assign(static_cast<size_t>(range_count) * stream.pitch,
                               0);
                    drawprep::decode_vertices(mem_, fmt, source.address,
                                              source.stride, available,
                                              stream_first, range_count,
                                              out.data());
                };
                if (vtx_cache_on_) {
                    const drawprep::StreamKey key{
                        source.address, source.stride, input.offset,
                        input.data_format, input.endian, input.num_format,
                        input.is_signed ? 1u : 0u, stream_first, range_count,
                        available};
                    if (prep_build || prep_rec != nullptr) prep_keys_.push_back(key);
                    const auto signature = [&](bool fresh = true) {
                        if (vtx_cache_fast_on_) {
                            return stream_cache_.span_signature(
                                mem_, key, swap_count_, fresh);
                        }
                        return drawprep::raw_stream_signature(mem_, key);
                    };
                    if (vtx_view_on_) {
                        if (auto hit = stream_cache_.find_shared(
                                key, swap_count_, signature)) {
                            stream.view = std::move(hit);
                        } else {
                            auto fresh = std::make_shared<std::vector<uint8_t>>();
                            decode_into(*fresh);
                            std::shared_ptr<const std::vector<uint8_t>> shared =
                                std::move(fresh);
                            stream_cache_.insert_shared(key, shared, signature(),
                                                        swap_count_);
                            stream.view = std::move(shared);
                        }
                    } else if (const auto* hit = stream_cache_.find(
                                   key, swap_count_, signature)) {
                        stream.data = *hit;
                    } else {
                        decode_into(stream.data);
                        stream_cache_.insert(key, stream.data, signature(),
                                             swap_count_);
                    }
                } else {
                    decode_into(stream.data);
                }
                streams.push_back(std::move(stream));
                continue;
            }
            stream.data.resize(static_cast<size_t>(vertices) *
                               stream.pitch);
            if (narrow) {
                // 16_16_16_16_FLOAT (32) and 8_8_8_8 (26) attributes,
                // expanded to float4 on the CPU.
                const auto half_to_float = [](uint16_t h) {
                    const uint32_t sign = (h >> 15) & 1u;
                    uint32_t exponent = (h >> 10) & 0x1Fu;
                    uint32_t mantissa = h & 0x3FFu;
                    float value;
                    if (exponent == 0) {
                        value = std::ldexp(static_cast<float>(mantissa),
                                           -24);
                    } else if (exponent == 31) {
                        value = mantissa ? std::numeric_limits<float>::quiet_NaN()
                                         : std::numeric_limits<float>::infinity();
                    } else {
                        value = std::ldexp(
                            static_cast<float>(mantissa | 0x400u),
                            static_cast<int>(exponent) - 25);
                    }
                    return sign ? -value : value;
                };
                for (uint32_t vertex = 0; vertex < vertices; ++vertex) {
                    const uint32_t base = source.address +
                                          vertex * source.stride + input.offset;
                    for (uint32_t component = 0; component < 4; ++component) {
                        float value = component == 3 ? 1.0f : 0.0f;
                        if (component >= narrow_n) {
                        } else if (input.data_format == 25) {
                            const uint32_t packed = decode_latte_vertex_word(
                                mem_.read32(base, 0), input.endian);
                            const uint32_t bits = component == 3 ? 2u : 10u;
                            const uint32_t shift = component * 10u;
                            const uint32_t mask = (1u << bits) - 1u;
                            const uint32_t raw = (packed >> shift) & mask;
                            const int32_t signed_value =
                                static_cast<int32_t>(raw ^ (1u << (bits - 1))) -
                                static_cast<int32_t>(1u << (bits - 1));
                            value = input.is_signed
                                ? (input.num_format == 0
                                       ? std::max(-1.0f, static_cast<float>(signed_value) /
                                                             static_cast<float>((1u << (bits - 1)) - 1u))
                                       : static_cast<float>(signed_value))
                                : (input.num_format == 0
                                       ? static_cast<float>(raw) / static_cast<float>(mask)
                                       : static_cast<float>(raw));
                        } else if (input.data_format == 32 ||
                                   input.data_format == 16) {
                            value = half_to_float(
                                mem_.read16(base + component * 2, 0));
                        } else if (input.data_format == 15 ||
                                   input.data_format == 31) {
                            const uint16_t raw =
                                mem_.read16(base + component * 2, 0);
                            if (input.num_format == 0) {
                                value = input.is_signed
                                            ? std::max(-1.0f,
                                                       static_cast<int16_t>(raw) / 32767.0f)
                                            : raw / 65535.0f;
                            } else {
                                value = input.is_signed
                                            ? static_cast<float>(static_cast<int16_t>(raw))
                                            : static_cast<float>(raw);
                            }
                        } else {
                            const uint8_t b =
                                mem_.read8(base + component, 0);
                            value = input.num_format == 0
                                        ? (input.is_signed
                                               ? std::max(-1.0f,
                                                          static_cast<int8_t>(b) / 127.0f)
                                               : b / 255.0f)
                                        : (input.is_signed
                                               ? static_cast<float>(static_cast<int8_t>(b))
                                               : static_cast<float>(b));
                        }
                        if (vtx_int_on_ && component < narrow_n &&
                            vertex_attr_is_int(true, input.num_format) &&
                            input.data_format != 32 && input.data_format != 16) {
                            // integer register contents (see gx2_mrt.h)
                            const int32_t as_int = static_cast<int32_t>(value);
                            std::memcpy(&value, &as_int, 4);
                        }
                        std::memcpy(stream.data.data() +
                                        static_cast<size_t>(vertex) * stream.pitch +
                                        component * 4,
                                    &value, 4);
                    }
                }
                streams.push_back(std::move(stream));
                continue;
            }
            for (uint32_t vertex = 0; vertex < vertices; ++vertex) {
                for (uint32_t component = 0; component < components;
                     ++component) {
                    const uint32_t value = decode_latte_vertex_word(
                        mem_.read32(
                            source.address + vertex * source.stride +
                                input.offset + component * 4,
                            0),
                        input.endian);
                    std::memcpy(stream.data.data() +
                                    static_cast<size_t>(vertex) * stream.pitch +
                                    component * 4,
                                &value, 4);
                }
            }
            streams.push_back(std::move(stream));
        }
        if (NWII_CACHED_GETENV("NWIIU_GPU_DRAW_TRACE") != nullptr &&
            state.draw_count <= 20) {
            for (size_t stream_index = 0; stream_index < streams.size();
                 ++stream_index) {
                const auto& stream = streams[stream_index];
                const size_t vertices =
                    std::min<size_t>(4, stream.bytes().size() / stream.pitch);
                for (size_t vertex = 0; vertex < vertices; ++vertex) {
                    std::fprintf(stderr, "GPU-VERT draw#%llu s=%zu v=%zu",
                                 static_cast<unsigned long long>(
                                     state.draw_count),
                                 stream_index, vertex);
                    for (uint32_t component = 0;
                         component < stream.pitch / 4; ++component) {
                        float value{};
                        std::memcpy(&value,
                                    stream.bytes().data() +
                                        vertex * stream.pitch + component * 4,
                                    sizeof(value));
                        std::fprintf(stderr, " %g", value);
                    }
                    std::fputc('\n', stderr);
                }
            }
        }

        std::vector<uint32_t> indices;
        if (prep_skip) {
            // indices come from the record (indices_use below)
        } else if (range_mode) {
            drawprep::expand_primitives(state.last_draw.mode, source_indices,
                                        range_first, prep_triangles_);
            indices = prep_triangles_;
        } else if (drawprep::line_expandable(state.last_draw.mode)) {
            drawprep::expand_lines(state.last_draw.mode, source_indices, 0, indices);
        } else {
            const auto triangles =
                triangle_indices(state.last_draw.mode, source_indices);
            indices.reserve(triangles.size());
            for (const int index : triangles) {
                indices.push_back(static_cast<uint32_t>(index));
            }
        }
        // pmstreak NWIIU_INSTANCING=1 (needs INSTANCE_FETCH and VTX_RANGE): draw
        // every instance by expanding them on the CPU (drawprep::deinstance_*).
        if (instancing_on() && range_mode && state.last_draw.instances > 1 &&
            streams.size() == translated.vertex_inputs.size()) {
            const uint32_t n = state.last_draw.instances;
            const uint32_t vcount = max_index - range_first + 1;
            bool any = false;
            for (const auto& input : translated.vertex_inputs)
                any |= instance_rate_input(rates, input.semantic);
            if (any && drawprep::deinstance_fits(n, vcount, indices.size())) {
                const uint32_t count = mem_.read32(state.fetch_shader_address + 0x14, 0);
                const std::array<uint32_t, 2> custom{
                    mem_.read32(state.fetch_shader_address + 0x18, 0),
                    mem_.read32(state.fetch_shader_address + 0x1C, 0)};
                std::vector<uint32_t> divisors(streams.size(), 1);
                for (size_t i = 0; i < streams.size(); ++i) {
                    for (const auto& rate : rates) {
                        if (!rate.instance || rate.semantic != translated.vertex_inputs[i].semantic) continue;
                        const auto divisor = drawprep::instance_divisor(rate.src_sel, count, custom);
                        if (!divisor) return fallback("unsupported-instance-divisor", rate.src_sel);
                        divisors[i] = *divisor;
                    }
                }
                for (size_t i = 0; i < streams.size(); ++i) {
                    const auto& input = translated.vertex_inputs[i];
                    auto& stream = streams[i];
                    if (instance_rate_input(rates, input.semantic)) {
                        const auto& src = state.attribute_buffers[input.buffer];
                        const drawprep::InputFmt fmt{
                            input.data_format, input.offset, input.endian,
                            input.num_format, input.is_signed,
                            vtx_int_on_ && vertex_attr_is_int(true, input.num_format)};
                        const uint32_t available =
                            src.stride == 0 ? 0u : src.size / src.stride;
                        const uint32_t element_count = 1u + (n - 1u) / divisors[i];
                        std::vector<uint8_t> elements(size_t{element_count} * stream.pitch, 0);
                        drawprep::decode_vertices(mem_, fmt, src.address, src.stride,
                                                  available, 0, element_count, elements.data());
                        stream.data = drawprep::spread_instance_stream(
                            elements, stream.pitch, n, vcount, divisors[i]);
                    } else {
                        stream.data = drawprep::repeat_stream(stream.bytes(), n);
                    }
                    stream.view.reset();
                }
                drawprep::repeat_indices(indices, vcount, n);
                if (++deinstanced_draws_ <= 3 || deinstanced_draws_ % 10000 == 0) {
                    std::fprintf(stderr, "DEINSTANCE draws=%llu swap=%llu instances=%u vertices=%u\n",
                                 static_cast<unsigned long long>(deinstanced_draws_),
                                 static_cast<unsigned long long>(swap_count_), n, vcount);
                }
            }
        }
        const TargetKey output_key =
            target_key(color_surface(state.color_buffers[0].args[0]));
        // pmfix: this draw's depth attachment and active colour set, decided
        // BEFORE the samplers resolve (F1 sample_outputs_, F2 cur_depth_image_).
        cur_depth_image_ = 0;
        if (raster_on_ && gpu_->depth_supported() &&
            state.depth_buffer_address != 0) {
            const auto depth_surface = depth_view_surface(state.depth_buffer_address);
            if (depth_surface.image != 0 && depth_surface.width != 0 &&
                depth_surface.height != 0) {
                const auto decoded = decode_raster_state(
                    state.depth_stencil.args, state.stencil_mask.args,
                    state.polygon_control.args, target_mask, true);
                if (decoded.has_depth) {
                    cur_depth_image_ = depth_surface.image;
                }
            }
        }
        MrtPlan mrt_plan;
        uint32_t ps_exports = 0xFFu;
        if (mrt_active_on_) {
            ps_exports = pixel_export_mask(state);
            uint8_t bound = 0;
            for (size_t i = 0; i < state.color_buffers.size() && i < kMrtMaxTargets;
                 ++i) {
                if (state.color_buffers[i].valid &&
                    state.color_buffers[i].args[0] != 0) {
                    bound |= static_cast<uint8_t>(1u << i);
                }
            }
            mrt_plan = plan_mrt(bound, static_cast<uint8_t>(ps_exports),
                                target_mask);
            sample_outputs_.clear();
            // An attached texture still needs a snapshot for sampling when
            // its write mask is zero. Slot 0 is always attached by the host.
            sample_outputs_.push_back(output_key);
            for (unsigned i = 1; i < mrt_plan.count; ++i) {
                if ((bound >> i) & 1u) {
                    sample_outputs_.push_back(
                        target_key(surface(state.color_buffers[i].args[0])));
                }
            }
            // depth-only draw without a depth attachment draws nothing
            if (mrt_plan.active == 0 && !raster_on_) {
                return true;
            }
        } else if (visual_trace_active()) {
            ps_exports = pixel_export_mask(state);
        }
        std::vector<SampleTag> sample_tags;
        std::vector<SplashGpu::Texture> vertex_sampled;
        vertex_sampled.reserve(translated.vs_sampler_slots.size());
        for (const uint32_t slot : translated.vs_sampler_slots) {
            if (slot >= state.vertex_texture_addresses.size() ||
                state.vertex_texture_addresses[slot] == 0) {
                return fallback("vertex-sampler-address-missing");
            }
            try {
                vertex_sampled.push_back(gpu_sampled_texture(
                    state.vertex_texture_addresses[slot], &output_key));
            } catch (const std::exception& error) {
                if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr) {
                    std::fprintf(stderr,
                                 "GPU-FALLBACK draw#%llu VS slot=%u %s\n",
                                 static_cast<unsigned long long>(state.draw_count),
                                 slot, error.what());
                }
                return fallback(error.what());
            }
        }
        std::vector<SplashGpu::Texture> sampled;
        sampled.reserve(translated.ps_sampler_slots.size());
        for (const uint32_t slot : translated.ps_sampler_slots) {
            if (slot >= state.pixel_texture_addresses.size() ||
                state.pixel_texture_addresses[slot] == 0) {
                return fallback("pixel-sampler-address-missing");
            }
            try {
                sampled.push_back(gpu_sampled_texture(
                    state.pixel_texture_addresses[slot], &output_key,
                    slot < state.pixel_sampler_addresses.size()
                        ? state.pixel_sampler_addresses[slot]
                        : 0u));
                sample_tags.push_back(
                    {slot, last_sample_src_,
                     surface(state.pixel_texture_addresses[slot]).image});
            } catch (const std::exception& error) {
                if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr) {
                    const auto value =
                        surface(state.pixel_texture_addresses[slot]);
                    std::fprintf(
                        stderr,
                        "GPU-FALLBACK draw#%llu slot=%u descriptor=%08X "
                        "image=%08X %ux%u pitch=%u size=%u fmt=%X mode=%u %s\n",
                        static_cast<unsigned long long>(state.draw_count),
                        slot, state.pixel_texture_addresses[slot], value.image,
                        value.width, value.height, value.pitch, value.image_size,
                        value.format, value.mode, error.what());
                }
                return fallback(error.what());
            }
        }
        if (NWII_CACHED_GETENV("NWIIU_GPU_DRAW_TRACE") != nullptr &&
            state.draw_count >= 15 && state.draw_count <= 19) {
            for (size_t index = 0; index < sampled.size(); ++index) {
                const auto pixels = gpu_->download(sampled[index]);
                uint8_t max_rgb = 0;
                uint8_t max_alpha = 0;
                size_t colored = 0;
                uint64_t rgb_sum = 0;
                for (size_t offset = 0; offset < pixels.size(); offset += 4) {
                    const auto rgb = std::max(
                        pixels[offset],
                        std::max(pixels[offset + 1], pixels[offset + 2]));
                    max_rgb = std::max(max_rgb, rgb);
                    max_alpha = std::max(max_alpha, pixels[offset + 3]);
                    colored += rgb != 0;
                    rgb_sum += rgb;
                }
                const auto slot = translated.ps_sampler_slots[index];
                const auto descriptor = state.pixel_texture_addresses[slot];
                const auto value = surface(descriptor);
                std::fprintf(
                    stderr,
                    "GPU-SAMPLE draw#%llu index=%zu slot=%u descriptor=%08X "
                    "image=%08X %ux%u rgb=%u alpha=%u colored=%zu mean=%llu "
                    "first=%u,%u,%u,%u\n",
                    static_cast<unsigned long long>(state.draw_count), index,
                    slot, descriptor, value.image, sampled[index].width,
                    sampled[index].height, max_rgb, max_alpha, colored,
                    static_cast<unsigned long long>(
                        rgb_sum / (pixels.size() / 4)),
                    pixels[0], pixels[1], pixels[2], pixels[3]);
            }
        }
        std::vector<uint32_t> vertex_uniforms;
        std::vector<uint32_t> pixel_uniforms;
        try {
            vertex_uniforms =
                gpu_uniforms(state.vertex_uniform_registers,
                             state.vertex_uniform_blocks,
                             translated.vertex_uniform_blocks,
                             translated.vertex_fetch_blocks, "vertex");
            pixel_uniforms =
                gpu_uniforms(state.pixel_uniform_registers,
                             state.pixel_uniform_blocks,
                             translated.fragment_uniform_blocks,
                             translated.fragment_fetch_blocks, "pixel");
        } catch (const std::exception& error) {
            if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr) {
                std::fprintf(stderr, "GPU-FALLBACK draw#%llu %s\n",
                             static_cast<unsigned long long>(state.draw_count),
                             error.what());
            }
            return fallback(error.what());
        }
        if (latte_alpha_test_enabled()) {
            // pmvisual: trailing `at` vector the alpha-test shaders read.
            const bool on = state.alpha_test.valid &&
                            state.alpha_test.args[0] != 0 &&
                            state.alpha_test.args[1] <= 7 && !alpha_off_masked(state);
            if (const char* f = NWII_CACHED_GETENV("NWIIU_ALPHA_LOG_FROM"); f != nullptr) {
                const uint64_t from = std::strtoull(f, nullptr, 10);
                if (state.draw_count >= from && state.draw_count < from + 1500)
                    std::fprintf(stderr, "ALPHA-DRAW draw=%llu ps=%X mask0=%X on=%d func=%u\n",
                                 static_cast<unsigned long long>(state.draw_count),
                                 state.pixel_shader_address, state.cb_target_mask & 0xFu, on ? 1 : 0,
                                 state.alpha_test.args[1]);
            }
            if (const char* v = NWII_CACHED_GETENV("NWIIU_FRAGDEPTH_LOG"); v != nullptr && v[0] == '1') {
                // pm-silhouette: draw-time alpha-test state per PS (Cemu: pre-pass off)
                static std::mutex m;
                static std::set<std::tuple<uint32_t, int, uint32_t, uint32_t>> seen;
                std::lock_guard lock(m);
                const auto key = std::make_tuple(state.pixel_shader_address, on ? 1 : 0,
                                                 state.alpha_test.args[1], state.cb_target_mask & 0xFu);
                if (seen.size() < 256 && seen.insert(key).second)
                    std::fprintf(stderr, "ALPHA-STATE ps=%X on=%d func=%u mask0=%X\n",
                                 state.pixel_shader_address, on ? 1 : 0, state.alpha_test.args[1],
                                 state.cb_target_mask & 0xFu);
            }
            // `at` sits after c[256], b[max(1,blocks)] and the fb arrays:
            // pad to exactly that declared offset first.
            pixel_uniforms.resize(
                4u * (256u +
                      std::max<size_t>(1, translated.fragment_uniform_blocks.size()) +
                      static_cast<size_t>(kLatteFetchBlockVectors) *
                          translated.fragment_fetch_blocks.size()),
                0u);
            pixel_uniforms.insert(
                pixel_uniforms.end(),
                {std::bit_cast<uint32_t>(
                     on ? static_cast<float>(state.alpha_test.args[1] + 1u)
                        : 0.0f),
                 on ? state.alpha_test.args[2] : 0u, 0u, 0u});
        }
        if (latte_rt_comp_map_enabled()) {
            // wwhd4 NWIIU_RT_COMP_MAP: `uvec4 rsw[4]` after `at` (or after the
            // fetch blocks): the GX2 component select of every pixel slot whose
            // texture is bound straight from the GPU (render target / depth),
            // identity where the upload already applied it.
            const size_t base =
                4u * (256u + std::max<size_t>(1, translated.fragment_uniform_blocks.size()) +
                      static_cast<size_t>(kLatteFetchBlockVectors) *
                          translated.fragment_fetch_blocks.size()) +
                (latte_alpha_test_enabled() ? 4u : 0u);
            pixel_uniforms.resize(base, 0u);  // gpu_uniforms never exceeds the declared prefix
            std::array<uint32_t, kLatteRtCompMapSlots> words;
            words.fill(kLatteCompMapIdentity);
            for (const auto& tag : sample_tags) {
                if (tag.slot < kLatteRtCompMapSlots && rt_comp_map_applies(tag.source) &&
                    tag.slot < state.pixel_texture_addresses.size() &&
                    state.pixel_texture_addresses[tag.slot] != 0) {
                    words[tag.slot] = surface(state.pixel_texture_addresses[tag.slot]).component_map;
                }
            }
            pixel_uniforms.insert(pixel_uniforms.end(), words.begin(), words.end());
        }
        if (NWII_CACHED_GETENV("NWIIU_GPU_DRAW_TRACE") != nullptr &&
            state.draw_count >= (NWII_CACHED_GETENV("NWIIU_DIAG_LO") ? std::strtoull(NWII_CACHED_GETENV("NWIIU_DIAG_LO"), nullptr, 10) : 265ull) &&
            state.draw_count <= (NWII_CACHED_GETENV("NWIIU_DIAG_HI") ? std::strtoull(NWII_CACHED_GETENV("NWIIU_DIAG_HI"), nullptr, 10) : 270ull)) {
            std::fprintf(stderr,
                         "GPU-DIAG draw#%llu indexed=%u mode=%u count=%u "
                         "index_type=%u index_addr=%08X offset=%u "
                         "vs_regs=%zu vs_uniforms=%zu vs_blocks:",
                         static_cast<unsigned long long>(state.draw_count),
                         state.last_draw.indexed, state.last_draw.mode,
                         state.last_draw.count, state.last_draw.index_type,
                         state.last_draw.indices, state.last_draw.offset,
                         state.vertex_uniform_registers.size(),
                         vertex_uniforms.size());
            for (size_t block = 0;
                 block < state.vertex_uniform_blocks.size(); ++block) {
                const auto& value = state.vertex_uniform_blocks[block];
                if (value.valid) {
                    std::fprintf(stderr, " [%zu]=%08X+%u", block,
                                 value.address, value.size);
                }
            }
            std::fputc('\n', stderr);
            std::fprintf(stderr, "GPU-DIAG-INDICES draw#%llu",
                         static_cast<unsigned long long>(state.draw_count));
            for (const uint32_t index : source_indices) {
                std::fprintf(stderr, " %u", index);
            }
            std::fputc('\n', stderr);
            for (size_t vector = 0; vector < 16 &&
                                    vector * 4 + 3 < vertex_uniforms.size();
                 ++vector) {
                std::fprintf(stderr, "GPU-DIAG-VS-C draw#%llu c[%zu]=",
                             static_cast<unsigned long long>(state.draw_count),
                             vector);
                for (size_t component = 0; component < 4; ++component) {
                    std::fprintf(stderr, "%s%.8g", component ? "," : "",
                                 as_float(vertex_uniforms[vector * 4 +
                                                         component]));
                }
                std::fputc('\n', stderr);
            }
            for (size_t buffer = 0;
                 buffer < state.attribute_buffers.size(); ++buffer) {
                const auto& attribute = state.attribute_buffers[buffer];
                if (!attribute.valid) {
                    continue;
                }
                std::fprintf(stderr,
                             "GPU-DIAG-ATTR draw#%llu buffer=%zu addr=%08X "
                             "size=%u stride=%u first=",
                             static_cast<unsigned long long>(state.draw_count),
                             buffer, attribute.address, attribute.size,
                             attribute.stride);
                const uint32_t words = std::min<uint32_t>(
                    8, attribute.stride / sizeof(uint32_t));
                for (uint32_t vertex = 0; vertex < 3; ++vertex) {
                    if (vertex * attribute.stride >= attribute.size) {
                        break;
                    }
                    std::fprintf(stderr, " {v%u", vertex);
                    for (uint32_t word = 0; word < words; ++word) {
                        std::fprintf(stderr, " %08X",
                                     mem_.read32(
                                         attribute.address +
                                             vertex * attribute.stride +
                                             word * sizeof(uint32_t),
                                         0));
                    }
                    std::fputc('}', stderr);
                }
                std::fputc('\n', stderr);
            }
            for (const uint32_t slot : translated.ps_sampler_slots) {
                if (slot >= state.pixel_texture_addresses.size()) {
                    continue;
                }
                const uint32_t descriptor =
                    state.pixel_texture_addresses[slot];
                const auto texture = surface(descriptor);
                std::fprintf(
                    stderr,
                    "GPU-DIAG-TEX draw#%llu slot=%u descriptor=%08X "
                    "image=%08X %ux%u fmt=%08X pitch=%u size=%08X "
                    "mode=%u swizzle=%08X component=%08X\n",
                    static_cast<unsigned long long>(state.draw_count), slot,
                    descriptor, texture.image, texture.width, texture.height,
                    texture.format, texture.pitch, texture.image_size,
                    texture.mode, texture.swizzle, texture.component_map);
            }
            std::fprintf(stderr, "GPU-DIAG-VIEW draw#%llu viewport=",
                         static_cast<unsigned long long>(state.draw_count));
            for (const uint32_t value : state.viewport.args) {
                std::fprintf(stderr, " %08X", value);
            }
            std::fprintf(stderr, " scissor=");
            for (const uint32_t value : state.scissor.args) {
                std::fprintf(stderr, " %08X", value);
            }
            std::fputc('\n', stderr);
        }
        auto& output =
            gpu_target(state.color_buffers[0].args[0], software_target);
        if (color_writes && (!mrt_active_on_ || (mrt_plan.active & 1u) != 0)) {
            surface_cache_.on_gpu_write(
                target_key(color_surface(state.color_buffers[0].args[0])), swap_count_,
                kRoleColor);
            note_gpu_write(color_surface(state.color_buffers[0].args[0]).image, state);
        }
        if (const auto clear = pending_clears_.find(software_target);
            clear != pending_clears_.end()) {
            gpu_->clear(output, clear->second);
            pending_clears_.erase(clear);
        }
        // pmfmt: extra colour targets (MRT) and per-slot GX2 samplers.
        std::vector<SplashGpu::Texture> mrt_targets;
        if (rt_formats_on_ && mrt_active_on_) {
            // Only the active buffers are written; an inactive slot below the
            // highest active one stays attached with a zero write mask (an
            // unbound one gets a same-size placeholder), higher slots drop.
            for (unsigned i = 1; i < mrt_plan.count; ++i) {
                const auto& buffer = state.color_buffers[i];
                if (buffer.valid && buffer.args[0] != 0) {
                    mrt_targets.push_back(gpu_target_unseeded(buffer.args[0]));
                    if (((mrt_plan.active >> i) & 1u) != 0) {
                        surface_cache_.on_gpu_write(
                            target_key(color_surface(buffer.args[0])), swap_count_,
                            kRoleColor);
                        note_gpu_write(color_surface(buffer.args[0]).image, state);
                    }
                } else {
                    mrt_targets.push_back(mrt_placeholder(output.width,
                                                           output.height));
                }
            }
        } else if (rt_formats_on_ && color_writes) {
            for (size_t i = 1; i < state.color_buffers.size(); ++i) {
                const auto& buffer = state.color_buffers[i];
                if (!buffer.valid || buffer.args[0] == 0) {
                    continue;
                }
                mrt_targets.push_back(gpu_target_unseeded(buffer.args[0]));
                surface_cache_.on_gpu_write(
                    target_key(color_surface(buffer.args[0])), swap_count_,
                    kRoleColor);
            }
        }
        // wwhd4 NWIIU_DEPTH_ONLY_PASS: a draw that writes no colour renders at
        // the depth buffer's size (colour placeholder, MRT slots dropped);
        // `pass_output` replaces `output` as the pass target from here on.
        SplashGpu::Texture pass_output = output;
        if (mrt_active_on_ && raster_on_ && gpu_->depth_supported() &&
            state.depth_buffer_address != 0 && depth_only_pass_enabled()) {
            const auto ds = depth_view_surface(state.depth_buffer_address);
            if (depth_only_pass_resize(true, mrt_plan.active, ds.image != 0, output.width,
                                       output.height, ds.width, ds.height)) {
                pass_output = depth_only_placeholder(ds.width, ds.height, output.format);
                mrt_targets.clear();
                if (++depth_only_passes_ <= 4 || visual_trace_active()) {
                    std::fprintf(stderr,
                                 "DEPTH-ONLY-PASS swap=%llu d=%llu depth=%08X %ux%u colour0 %ux%u\n",
                                 static_cast<unsigned long long>(swap_count_),
                                 static_cast<unsigned long long>(state.draw_count), ds.image,
                                 ds.width, ds.height, output.width, output.height);
                }
            }
        }
        std::vector<SDL_GPUSampler*> ps_samplers;
        if (sampler_state_on_) {
            size_t sampler_index = 0;
            for (const uint32_t slot : translated.ps_sampler_slots) {
                const uint32_t tex_levels =
                    sampler_index < sampled.size()
                        ? std::max<uint32_t>(1, sampled[sampler_index].levels)
                        : 1u;
                ++sampler_index;
                SDL_GPUSampler* sampler = nullptr;
                if (slot < state.pixel_sampler_addresses.size() &&
                    state.pixel_sampler_addresses[slot] != 0) {
                    const uint32_t at = state.pixel_sampler_addresses[slot];
                    auto desc = decode_gx2_sampler(mem_.read32(at, 0),
                                                   mem_.read32(at + 4, 0),
                                                   mem_.read32(at + 8, 0));
                    clamp_lod_to_levels(desc, tex_levels);  // level 0 (+ GPU mips)
                    // pm-mfx NWIIU_UPSCALE_LOD_BIAS: output-resolution texture detail
                    desc.lod_bias = metalfx::biased_lod(desc.lod_bias, mfx_lod_bias_,
                                                        desc.mip_filter);
                    sampler = gpu_->sampler_for(desc);
                }
                ps_samplers.push_back(sampler);
            }
        }
        const SplashGpu::DrawExtras extras{mrt_targets, ps_samplers};
        // pmvisual: NWIIU_VISUAL_TRACE=<lo>-<hi> prints one VISDRAW line per
        // draw while swap_count_ is in [lo, hi] (target / blend / alpha test /
        // every sampled texture with format, mips, tile mode, sampler words).
        if (const char* vt = NWII_CACHED_GETENV("NWIIU_VISUAL_TRACE")) {
            static const std::pair<uint64_t, uint64_t> range = [vt] {
                char* end = nullptr;
                const uint64_t lo = std::strtoull(vt, &end, 0);
                const uint64_t hi = (end && *end == '-')
                                        ? std::strtoull(end + 1, nullptr, 0)
                                        : lo;
                return std::pair{lo, hi};
            }();
            // pmgrain NWIIU_VISUAL_TRACE_FMT=<hex>: only draws whose colour
            // output 0 has this GX2 format (long windows stay small).
            static const long trace_fmt = [] {
                const char* v = NWII_CACHED_GETENV("NWIIU_VISUAL_TRACE_FMT");
                return v != nullptr ? std::strtol(v, nullptr, 16) : -1L;
            }();
            if (swap_count_ >= range.first && swap_count_ <= range.second &&
                (trace_fmt < 0 ||
                 static_cast<long>(color_surface(state.color_buffers[0].args[0]).format) ==
                     trace_fmt)) {
                // pmfix: shaders loaded from the shader cache carry no GLSL
                // (diagnostics only, never cached): re-translate once, bypassing
                // the cache, for the dump. Keyed by content hash, file name has
                // the guest addresses.
                if (const char* dir = NWII_CACHED_GETENV("NWIIU_VISUAL_GLSL");
                    dir != nullptr &&
                    dumped_.insert("vg" + std::to_string(current_shader_hash_))
                        .second) {
                    std::filesystem::create_directories(dir);
                    LatteTranslation fresh;
                    const LatteTranslation* dump_source = &translated;
                    if (translated.fragment_glsl.empty()) {
                        try {
                            fresh = translate_shader(state, true);
                            dump_source = &fresh;
                        } catch (const std::exception& error) {
                            std::fprintf(stderr, "VISUAL-GLSL retranslate failed: %s\n",
                                         error.what());
                        }
                    }
                    char name[64];
                    std::snprintf(name, sizeof(name), "ps_%08X_vs_%08X",
                                  state.pixel_shader_address,
                                  state.vertex_shader_address);
                    const auto stem = std::filesystem::path(dir) / name;
                    std::ofstream(stem.string() + ".frag") << dump_source->fragment_glsl;
                    std::ofstream(stem.string() + ".vert") << dump_source->vertex_glsl;
                    std::ofstream ub(stem.string() + ".ub", std::ios::binary);
                    ub.write(reinterpret_cast<const char*>(
                                 state.pixel_uniform_registers.data()),
                             static_cast<std::streamsize>(
                                 state.pixel_uniform_registers.size() * 4));
                }
                const auto out = color_surface(state.color_buffers[0].args[0]);
                std::fprintf(
                    stderr,
                    "VISDRAW swap=%llu i=%llu d=%llu ps=%08X vs=%08X mode=%u cnt=%u "
                    "out=%08X %ux%u fmt=%X blend0=%08X cc=%08X tm=%08X "
                    "at=%u,%u,%u,%g",
                    static_cast<unsigned long long>(swap_count_),
                    static_cast<unsigned long long>(swap_draw_index(state)),
                    static_cast<unsigned long long>(state.draw_count),
                    state.pixel_shader_address, state.vertex_shader_address,
                    state.last_draw.mode, state.last_draw.count, out.image,
                    out.width, out.height, out.format, state.cb_blend0_control,
                    state.cb_color_control, state.cb_target_mask,
                    state.alpha_test.valid ? 1u : 0u,
                    state.alpha_test.args[0], state.alpha_test.args[1],
                    static_cast<double>(as_float(state.alpha_test.args[2])));
                // v2 (pmfix): every colour slot, depth binding and state, the
                // shader export mask, the active set; field names match the
                // Cemu-side dump (cemudbg) so the two can be diffed per draw.
                {
                    uint8_t bound = 0;
                    std::string mrt;
                    for (size_t i = 0; i < state.color_buffers.size(); ++i) {
                        const auto& cb = state.color_buffers[i];
                        if (!cb.valid || cb.args[0] == 0) {
                            continue;
                        }
                        bound |= static_cast<uint8_t>(1u << i);
                        const auto cs = color_surface(cb.args[0]);
                        char part[96];
                        std::snprintf(part, sizeof(part), " c%zu=%08X/%X/%ux%u",
                                      i, cs.image, cs.format, cs.width,
                                      cs.height);
                        mrt += part;
                    }
                    const auto plan = plan_mrt(
                        bound, static_cast<uint8_t>(ps_exports),
                        state.cb_target_mask);
                    std::fprintf(stderr,
                                 " exp=%02X bound=%02X act=%02X gate=%d mrt=[%s ]",
                                 ps_exports, bound, plan.active,
                                 mrt_active_on_ ? 1 : 0, mrt.c_str());
                    if (state.depth_buffer_address != 0) {
                        const auto ds = surface(state.depth_buffer_address);
                        std::fprintf(stderr, " depth=%08X/%X/%ux%u attached=%d",
                                     ds.image, ds.format, ds.width, ds.height,
                                     cur_depth_image_ != 0 ? 1 : 0);
                        // wwhd3: GX2DepthBuffer view (viewMip, viewFirstSlice,
                        // viewNumSlices) + surface dim / depth
                        const uint32_t db = state.depth_buffer_address;
                        std::fprintf(stderr, " dview=%u,%u,%u ddim=%u,%u dba=%08X",
                                     mem_.read32(db + 0x74, 0), mem_.read32(db + 0x78, 0),
                                     mem_.read32(db + 0x7C, 0), mem_.read32(db, 0),
                                     mem_.read32(db + 0x0C, 0), db);
                    } else {
                        std::fprintf(stderr, " depth=none attached=0");
                    }
                    std::fprintf(stderr, " vin=");
                    std::fprintf(stderr, "inst=%u ", state.last_draw.instances);
                    for (const auto& f : fetch_rates(state))
                        if (f.instance) std::fprintf(stderr, "I%u/s%u;", f.semantic, f.src_sel);
                    std::fprintf(stderr, " ");
                    for (const auto& vi : translated.vertex_inputs) {
                        std::fprintf(stderr, "%u:%u/%u%c@b%u+%u;", vi.semantic,
                                     vi.data_format, vi.num_format,
                                     vi.is_signed ? 's' : 'u', vi.buffer,
                                     vi.offset);
                    }
                    for (const uint32_t block : translated.vertex_fetch_blocks) {
                        if (block < state.vertex_uniform_blocks.size()) {
                            std::fprintf(stderr, " vfb%u=%08X+%u", block,
                                         state.vertex_uniform_blocks[block].address,
                                         state.vertex_uniform_blocks[block].size);
                        }
                    }
                    for (const auto& ref : translated.vertex_uniform_blocks) {
                        if (ref.block < state.vertex_uniform_blocks.size()) {
                            std::fprintf(stderr, " vub%u=%08X+%u:v%u", ref.block,
                                         state.vertex_uniform_blocks[ref.block].address,
                                         state.vertex_uniform_blocks[ref.block].size,
                                         ref.vector);
                        }
                    }
                    for (const auto& ref : translated.fragment_uniform_blocks) {
                        if (ref.block < state.pixel_uniform_blocks.size()) {
                            std::fprintf(stderr, " pub%u=%08X+%u:v%u", ref.block,
                                         state.pixel_uniform_blocks[ref.block].address,
                                         state.pixel_uniform_blocks[ref.block].size,
                                         ref.vector);
                        }
                    }
                    if (const char* pv = NWII_CACHED_GETENV("NWIIU_VISUAL_PUB");
                        pv != nullptr &&
                        std::strtoul(pv, nullptr, 16) == state.pixel_shader_address) {
                        // pmfix2: values of every pixel uniform vector fetched
                        for (const auto& ref : translated.fragment_uniform_blocks) {
                            if (ref.block >= state.pixel_uniform_blocks.size()) continue;
                            const uint32_t a = state.pixel_uniform_blocks[ref.block].address +
                                               ref.vector * 16;
                            // uniform blocks are little-endian words in guest
                            // memory (the upload path swaps): swap, then print
                            // the float and the raw hex word.
                            const std::string text = format_uniform_vector(
                                {mem_.read32(a, 0), mem_.read32(a + 4, 0),
                                 mem_.read32(a + 8, 0), mem_.read32(a + 12, 0)});
                            std::fprintf(stderr, " pv%u.%u=%s", ref.block,
                                         ref.vector, text.c_str());
                        }
                    }
                    std::fprintf(stderr, " ds=");
                    for (size_t i = 0; i < 6; ++i) {
                        std::fprintf(stderr, "%s%X", i ? "," : "",
                                     state.depth_stencil.args[i]);
                    }
                    std::fprintf(stderr, " pc=%X,%X,%X",
                                 state.polygon_control.args[0],
                                 state.polygon_control.args[1],
                                 state.polygon_control.args[2]);
                    {
                        // pmfix2: SPI interface tables. spi= PS input cntl
                        // words, vsout= VS output id words (4 semantics each).
                        const uint32_t nps = std::min<uint32_t>(
                            mem_.read32(state.pixel_shader_address + 16, 0), 32);
                        std::fprintf(stderr, " spi=%u:", nps);
                        for (uint32_t i = 0; i < nps; ++i) {
                            std::fprintf(stderr, "%s%X", i ? "," : "",
                                         mem_.read32(state.pixel_shader_address +
                                                         20 + i * 4, 0));
                        }
                        if (dumped_.insert("pcf" + std::to_string(
                                               state.pixel_shader_address)).second) {
                            // pmfix2: raw CF words of the PS (first sight)
                            const uint32_t sz = mem_.read32(
                                state.pixel_shader_address + 0xA4, 0);
                            const uint32_t pd = mem_.read32(
                                state.pixel_shader_address + 0xA8, 0);
                            std::fprintf(stderr, " pcf=");
                            for (uint32_t o = 0; o < std::min<uint32_t>(sz, 256);
                                 o += 4) {
                                const uint32_t b0 = mem_.read8(pd + o, 0),
                                               b1 = mem_.read8(pd + o + 1, 0),
                                               b2 = mem_.read8(pd + o + 2, 0),
                                               b3 = mem_.read8(pd + o + 3, 0);
                                std::fprintf(stderr, "%08X,",
                                             b0 | b1 << 8 | b2 << 16 | b3 << 24);
                            }
                        }
                        const uint32_t nvs = std::min<uint32_t>(
                            mem_.read32(state.vertex_shader_address + 12, 0), 10);
                        std::fprintf(stderr, " vsout=%u:", nvs);
                        for (uint32_t i = 0; i < nvs; ++i) {
                            std::fprintf(stderr, "%s%08X", i ? "," : "",
                                         mem_.read32(state.vertex_shader_address +
                                                         16 + i * 4, 0));
                        }
                    }
                    if (state.viewport.valid) {
                        std::fprintf(stderr, " vp=%g,%g,%g,%g,%g,%g",
                                     as_float(state.viewport.args[0]),
                                     as_float(state.viewport.args[1]),
                                     as_float(state.viewport.args[2]),
                                     as_float(state.viewport.args[3]),
                                     as_float(state.viewport.args[4]),
                                     as_float(state.viewport.args[5]));
                    }
                    if (state.scissor.valid) {
                        std::fprintf(stderr, " sc=%d,%d,%d,%d",
                                     static_cast<int32_t>(state.scissor.args[0]),
                                     static_cast<int32_t>(state.scissor.args[1]),
                                     static_cast<int32_t>(state.scissor.args[2]),
                                     static_cast<int32_t>(state.scissor.args[3]));
                    }
                }
                for (const uint32_t slot : translated.ps_sampler_slots) {
                    if (slot >= state.pixel_texture_addresses.size() ||
                        state.pixel_texture_addresses[slot] == 0) {
                        continue;
                    }
                    const uint32_t d = state.pixel_texture_addresses[slot];
                    const auto t = surface(d);
                    uint32_t sw[3]{};
                    if (slot < state.pixel_sampler_addresses.size() &&
                        state.pixel_sampler_addresses[slot] != 0) {
                        for (uint32_t k = 0; k < 3; ++k) {
                            sw[k] = mem_.read32(
                                state.pixel_sampler_addresses[slot] + 4 * k, 0);
                        }
                    }
                    std::fprintf(
                        stderr,
                        " | s%u %08X %ux%u fmt=%X mips=%u vmips=%u mode=%u "
                        "comp=%08X smp=%08X,%08X,%08X dim=%u,%u vsl=%u,%u",
                        slot, t.image, t.width, t.height, t.format,
                        mem_.read32(d + 0x10, 0), mem_.read32(d + 0x78, 0),
                        t.mode, t.component_map, sw[0], sw[1], sw[2],
                        mem_.read32(d, 0), mem_.read32(d + 0x0C, 0),
                        mem_.read32(d + 0x7C, 0), mem_.read32(d + 0x80, 0));
                    for (const auto& tag : sample_tags) {
                        if (tag.slot != slot) {
                            continue;
                        }
                        std::fprintf(stderr, " src=%s",
                                     std::string(tex_source_name(tag.source)).c_str());
                        if (const auto stamp = gpu_write_stamps_.find(tag.image);
                            stamp != gpu_write_stamps_.end()) {
                            std::fprintf(stderr, " w=%llu.%llu",
                                         static_cast<unsigned long long>(stamp->second.first),
                                         static_cast<unsigned long long>(stamp->second.second));
                        } else {
                            std::fprintf(stderr, " w=-");
                        }
                    }
                }
                std::fputc('\n', stderr);
            }
        }
        if (NWII_CACHED_GETENV("NWIIU_GPU_SOURCE_TRACE") != nullptr &&
            state.draw_count >= 15 && state.draw_count <= 17) {
            std::fprintf(stderr, "GPU-BIND draw#%llu output=%p",
                         static_cast<unsigned long long>(state.draw_count),
                         static_cast<void*>(output.handle));
            for (const auto texture : sampled) {
                std::fprintf(stderr, " sampled=%p",
                             static_cast<void*>(texture.handle));
            }
            std::fputc('\n', stderr);
        }
        if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr &&
            state.draw_count >= 3 && state.draw_count <= 8) {
            for (size_t index = 0; index < sampled.size(); ++index) {
                const auto pixels = gpu_->download(sampled[index]);
                uint8_t max_rgb = 0;
                size_t visible = 0;
                for (size_t i = 0; i + 3 < pixels.size(); i += 4) {
                    const uint8_t rgb = std::max(
                        pixels[i], std::max(pixels[i + 1], pixels[i + 2]));
                    max_rgb = std::max(max_rgb, rgb);
                    visible += rgb != 0;
                }
                const uint32_t slot = translated.ps_sampler_slots[index];
                const auto value =
                    surface(state.pixel_texture_addresses[slot]);
                std::fprintf(stderr,
                             "GPU-INPUT draw#%llu slot=%u image=%08X %ux%u rgb=%u visible=%zu first=%u,%u,%u,%u\n",
                             static_cast<unsigned long long>(state.draw_count),
                             slot, value.image, sampled[index].width,
                             sampled[index].height, max_rgb, visible,
                             pixels[0], pixels[1], pixels[2], pixels[3]);
            }
            std::fprintf(stderr, "GPU-VREGS draw#%llu",
                         static_cast<unsigned long long>(state.draw_count));
            for (size_t i = 0;
                 i < 16 && i < state.vertex_uniform_registers.size(); ++i) {
                std::fprintf(stderr, " %08X",
                             state.vertex_uniform_registers[i]);
            }
            std::fputc('\n', stderr);
        }
        // blend config for the pipeline key (bit31 = blending
        // enabled, bits 0..29 = CB_BLEND0_CONTROL). NWIIU_BLEND=0 restores the
        // old always-opaque behaviour for A/B tests.
        static const bool blend_enabled_by_env = [] {
            const char* v = NWII_CACHED_GETENV("NWIIU_BLEND");
            return v == nullptr || v[0] != '0';
        }();
        // tphd-ingame NWIIU_ROP_BLEND=1: ROP3 OR / AND as a MAX / MIN blend
        // (exact for mask passes; gx2_mrt.h rop_blend_word). Off: copy.
        static const bool rop_blend = [] {
            const char* v = NWII_CACHED_GETENV("NWIIU_ROP_BLEND");
            return v != nullptr && v[0] != '\0' && v[0] != '0';
        }();
        const uint32_t legacy_blend_word =
            blend_enabled_by_env && ((state.cb_color_control >> 8) & 1u) != 0
                ? (0x80000000u | (state.cb_blend0_control & 0x3FFFFFFFu))
                : uint32_t{0};
        const uint32_t blend_word =
            rop_blend ? rop_blend_word(state.cb_color_control, legacy_blend_word)
                      : legacy_blend_word;
        if (NWII_CACHED_GETENV("NWIIU_BLEND_TRACE") != nullptr) {
            static std::set<uint64_t> seen;
            const uint64_t k = (static_cast<uint64_t>(blend_word) << 32) |
                               state.cb_color_control;
            if (seen.insert(k).second && seen.size() < 64) {
                std::fprintf(stderr,
                             "BLEND-TRACE draw#%llu mode=%u word=%08X blend0=%08X cc=%08X tm=%08X\n",
                             static_cast<unsigned long long>(state.draw_count),
                             state.last_draw.mode, blend_word,
                             state.cb_blend0_control, state.cb_color_control,
                             state.cb_target_mask);
            }
        }
        if (const char* fd = NWII_CACHED_GETENV("NWIIU_FRAG_DUMP");
            fd != nullptr && state.last_draw.mode == std::strtoul(fd, nullptr, 0)) {
            // NWIIU_FRAG_DUMP=<primitive mode> prints the translated GLSL once.
            for (uint32_t blk = 0; blk < state.pixel_uniform_blocks.size(); ++blk)
                if (state.pixel_uniform_blocks[blk].valid && blk == 9) dbg_ub_addr_ = state.pixel_uniform_blocks[blk].address;
            {
                static int ub_dumps = 0;
                if (ub_dumps++ < 3)
                    for (uint32_t blk = 0; blk < state.pixel_uniform_blocks.size(); ++blk)
                        if (state.pixel_uniform_blocks[blk].valid)
                            std::fprintf(stderr, "PS-UBLK draw#%llu blk=%u addr=%08X size=%u\n",
                                         static_cast<unsigned long long>(state.draw_count), blk,
                                         state.pixel_uniform_blocks[blk].address, state.pixel_uniform_blocks[blk].size);
                    if (ub_dumps == 1 && state.pixel_uniform_blocks[9].valid) {
                        std::fprintf(stderr, "PS-UB9 rows:");
                        for (uint32_t i = 0; i < 24; ++i)
                            std::fprintf(stderr, "%s%g", (i % 4) ? " " : " |", std::bit_cast<float>(mem_.read32(state.pixel_uniform_blocks[9].address + i * 4, 0)));
                        std::fputc('\n', stderr);
                    }
            }
            static int pu_dumps = 0;
            if (pu_dumps++ < 12) {
                std::fprintf(stderr, "PS-B draw#%llu size=%zu b:",
                             static_cast<unsigned long long>(state.draw_count),
                             pixel_uniforms.size());
                for (size_t i = 256 * 4; i < 256 * 4 + 12 && i < pixel_uniforms.size(); ++i)
                    std::fprintf(stderr, " %g", std::bit_cast<float>(pixel_uniforms[i]));
                std::fputc('\n', stderr);
            }
            static bool done = false;
            if (!done) {
                done = true;
                std::fprintf(stderr, "FRAG-DUMP draw#%llu\n---VERT---\n%s\n---FRAG---\n%s\n",
                             static_cast<unsigned long long>(state.draw_count),
                             translated.vertex_glsl.c_str(),
                             translated.fragment_glsl.c_str());
            }
        }
        // pmrender step 6 (NWIIU_RASTER_STATE=1): depth attachment, depth /
        // stencil / cull / colour-mask pipeline state, viewport, scissor.
        SplashGpu::Raster raster_storage;
        const SplashGpu::Raster* raster = nullptr;
        if (raster_on_ && gpu_->depth_supported()) {
            vertex_uniforms.insert(
                vertex_uniforms.end(),
                {std::bit_cast<uint32_t>(vertex_zmode_value(state.clip_half_z)),
                 0u, 0u, 0u});
            if (!build_raster(state, pass_output, target_mask, raster_storage)) {
                return true;  // culled both faces / empty scissor: nothing to draw
            }
            if (mrt_active_on_) {
                raster_storage.mrt_masks = pack_mrt_write_masks(mrt_plan);
                if (mrt_blend_on()) {  // pmfix3 NWIIU_MRT_BLEND
                    raster_storage.mrt_blend = pack_mrt_blend(
                        state.cb_color_control, state.cb_blend_words,
                        state.cb_blend_set,
                        static_cast<unsigned>(1 + mrt_targets.size()));
                }
                if ((mrt_plan.active & 1u) == 0) {
                    raster_storage.key &= ~(uint64_t{0xF} << 34);  // colour 0 not written
                }
            }
            // wwhd4 NWIIU_POLY_OFFSET: GX2 polygon offset (front, Cemu) as the
            // pipeline's depth bias, carried in the key's blend words 4..6.
            if (poly_offset_enabled() && state.polygon_offset.valid &&
                raster_storage.depth.handle != nullptr) {
                const auto& a = state.polygon_offset.args;
                const auto bias = host_depth_bias(
                    true, state.polygon_control.args[6] != 0,
                    poly_offset_from_args(std::bit_cast<float>(a[0]), std::bit_cast<float>(a[1]),
                                          std::bit_cast<float>(a[2]), std::bit_cast<float>(a[3]),
                                          std::bit_cast<float>(a[4])));
                if (bias && !pack_depth_bias(raster_storage.mrt_blend,
                                             static_cast<unsigned>(1 + mrt_targets.size()),
                                             *bias)) {
                    static bool logged = false;
                    if (!logged) {
                        logged = true;
                        std::fprintf(stderr, "POLY-OFFSET skipped: %zu colour targets\n",
                                     1 + mrt_targets.size());
                    }
                }
            }
            raster = &raster_storage;
        }
        const auto pipeline_key =
            std::tuple{static_cast<uint32_t>(current_shader_hash_),
                       static_cast<uint32_t>(current_shader_hash_ >> 32),
                       blend_word};
        TargetDumpGroup dump_group;
        const bool dumping =
            target_dump_begin(state, pass_output, mrt_targets, raster, dump_group);
        draw_input_dump(state, translated);
        if (state.last_draw.mode == 0x13 &&
            uses_constant_indexed_rect_shader(translated)) {
            const auto rects = expand_constant_rects(source_indices,
                                                     vertex_uniforms);
            if (!rects.has_value()) {
                return fallback("constant-indexed-rectangle-expansion-failed");
            }
            if (NWII_CACHED_GETENV("NWIIU_RECT_DUMP") != nullptr) {
                static int rect_dumps = 0; // NWIIU_RECT_DUMP=N dumps first N rect draws
                if (rect_dumps++ < std::atoi(NWII_CACHED_GETENV("NWIIU_RECT_DUMP"))) {
                    std::fprintf(stderr,
                                 "RECT-DUMP draw#%llu vs=%08X ps=%08X fs=%08X inputs=%zu streams=%zu\n%s\n---FRAG---\n%s\n",
                                 static_cast<unsigned long long>(state.draw_count),
                                 state.vertex_shader_address,
                                 state.pixel_shader_address,
                                 state.fetch_shader_address,
                                 translated.vertex_inputs.size(), streams.size(),
                                 translated.vertex_glsl.c_str(),
                                 translated.fragment_glsl.c_str());
                    for (size_t r = 0; r < rects->size() && r < 3; ++r) {
                        const auto& q = (*rects)[r];
                        std::fprintf(stderr, "RECT-DUMP rect%zu", r);
                        for (size_t corner = 0; corner < q.size(); ++corner) {
                            const auto& vertex = q[corner];
                            std::fprintf(stderr, " c%zu=pos(", corner);
                            for (size_t component = 0; component < 4;
                                 ++component) {
                                std::fprintf(stderr, "%s%.8g",
                                             component ? "," : "",
                                             as_float(vertex.position[component]));
                            }
                            std::fprintf(stderr, ")vary(");
                            for (size_t component = 0; component < 4;
                                 ++component) {
                                std::fprintf(stderr, "%s%.8g",
                                             component ? "," : "",
                                             as_float(vertex.varying[component]));
                            }
                            std::fputc(')', stderr);
                        }
                        std::fputc('\n', stderr);
                    }
                    std::fprintf(stderr, "\nRECT-DUMP-CONST");
                    for (size_t i = 0; i < 16 && i * 4 + 3 < vertex_uniforms.size(); ++i) {
                        std::fprintf(stderr, " c%zu=%g,%g,%g,%g", i,
                            std::bit_cast<float>(vertex_uniforms[i*4]),
                            std::bit_cast<float>(vertex_uniforms[i*4+1]),
                            std::bit_cast<float>(vertex_uniforms[i*4+2]),
                            std::bit_cast<float>(vertex_uniforms[i*4+3]));
                    }
                    std::fputc('\n', stderr);
                }
            }
            if (NWII_CACHED_GETENV("NWIIU_GPU_DRAW_TRACE") != nullptr) {
                std::fprintf(stderr,
                             "GPU-RECT-EXPAND draw#%llu input=%zu rects=%zu "
                             "shader=constant-indexed\n",
                             static_cast<unsigned long long>(state.draw_count),
                             source_indices.size(), rects->size());
            }
            CostScope submit_cost(render_timing_ ? &render_cost_.submit_ns : nullptr);
            gpu_->draw_rects(pipeline_key, translated, pass_output, streams, *rects,
                             vertex_uniforms, pixel_uniforms, vertex_sampled,
                             sampled, extras, raster);
        } else {
            std::span<const SplashGpu::VertexStream> streams_use = streams;
            std::span<const uint32_t> indices_use = indices;
            if (prep_skip) {
                streams_use = prep_rec->streams;
                indices_use = *prep_rec->indices;
                ++prep_draw_.stats().reused;
            } else if (prep_rec != nullptr) {
                // verify: the record must equal what the legacy path built.
                bool same = prep_rec->max_index == max_index &&
                            prep_rec->range_first == range_first &&
                            prep_rec->streams.size() == streams.size() &&
                            *prep_rec->indices == indices;
                for (size_t i = 0; same && i < streams.size(); ++i) {
                    const auto& a = prep_rec->streams[i];
                    const auto& b = streams[i];
                    const auto ab = a.bytes(), bb = b.bytes();
                    same = a.location == b.location && a.format == b.format &&
                           a.pitch == b.pitch && ab.size() == bb.size() &&
                           std::equal(ab.begin(), ab.end(), bb.begin());
                }
                auto& st = prep_draw_.stats();
                ++st.verified;
                if (!same) {
                    if (st.mismatched++ < 32) {
                        std::fprintf(stderr,
                                     "PREP-DRAW-MISMATCH kind=geometry swap=%llu draw#=%llu "
                                     "vs=%08X ps=%08X streams=%zu/%zu indices=%zu/%zu\n",
                                     static_cast<unsigned long long>(swap_count_),
                                     static_cast<unsigned long long>(state.draw_count),
                                     state.vertex_shader_address, state.pixel_shader_address,
                                     prep_rec->streams.size(), streams.size(),
                                     prep_rec->indices->size(), indices.size());
                    }
                    prep_draw_bytes_ -= prep_rec->bytes;
                    *prep_rec = PrepRecord{};
                }
            }
            CostScope submit_cost(render_timing_ ? &render_cost_.submit_ns : nullptr);
            gpu_->draw(pipeline_key, translated, pass_output, streams_use, indices_use,
                       vertex_uniforms, pixel_uniforms, vertex_sampled, sampled,
                       extras, raster);
            // Miss path: build the record from what was just drawn (admitted
            // digests only; every stream came through the vertex cache).
            if (prep_build && range_mode && !streams.empty() &&
                prep_keys_.size() == streams.size() &&
                streams.size() == translated.vertex_inputs.size()) {
                prepdraw::Table<PrepRecord>::Entry* entry = prep_entry;
                if (entry != nullptr && !entry->payload.built) {
                    PrepRecord r;
                    r.max_index = max_index;
                    r.range_first = range_first;
                    r.streams.reserve(streams.size());
                    for (size_t i = 0; i < streams.size(); ++i) {
                        SplashGpu::VertexStream v{streams[i].location, streams[i].format,
                                                streams[i].pitch, {}, streams[i].view};
                        if (v.view == nullptr) {
                            v.view = std::make_shared<const std::vector<uint8_t>>(streams[i].data);
                        }
                        r.bytes += v.view->size();
                        r.streams.push_back(std::move(v));
                        r.spans.emplace_back(prep_keys_[i],
                                             stream_cache_.span_signature(mem_, prep_keys_[i],
                                                                          swap_count_, false));
                    }
                    r.indices = std::make_shared<const std::vector<uint32_t>>(indices);
                    r.bytes += indices.size() * 4 + sizeof(PrepRecord);
                    r.built = true;
                    prep_draw_bytes_ += r.bytes;
                    entry->payload = std::move(r);
                    ++prep_draw_.stats().built;
                }
            }
        }
        if (dumping) {
            target_dump_end(state, dump_group);
        }
        if ((NWII_CACHED_GETENV("NWIIU_GPU_OUTPUT_TRACE") != nullptr ||
             NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr) &&
            state.draw_count <= 40) {
            const auto pixels = gpu_->download(output);
            uint8_t max_rgb = 0;
            uint8_t max_alpha = 0;
            size_t visible = 0;
            for (size_t offset = 0; offset < pixels.size(); offset += 4) {
                max_rgb = std::max(
                    max_rgb,
                    std::max(pixels[offset],
                             std::max(pixels[offset + 1], pixels[offset + 2])));
                max_alpha = std::max(max_alpha, pixels[offset + 3]);
                visible += pixels[offset] != 0 || pixels[offset + 1] != 0 ||
                           pixels[offset + 2] != 0;
            }
            const auto target_value =
                color_surface(state.color_buffers[0].args[0]);
            std::fprintf(
                stderr,
                "GPU-OUTPUT draw#%llu descriptor=%08X image=%08X "
                "rgb=%u alpha=%u visible=%zu\n",
                static_cast<unsigned long long>(state.draw_count),
                state.color_buffers[0].args[0], target_value.image,
                max_rgb, max_alpha, visible);
        }
        return true;
    }

    // pmsurf: surface operations the runtime offers before touching guest
    // memory (gx2_runtime.h Gx2SurfaceHook). Runs on the thread that owns
    // the GPU (sync / host-thread dispatch); never installed work in async
    // mode (the runtime checks).
    void install_surface_hook() {
        gx2_.set_surface_hook(
            [this](const Gx2SurfaceOp& op) { return surface_hook(op); });
    }

    bool surface_hook(const Gx2SurfaceOp& op) {
        // wwhd4: with NWIIU_VISUAL_TRACE, surface copies / depth converts in
        // the traced swaps (image, format, size, dim / depth, mip / slice args).
        if (op.kind == Gx2SurfaceOp::Kind::copy || op.kind == Gx2SurfaceOp::Kind::copy_depth) {
            if (visual_trace_active()) {
                const auto describe = [&](uint32_t d) {
                    if (d == 0) return std::string("-");
                    const auto v = surface(d);
                    char text[96];
                    std::snprintf(text, sizeof(text), "%08X/%X/%ux%u/dim%u,%u", v.image,
                                  v.format, v.width, v.height, desc_read32(d),
                                  desc_read32(d + 0x0C));
                    return std::string(text);
                };
                std::fprintf(stderr, "VISOP swap=%llu %s src=%s dst=%s args=%u,%u,%u,%u\n",
                             static_cast<unsigned long long>(swap_count_),
                             op.kind == Gx2SurfaceOp::Kind::copy ? "copy" : "copy_depth",
                             describe(op.a).c_str(), describe(op.b).c_str(), op.color[0],
                             op.color[1], op.color[2], op.color[3]);
            }
        }
        switch (op.kind) {
        case Gx2SurfaceOp::Kind::invalidate:
            readback_for_invalidate(op.mode, op.a, op.b);
            return false;
        case Gx2SurfaceOp::Kind::copy:
            target_dump_event(DumpEvent::surface_copy);
            return gpu_copy_surface(op);
        case Gx2SurfaceOp::Kind::clear: return gpu_clear_skips_fill(op.a);
        case Gx2SurfaceOp::Kind::copy_depth:
            target_dump_event(DumpEvent::depth_copy);
            return gpu_copy_depth(op);
        }
        return false;
    }

    // GX2ClearColor / ClearBuffersEx on a GPU-resident surface: the clear is
    // already a deferred GPU clear (clear()), so the guest RAM fill (5 % of
    // the main thread) is skipped.
    bool gpu_clear_skips_fill(uint32_t descriptor) {
        if (!gpu_copy_on_ || descriptor == 0) {
            return false;
        }
        const auto* state = surface_cache_.find(target_key(surface(descriptor)));
        return clear_skips_ram_fill(gpu_copy_on_,
                                    state != nullptr && state->gpu_valid);
    }

    // pmfix NWIIU_DEPTH_COPY=1 (needs RASTER_STATE): GX2ConvertDepthBufferTo-
    // TextureSurface with a GPU-resident depth source copies GPU depth to the
    // destination's GPU depth entry (sampled later by the post effects).
    bool gpu_copy_depth(const Gx2SurfaceOp& op) {
        if (!depth_copy_on_ || !raster_on_ || op.a == 0 || op.b == 0) {
            return false;
        }
        const auto source = surface(op.a);
        const auto destination = surface(op.b);
        DepthEntry* source_entry = nullptr;
        for (auto& [key, entry] : depth_targets_) {
            const auto& descriptor = std::get<0>(key);
            if (depth_entry_matches(true, std::get<0>(descriptor),
                                    {std::get<1>(descriptor), std::get<2>(descriptor)},
                                    {entry.texture.width, entry.texture.height},
                                    source.image, {source.width, source.height})) {
                source_entry = &entry;
                break;
            }
        }
        if (!depth_copy_possible(true, source_entry != nullptr, source.width,
                                 source.height, destination.width,
                                 destination.height, op.sub_resource_args)) {
            return false;
        }
        if (source_entry->pending.pending()) {
            gpu_->clear_depth(source_entry->texture, source_entry->pending);
            source_entry->pending = {};
        }
        auto& target = depth_entry(target_key(destination), destination.width,
                                   destination.height);
        target.pending = {};
        ++target.writes;
        gpu_->copy(source_entry->texture, target.texture, stream::CopyWhy::depth_copy);
        if (visual_trace_on_) {
            gpu_write_stamps_[destination.image] = {swap_count_, 0};
        }
        return true;
    }

    // GX2CopySurface with a GPU-resident source: copy GPU texture to GPU
    // texture, create / refresh the destination entry, skip the RAM copy.
    bool gpu_copy_surface(const Gx2SurfaceOp& op) {
        // pmfix NWIIU_DEPTH_COPY: GX2CopySurface of a depth surface (Cemu
        // reference: scene depth -> the texture the lighting pass samples).
        if (depth_copy_on_ && op.a != 0 && op.b != 0 &&
            gx2_is_depth_format(surface(op.a).format) && gpu_copy_depth(op)) {
            return true;
        }
        if (!gpu_copy_on_ || op.a == 0 || op.b == 0) {
            return false;
        }
        const auto source = surface(op.a);
        const auto destination = surface(op.b);
        const auto source_key = target_key(source);
        const auto destination_key = target_key(destination);
        const auto gpu_source = surface_cache_.gpu_source(source_key);
        CopyRequest request;
        request.enabled = gpu_copy_on_;
        request.source_gpu_valid = gpu_source.has_value();
        request.source_format = source.format;
        request.destination_format = destination.format;
        request.source_width = source.width;
        request.source_height = source.height;
        request.destination_width = destination.width;
        request.destination_height = destination.height;
        request.source_aa = desc_read32(op.a + 0x18);
        request.destination_aa = desc_read32(op.b + 0x18);
        request.sub_resource_args = op.sub_resource_args;
        if (route_copy(request) != CopyRoute::gpu_copy) {
            return false;
        }
        const auto source_texture = gpu_targets_.find(*gpu_source);
        if (source_texture == gpu_targets_.end()) {
            return false;
        }
        flush_gpu_clear(*gpu_source);
        auto destination_texture = gpu_targets_.find(destination_key);
        if (destination_texture == gpu_targets_.end()) {
            destination_texture =
                gpu_targets_
                    .emplace(destination_key,
                             gpu_->create_target(destination.width,
                                                 destination.height, {},
                                                 host_format_of(destination),
                                                 rs(destination.width,
                                                    destination.height)))
                    .first;
        }
        // The copy overwrites everything a deferred clear would have cleared.
        if (const auto software = targets_.find(destination_key);
            software != targets_.end()) {
            pending_clears_.erase(software->second.texture);
        }
        gpu_->copy(source_texture->second, destination_texture->second,
                   stream::CopyWhy::surface_copy);
        surface_cache_.on_gpu_write(destination_key, swap_count_,
                                    kRoleSampled);
        flightrec::rec_verbose(flightrec::EvTexture, destination.image,
                               uint64_t{destination.width} << 32 |
                                   destination.height,
                               destination.format, 7);
        return true;
    }

    // NWIIU_RT_READBACK=invalidate|always: write GPU-resident surfaces back
    // to guest RAM when the guest signals a CPU read. Default (never) writes
    // nothing, like Cemu.
    void readback_for_invalidate(uint32_t mode, uint32_t buffer,
                                 uint32_t size) {
        if (readback_policy_ == ReadbackPolicy::never) {
            return;
        }
        for (const auto& key :
             readback_set(surface_cache_, readback_policy_, mode, buffer,
                          size)) {
            const auto target = gpu_targets_.find(key);
            if (target == gpu_targets_.end()) {
                continue;
            }
            const uint32_t format = std::get<3>(key);
            if (readback_bytes_per_element(format) == 0) {
                static int logged = 0;
                if (logged++ < 4) {
                    std::fprintf(stderr,
                                 "RT-READBACK skipped: unsupported format %08X image=%08X\n",
                                 format, std::get<0>(key));
                }
                continue;
            }
            flush_gpu_clear(key);
            const auto pixels = gpu_->download(target->second);
            std::vector<uint8_t> image(std::get<4>(key), 0);
            const uint32_t pitch = std::get<7>(key);
            const uint32_t mode_bits = std::get<5>(key);
            const uint32_t swizzle = std::get<6>(key);
            // start from the current guest bytes so padding is preserved
            image_.memory.read_bytes(std::get<0>(key), image, 0);
            if (!encode_surface_pixels(
                    pixels.data(), target->second.width, target->second.height,
                    format, image,
                    [&](uint32_t x, uint32_t y, uint32_t bpe) {
                        return tiled_offset(x, y, pitch, mode_bits, swizzle,
                                            bpe);
                    })) {
                continue;
            }
            gx2_.flush_lazy_scan_overlapping(std::get<0>(key),
                                             std::get<4>(key));
            image_.memory.write_bytes(std::get<0>(key), image, 0);
            surface_cache_.on_readback(key);
            flightrec::rec_verbose(flightrec::EvTexture, std::get<0>(key),
                                   uint64_t{std::get<1>(key)} << 32 |
                                       std::get<2>(key),
                                   format, 6);
        }
    }

    // ---- pmrender step 6: depth / raster state --------------------------------
    struct DepthEntry {
        SplashGpu::Texture texture;
        DepthClear pending;
        // wwhd4 NWIIU_DEPTH_ARRAY: bumped by every depth write / clear / copy
        // into this target (an assembled depth array re-copies a layer when
        // its source serial moved).
        uint64_t writes{};
    };
    using DepthMapKey = std::tuple<TargetKey, uint32_t, uint32_t>;

    // ---- wwhd4 NWIIU_DEPTH_ARRAY: sampled GPU depth arrays --------------------
    // The per-slice GPU depth targets of a 2D array texture descriptor (one
    // pointer per slice, nullptr = never rendered); empty = not a 2D array of
    // GPU depth (gate off, needs NWIIU_TEX_ARRAY + RASTER_STATE + a device
    // that samples depth 2D arrays).
    std::vector<const DepthEntry*> gpu_depth_array_sources(uint32_t descriptor) const {
        std::vector<const DepthEntry*> found;
        if (!depth_array_enabled() || !latte_tex_array_enabled() || !raster_on_ ||
            descriptor == 0 || mem_.read32(descriptor, 0) != kGx2SurfaceDim2DArray ||
            depth_targets_.empty() || !gpu_->depth_array_supported()) {
            return found;
        }
        const Surface value = surface(descriptor);
        const auto slices = gx2_array_slices(value.image, value.image_size,
                                             mem_.read32(descriptor + 0x0C, 0),
                                             value.swizzle);
        if (slices.size() < 2) {
            return found;
        }
        found.assign(slices.size(), nullptr);
        bool any = false;
        for (const auto& [key, entry] : depth_targets_) {
            const auto& depth_key = std::get<0>(key);
            for (size_t i = 0; i < slices.size(); ++i) {
                if (found[i] == nullptr &&
                    depth_entry_matches(depth_fix_on_, std::get<0>(depth_key),
                                        {std::get<1>(depth_key), std::get<2>(depth_key)},
                                        {entry.texture.width, entry.texture.height},
                                        slices[i].image, {value.width, value.height})) {
                    found[i] = &entry;
                    any = true;
                }
            }
        }
        if (!any) {
            found.clear();
        }
        return found;
    }
    // Mask / binding predicate (one test for both, like static_array_texture).
    bool gpu_depth_array_slot(uint32_t descriptor) const {
        return !gpu_depth_array_sources(descriptor).empty();
    }
    struct DepthArrayEntry {
        SplashGpu::Texture texture;
        std::vector<DepthArrayLayerSource> copied;
    };
    // The array texture bound for `descriptor`: every slice's GPU depth target
    // copied into its layer (only layers whose source was written since the
    // last copy). Slices never rendered get a cleared (far) target first.
    std::optional<SplashGpu::Texture> gpu_depth_array(uint32_t descriptor) {
        const auto found_sources = gpu_depth_array_sources(descriptor);
        if (found_sources.empty()) {
            return std::nullopt;
        }
        // the renderer owns the entries; the lookup above is const for the
        // mask predicate
        std::vector<DepthEntry*> sources;
        sources.reserve(found_sources.size());
        for (const auto* entry : found_sources) {
            sources.push_back(const_cast<DepthEntry*>(entry));
        }
        const Surface value = surface(descriptor);
        const auto slices = gx2_array_slices(value.image, value.image_size,
                                             mem_.read32(descriptor + 0x0C, 0),
                                             value.swizzle);
        // size of the slices' GPU targets (= the output they were rendered with)
        uint32_t width = 0, height = 0, scale = 1;
        for (const auto* entry : sources) {
            if (entry != nullptr) {
                width = std::max(width, entry->texture.width);
                height = std::max(height, entry->texture.height);
                scale = entry->texture.scale;
            }
        }
        for (size_t i = 0; i < sources.size(); ++i) {
            if (sources[i] == nullptr) {
                Surface slice = value;
                slice.image = slices[i].image;
                slice.image_size = slices[i].size;
                slice.swizzle = slices[i].swizzle;
                sources[i] = &depth_entry(target_key(slice), width, height);
            }
        }
        const auto key = target_key(value);
        auto found = depth_arrays_.find(key);
        if (found != depth_arrays_.end() &&
            (found->second.texture.width != width ||
             found->second.texture.height != height ||
             found->second.texture.scale != scale ||
             found->second.copied.size() != sources.size())) {
            gpu_->release(found->second.texture);
            depth_arrays_.erase(found);
            found = depth_arrays_.end();
        }
        if (found == depth_arrays_.end()) {
            found = depth_arrays_
                        .emplace(key, DepthArrayEntry{gpu_->create_depth_array(
                                                          width, height,
                                                          static_cast<uint32_t>(sources.size()),
                                                          scale),
                                                      {}})
                        .first;
            if (visual_trace_on_ || ++depth_array_logs_ <= 4) {
                std::fprintf(stderr,
                             "DEPTH-ARRAY swap=%llu image=%08X %ux%u slices=%zu target=%ux%u\n",
                             static_cast<unsigned long long>(swap_count_), value.image,
                             value.width, value.height, sources.size(), width, height);
            }
        }
        std::vector<DepthArrayLayerSource> now(sources.size());
        for (size_t i = 0; i < sources.size(); ++i) {
            if (sources[i]->pending.pending()) {
                gpu_->clear_depth(sources[i]->texture, sources[i]->pending);
                sources[i]->pending = {};
                ++sources[i]->writes;
            }
            now[i] = {reinterpret_cast<uintptr_t>(sources[i]->texture.handle),
                      sources[i]->writes};
        }
        for (const uint32_t layer : depth_array_stale_layers(found->second.copied, now)) {
            gpu_->copy(sources[layer]->texture, found->second.texture,
                       stream::CopyWhy::depth_array, layer);
            ++depth_array_copies_;
        }
        found->second.copied = std::move(now);
        return found->second.texture;
    }

    // GX2ClearDepthStencilEx / ClearBuffersEx: recorded, applied as the load
    // op of the next pass that binds this depth buffer (or when it is
    // sampled). Keyed by the depth surface; no RAM fill exists to skip.
    void depth_clear(const Gx2State& state) {
        const auto& args = state.last_depth_stencil_clear.args;
        if (!raster_on_ || args[0] == 0) {
            return;
        }
        const auto clear = decode_depth_clear(as_float(args[1]), args[2], args[3]);
        ++rt_.clears;
        // wwhd4 NWIIU_DEPTH_ARRAY: a view of a 2D array clears its slices only.
        const auto view = depth_view_slices(args[0]);
        const uint32_t count = view.sliced() ? view.count : 1u;
        for (uint32_t i = 0; i < count; ++i) {
            const auto key = target_key(
                view.sliced() ? depth_slice_surface(args[0], view.first + i)
                              : surface(args[0]));
            auto& pending = pending_depth_clears_[key];
            pending = merge_depth_clear(pending, clear);
        }
    }

    // wwhd4 NWIIU_DEPTH_ARRAY: the slices a GX2DepthBuffer view covers
    // (viewFirstSlice 0x78, viewNumSlices 0x7C of a dim-5 surface).
    Gx2ViewSlices depth_view_slices(uint32_t descriptor) const {
        if (descriptor == 0 || !depth_array_enabled()) {
            return {};
        }
        return gx2_view_slices(true, desc_read32(descriptor),
                               desc_read32(descriptor + 0x0C),
                               desc_read32(descriptor + 0x78),
                               desc_read32(descriptor + 0x7C));
    }
    // Slice `slice` of a 2D array surface as its own surface (the memory a
    // GPU target for it is keyed by); the whole surface when it does not split.
    Surface depth_slice_surface(uint32_t descriptor, uint32_t slice) const {
        Surface value = surface(descriptor);
        const auto slices = gx2_array_slices(value.image, value.image_size,
                                             desc_read32(descriptor + 0x0C),
                                             value.swizzle);
        if (slice < slices.size()) {
            value.image = slices[slice].image;
            value.image_size = slices[slice].size;
            value.swizzle = slices[slice].swizzle;
        }
        return value;
    }
    // The surface a depth buffer view renders into: its first slice when the
    // view is a slice of a 2D array (gate on), else the whole surface.
    Surface depth_view_surface(uint32_t descriptor) const {
        const auto view = depth_view_slices(descriptor);
        return view.sliced() ? depth_slice_surface(descriptor, view.first)
                             : surface(descriptor);
    }

    DepthEntry& depth_entry(const TargetKey& key, uint32_t width,
                            uint32_t height) {
        const DepthMapKey map_key{key, width, height};
        auto found = depth_targets_.find(map_key);
        if (found == depth_targets_.end()) {
            found = depth_targets_
                        .emplace(map_key,
                                 DepthEntry{gpu_->create_depth_target(width, height,
                                                                      rs(width, height)),
                                            fresh_depth_clear()})
                        .first;
        }
        if (const auto pending = pending_depth_clears_.find(key);
            pending != pending_depth_clears_.end()) {
            found->second.pending =
                merge_depth_clear(found->second.pending, pending->second);
            pending_depth_clears_.erase(pending);
        }
        return found->second;
    }

    // NWIIU_ALPHA_OFF_MASKED=1 (diagnostic): treat colour-masked draws (depth
    // pre-passes) as alpha-test off. pm-silhouette: Cemu's C1 pre-pass draws
    // have SX_ALPHA_TEST_CONTROL enable off; ours alpha-test.
    static bool alpha_off_masked(const Gx2State& state) {
        static const bool on = [] {
            const char* v = std::getenv("NWIIU_ALPHA_OFF_MASKED");
            return v != nullptr && v[0] == '1';
        }();
        return on && (state.cb_target_mask & 0xFu) == 0;
    }

    // Fills `out`; false = the draw rasterises nothing.
    bool build_raster(const Gx2State& state, const SplashGpu::Texture& output,
                      uint32_t target_mask, SplashGpu::Raster& out) {
        bool depth_bound = false;
        TargetKey depth_key{};
        uint32_t depth_image = 0;
        if (state.depth_buffer_address != 0) {
            const auto depth_surface = depth_view_surface(state.depth_buffer_address);
            depth_bound = depth_surface.image != 0 && depth_surface.width != 0 &&
                          depth_surface.height != 0;
            depth_key = target_key(depth_surface);
            depth_image = depth_surface.image;
        }
        const auto decoded = decode_raster_state(
            state.depth_stencil.args, state.stencil_mask.args,
            state.polygon_control.args, target_mask, depth_bound);
        const bool lines = draws_lines(state.last_draw.mode);
        if (decoded.cull_all && !lines) {  // face culling never removes lines
            return false;
        }
        out.key = pack_raster_key(decoded);
        if (lines) {
            out.key |= kRasterKeyLines;
        }
        if (latte_alpha_test_enabled() && latte_alpha_fold_enabled() &&
            (alpha_test_folds(state.alpha_test.valid, state.alpha_test.args[0],
                              state.alpha_test.args[1]) ||
             alpha_off_masked(state))) {
            out.key |= kRasterKeyAlphaOff;
        }
        if (NWII_CACHED_GETENV("NWIIU_RASTER_TRACE") != nullptr) {
            ++rt_.draws;
            rt_.depth += decoded.has_depth;
            rt_.test += decoded.depth_test;
            rt_.write += decoded.depth_write;
            rt_.stencil += decoded.stencil_test;
            rt_.cull += decoded.cull != 0;
            rt_.mask_partial += decoded.color_mask != 0xF;
            rt_.half_z += state.clip_half_z;
            if (rt_.draws % 2000 == 0) {
                std::fprintf(stderr,
                             "RASTER-TRACE draws=%llu depth=%llu test=%llu write=%llu stencil=%llu cull=%llu "
                             "mask!=F=%llu halfz=%llu viewport=%llu scissor=%llu depth_tex=%zu depth_clears=%llu\n",
                             (unsigned long long)rt_.draws, (unsigned long long)rt_.depth,
                             (unsigned long long)rt_.test, (unsigned long long)rt_.write,
                             (unsigned long long)rt_.stencil, (unsigned long long)rt_.cull,
                             (unsigned long long)rt_.mask_partial, (unsigned long long)rt_.half_z,
                             (unsigned long long)rt_.viewport, (unsigned long long)rt_.scissor,
                             depth_targets_.size(), (unsigned long long)rt_.clears);
            }
        }
        out.stencil_ref = static_cast<uint8_t>(state.stencil_mask.args[2]);
        out.viewport = decode_viewport(state.viewport.valid, state.viewport.args,
                                       output.width, output.height);
        out.scissor = decode_scissor(state.scissor.valid, state.scissor.args,
                                     output.width, output.height);
        rt_.viewport += out.viewport.has_value();
        rt_.scissor += out.scissor.has_value();
        if (out.scissor && (out.scissor->w == 0 || out.scissor->h == 0)) {
            return false;
        }
        if (decoded.has_depth) {
            auto& entry = depth_entry(depth_key, output.width, output.height);
            out.depth = entry.texture;
            if (decoded.depth_write && depth_bound) {
                note_gpu_write(depth_image, state);
            }
            if ((decoded.depth_write && depth_bound) || entry.pending.pending()) {
                ++entry.writes;
            }
            out.clear = entry.pending;
            entry.pending = {};
            bound_depth_ = out.depth.handle;
        } else {
            bound_depth_ = nullptr;
        }
        return true;
    }

    // A depth surface sampled as a texture (post effects: fog, DoF, outlines)
    // reads the GPU depth, not stale guest RAM. Not while it is the depth
    // attachment of the current draw (feedback), and only for a surface that
    // was rendered here.
    std::optional<SplashGpu::Texture> gpu_sampled_depth(const Surface& value) {
        if (!raster_on_ || value.image == 0) {
            return std::nullopt;
        }
        for (auto& [key, entry] : depth_targets_) {
            const auto& depth_key = std::get<0>(key);
            if (!depth_entry_matches(depth_fix_on_, std::get<0>(depth_key),
                                     {std::get<1>(depth_key), std::get<2>(depth_key)},
                                     {entry.texture.width, entry.texture.height},
                                     value.image, {value.width, value.height})) {
                continue;
            }
            // pmfix F2 (NWIIU_DEPTH_SAMPLE_FIX): decided from THIS draw's depth
            // attachment (cur_depth_image_, set before the samplers resolve),
            // never from the previous draw's bound_depth_, and a surface with
            // a GPU depth entry never falls back to stale guest RAM.
            const auto path = depth_sample_path(
                depth_fix_on_, true,
                cur_depth_image_ != 0 && cur_depth_image_ == value.image,
                entry.texture.handle == bound_depth_);
            if (path == DepthSamplePath::ram_upload) {
                continue;
            }
            if (entry.pending.pending()) {
                gpu_->clear_depth(entry.texture, entry.pending);
                entry.pending = {};
                ++entry.writes;
            }
            if (path == DepthSamplePath::gpu_bind) {
                return entry.texture;
            }
            auto snapshot = depth_snapshots_.find(key);
            if (snapshot != depth_snapshots_.end() &&
                (snapshot->second.width != entry.texture.width ||
                 snapshot->second.height != entry.texture.height)) {
                gpu_->release(snapshot->second);
                depth_snapshots_.erase(snapshot);
                snapshot = depth_snapshots_.end();
            }
            if (snapshot == depth_snapshots_.end()) {
                snapshot = depth_snapshots_
                               .emplace(key, gpu_->create_depth_target(
                                                 entry.texture.width,
                                                 entry.texture.height,
                                                 entry.texture.scale))
                               .first;
            }
            gpu_->copy(entry.texture, snapshot->second, stream::CopyWhy::depth_snapshot);
            return snapshot->second;
        }
        return std::nullopt;
    }

    // A fast clear is deferred until the next draw on the target; anything
    // that reads the GPU texture first must apply it (RAM is not filled for
    // GPU-resident surfaces, plan step 4/5).
    void flush_gpu_clear(const TargetKey& key) {
        const auto software = targets_.find(key);
        const auto gpu = gpu_targets_.find(key);
        if (software == targets_.end() || gpu == gpu_targets_.end()) {
            return;
        }
        if (const auto clear = pending_clears_.find(software->second.texture);
            clear != pending_clears_.end()) {
            gpu_->clear(gpu->second, clear->second);
            pending_clears_.erase(clear);
        }
    }

    void clear(const Gx2State& state) {
        auto& output = target(state.last_color_clear.args[0]);
        // GX2 fast clears only touch CMASK metadata; the color data stays
        // intact until rendering resumes. Defer the clear to the next draw
        // on this target so scan copies read the completed frame.
        pending_clears_[output.texture] = {
            as_float(state.last_color_clear.args[1]),
            as_float(state.last_color_clear.args[2]),
            as_float(state.last_color_clear.args[3]),
            as_float(state.last_color_clear.args[4]),
        };
    }

    void apply_pending_clear(SDL_Texture* texture) {
        const auto pending = pending_clears_.find(texture);
        if (pending == pending_clears_.end()) {
            return;
        }
        const auto color = pending->second;
        pending_clears_.erase(pending);
        if (!SDL_SetRenderTarget(renderer_, texture) ||
            !SDL_SetRenderDrawColorFloat(renderer_, color[0], color[1],
                                         color[2], color[3]) ||
            !SDL_RenderClear(renderer_)) {
            fail("SDL GX2 clear");
        }
    }

    void sync_gpu_target(const Surface& value, SDL_Texture* texture) {
        const auto found = gpu_targets_.find(target_key(value));
        if (found == gpu_targets_.end()) {
            return;
        }
        const auto pixels = gpu_->download(found->second);
        if (!SDL_UpdateTexture(texture, nullptr, pixels.data(),
                               static_cast<int>(value.width * 4))) {
            fail("SDL GPU target download");
        }
        gpu_->release(found->second);
        surface_cache_.erase(found->first);
        gpu_targets_.erase(found);
    }

    void draw(const Gx2State& state) {
        framecost::Scope draw_cost(framecost::Draw);
        if (const char* render = NWII_CACHED_GETENV("NWIIU_GPU_RENDER_SWAP");
            render != nullptr &&
            swap_count_ != std::strtoull(render, nullptr, 10)) {
            return;
        }
        if (const char* skip = NWII_CACHED_GETENV("NWIIU_GPU_SKIP_TO_SWAP");
            skip != nullptr &&
            swap_count_ < std::strtoull(skip, nullptr, 10)) {
            return;
        }
        if (!state.color_buffers[0].valid) {
            // wwhd4: a draw with no colour buffer 0 (a depth-only pass on a
            // context that never set one) is not executed; say so in traces.
            if (visual_trace_active()) {
                std::fprintf(stderr, "VISDRAW-NOCB swap=%llu d=%llu ps=%08X vs=%08X cnt=%u",
                             static_cast<unsigned long long>(swap_count_),
                             static_cast<unsigned long long>(state.draw_count),
                             state.pixel_shader_address, state.vertex_shader_address,
                             state.last_draw.count);
                if (state.depth_buffer_address != 0) {
                    const uint32_t db = state.depth_buffer_address;
                    const auto ds = surface(db);
                    std::fprintf(stderr, " depth=%08X/%X/%ux%u dview=%u,%u,%u ddim=%u,%u",
                                 ds.image, ds.format, ds.width, ds.height,
                                 mem_.read32(db + 0x74, 0), mem_.read32(db + 0x78, 0),
                                 mem_.read32(db + 0x7C, 0), mem_.read32(db, 0),
                                 mem_.read32(db + 0x0C, 0));
                }
                std::fputc('\n', stderr);
            }
            return;
        }
        flightrec::rec_verbose(
            flightrec::EvDraw, state.vertex_shader_address,
            state.pixel_shader_address, state.fetch_shader_address,
            uint64_t{state.last_draw.mode} << 48 |
                uint64_t{state.last_draw.count & 0xFFFFu} << 32 |
                state.color_buffers[0].args[0]);
        trace_shader(state);
        auto& output = target(state.color_buffers[0].args[0]);
        if (gpu_draw(state, output.texture) ||
            !gx2_color_writes_enabled(state.cb_color_control)) {
            return;
        }
        ++load_fallback_draws_;  // pmload: the 2D software fallback ran (garbage source)
        async_software_used_.store(true, std::memory_order_relaxed);
        sync_gpu_target(color_surface(state.color_buffers[0].args[0]),
                        output.texture);
        apply_pending_clear(output.texture);
        if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr &&
            (state.draw_count <= 40 || state.draw_count % 2000 == 0)) {
            const auto value = color_surface(state.color_buffers[0].args[0]);
            std::fprintf(
                stderr,
                "DRAWTGT draw#%llu tex=%p image=%08X %ux%u "
                "ab=%08X+%u/%u mode=%u count=%u indices=%08X type=%u\n",
                static_cast<unsigned long long>(state.draw_count),
                static_cast<void*>(output.texture), value.image, value.width,
                value.height, state.attribute_buffers[0].address,
                state.attribute_buffers[0].size,
                state.attribute_buffers[0].stride, state.last_draw.mode,
                state.last_draw.count, state.last_draw.indices,
                state.last_draw.index_type);
        }
        if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr &&
            state.last_draw.mode == 0x13 && quad_logs_ < 24) {
            ++quad_logs_;
            const auto& ab = state.attribute_buffers[0];
            std::fprintf(stderr, "QUADVERT draw#%llu ab=%08X stride=%u",
                         static_cast<unsigned long long>(state.draw_count),
                         ab.address, ab.stride);
            const uint32_t floats =
                std::min<uint32_t>(16, ab.size / 4);
            for (uint32_t i = 0; i < floats; ++i) {
                std::fprintf(stderr, " %g",
                             as_float(mem_.read32(
                                 ab.address + i * 4, 0)));
            }
            std::fprintf(stderr, " tex=%08X\n",
                         state.pixel_texture_addresses[0]);
        }
        const auto& attribute = state.attribute_buffers[0];
        if (attribute.stride != 8 && attribute.stride != 32) {
            // ponytail: SDL_RenderGeometry is only the 2D fallback; skip 3D
            // layouts until the existing Latte translator is wired to SDL_GPU.
            return;
        }
        const uint32_t buffer_vertex_count = attribute.size / attribute.stride;
        const float normalized_scale =
            state.last_draw.count == 3 && buffer_vertex_count == 4 ? 2.0f
                                                                   : 1.0f;
        const auto source_indices = draw_indices(state.last_draw);
        const auto indices =
            triangle_indices(state.last_draw.mode, source_indices);
        uint32_t vertex_count = buffer_vertex_count;
        for (const int index : indices) {
            vertex_count =
                std::max(vertex_count, static_cast<uint32_t>(index) + 1u);
        }
        if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr &&
            state.draw_count <= 40) {
            std::fprintf(stderr, "DRAWARGS draw#%llu vertices=%u source=",
                         static_cast<unsigned long long>(state.draw_count),
                         vertex_count);
            for (uint32_t index : source_indices) {
                std::fprintf(stderr, "%u,", index);
            }
            std::fprintf(stderr, " texture=%08X\n",
                         state.pixel_texture_addresses[0]);
        }
        std::vector<SDL_Vertex> vertices(vertex_count);
        for (uint32_t index = 0; index < vertex_count; ++index) {
            const uint32_t address =
                attribute.address + index * attribute.stride;
            const float x = as_float(mem_.read32(address, 0));
            const float y = as_float(mem_.read32(address + 4, 0));
            float screen_x;
            float screen_y;
            float u;
            float v;
            if (attribute.stride == 8) {
                screen_x = x * output.width * normalized_scale;
                screen_y = y * output.height * normalized_scale;
                u = x * normalized_scale;
                v = y * normalized_scale;
            } else {
                screen_x = (x * 0.5f + 0.5f) * output.width;
                screen_y = (0.5f - y * 0.5f) * output.height;
                u = as_float(mem_.read32(address + 24, 0));
                v = as_float(mem_.read32(address + 28, 0));
            }
            vertices[index] = {
                {screen_x, screen_y},
                {1.0f, 1.0f, 1.0f, 1.0f},
                {u, v},
            };
        }
        SDL_Texture* texture =
            sampled_texture(state.pixel_texture_addresses[0]);
        if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr &&
            overlay_logs_ < 64) {
            for (size_t slot = 0;
                 slot < state.pixel_texture_addresses.size(); ++slot) {
                if (state.pixel_texture_addresses[slot] == 0) {
                    continue;
                }
                const auto bound =
                    surface(state.pixel_texture_addresses[slot]);
                if (bound.image != 0x1EBDE000u) {
                    continue;
                }
                ++overlay_logs_;
                const auto out_surface =
                    color_surface(state.color_buffers[0].args[0]);
                std::fprintf(stderr,
                             "OVERLAYDRAW draw#%llu slot=%zu out=%08X/%ux%u "
                             "mode=%u count=%u stride=%u v0=(%g,%g)\n",
                             static_cast<unsigned long long>(
                                 state.draw_count),
                             slot, out_surface.image, output.width,
                             output.height, state.last_draw.mode,
                             state.last_draw.count, attribute.stride,
                             as_float(mem_.read32(
                                 attribute.address, 0)),
                             as_float(mem_.read32(
                                 attribute.address + 4, 0)));
                break;
            }
        }
        if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr &&
            color_surface(state.color_buffers[0].args[0]).image == 0xF5807800u &&
            composite_logs_ < 24) {
            ++composite_logs_;
            const auto tex_surface =
                state.pixel_texture_addresses[0] != 0
                    ? surface(state.pixel_texture_addresses[0])
                    : Surface{};
            std::string slots;
            for (size_t slot = 0;
                 slot < state.pixel_texture_addresses.size(); ++slot) {
                if (state.pixel_texture_addresses[slot] != 0) {
                    const auto bound =
                        surface(state.pixel_texture_addresses[slot]);
                    char buffer[64];
                    std::snprintf(buffer, sizeof(buffer), " t%zu=%08X/%ux%u",
                                  slot, bound.image, bound.width,
                                  bound.height);
                    slots += buffer;
                }
            }
            std::fprintf(
                stderr,
                "COMPOSITE draw#%llu out=%ux%u self=%d verts=%zu idx=%zu%s\n",
                static_cast<unsigned long long>(state.draw_count),
                output.width, output.height,
                texture == output.texture ? 1 : 0, vertices.size(),
                indices.size(), slots.c_str());
        }
        if (texture == output.texture) {
            if (feedback_target_.texture == nullptr ||
                feedback_target_.width != output.width ||
                feedback_target_.height != output.height) {
                SDL_DestroyTexture(feedback_target_.texture);
                feedback_target_ = {
                    SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32,
                                      SDL_TEXTUREACCESS_TARGET,
                                      static_cast<int>(output.width),
                                      static_cast<int>(output.height)),
                    output.width,
                    output.height,
                };
                if (feedback_target_.texture == nullptr ||
                    !SDL_SetTextureScaleMode(feedback_target_.texture,
                                             SDL_SCALEMODE_LINEAR)) {
                    fail("SDL GX2 feedback target");
                }
            }
            if (!SDL_SetTextureBlendMode(output.texture, SDL_BLENDMODE_NONE) ||
                !SDL_SetRenderTarget(renderer_, feedback_target_.texture) ||
                !SDL_RenderTexture(renderer_, output.texture, nullptr,
                                   nullptr) ||
                !SDL_SetTextureBlendMode(output.texture,
                                         SDL_BLENDMODE_BLEND)) {
                fail("SDL GX2 feedback copy");
            }
            texture = feedback_target_.texture;
        }
        if (!SDL_SetRenderTarget(renderer_, output.texture) ||
            !SDL_RenderGeometry(renderer_, texture, vertices.data(),
                                static_cast<int>(vertices.size()),
                                indices.data(),
                                static_cast<int>(indices.size()))) {
            const auto max_index =
                indices.empty()
                    ? 0
                    : *std::max_element(indices.begin(), indices.end());
            throw std::runtime_error(
                "SDL GX2 draw: " + std::string{SDL_GetError()} +
                " [draw#" + std::to_string(state.draw_count) +
                " mode=" + std::to_string(state.last_draw.mode) +
                " count=" + std::to_string(state.last_draw.count) +
                " offset=" + std::to_string(state.last_draw.offset) +
                " vertices=" + std::to_string(vertices.size()) +
                " max_index=" + std::to_string(max_index) +
                " ab0_size=" + std::to_string(attribute.size) +
                " ab0_stride=" + std::to_string(attribute.stride) + "]");
        }
        if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr &&
            color_surface(state.color_buffers[0].args[0]).image == 0xF5807800u &&
            probe_logs_ < 8) {
            ++probe_logs_;
            SDL_SetRenderTarget(renderer_, output.texture);
            const SDL_Rect probe{static_cast<int>(output.width / 2),
                                 static_cast<int>(output.height / 2), 4, 4};
            if (SDL_Surface* shot = SDL_RenderReadPixels(renderer_, &probe);
                shot != nullptr) {
                const auto* px = static_cast<const uint8_t*>(shot->pixels);
                std::fprintf(stderr,
                             "PROBE draw#%llu fmt=%s px=%02X%02X%02X%02X\n",
                             static_cast<unsigned long long>(
                                 state.draw_count),
                             SDL_GetPixelFormatName(shot->format), px[0],
                             px[1], px[2], px[3]);
                SDL_DestroySurface(shot);
            }
        }
    }

    static bool swap_log_on() {
        static const bool on = mrt_active_enabled(NWII_CACHED_GETENV("NWIIU_SWAP_LOG"));
        return on;
    }
    static uint64_t exit_swap_target() {
        static const uint64_t value = parse_exit_swap(NWII_CACHED_GETENV("NWIIU_EXIT_SWAP"));
        return value;
    }
    // NWIIU_COMP_REPLICATE=<hex mask>: 1 = R8/BC4 replicate R (also "1"), bit1 = BC5 alpha reads G.
    static uint32_t comp_replicate_mask() {
        static const uint32_t mask = [] {
            return envparse::hex_mask(NWII_CACHED_GETENV("NWIIU_COMP_REPLICATE"), 3u, 0u);
        }();
        return mask;
    }
    static bool comp_replicate_on() { return comp_replicate_mask() != 0; }
    static bool mrt_blend_on() {
        static const bool on = mrt_active_enabled(NWII_CACHED_GETENV("NWIIU_MRT_BLEND"));
        return on;
    }
    static bool scan_srgb_on() {
        static const bool on = scan_srgb_enabled(NWII_CACHED_GETENV("NWIIU_SCAN_SRGB"));
        return on;
    }
    uint32_t scan_formats_logged_{};

    // pmflick: NWIIU_FRAME_DUMP_FROM / _TO restrict dumps to a swap window (the
    // skip-to-swap region otherwise dumps thousands of empty frames), and
    // NWIIU_FRAME_DUMP_CROP=x,y,w,h writes only that rectangle of the scan frame.
    static bool frame_dump_window_open(uint64_t swap) {
        static const uint64_t from = [] {
            const char* v = NWII_CACHED_GETENV("NWIIU_FRAME_DUMP_FROM");
            return v ? std::strtoull(v, nullptr, 10) : uint64_t{0};
        }();
        static const uint64_t to = [] {
            const char* v = NWII_CACHED_GETENV("NWIIU_FRAME_DUMP_TO");
            return v ? std::strtoull(v, nullptr, 10) : ~uint64_t{0};
        }();
        return swap >= from && swap <= to;
    }
    struct FrameDumpCrop {
        bool valid{};
        uint32_t x{}, y{}, w{}, h{};
    };
    static FrameDumpCrop frame_dump_crop(uint32_t width, uint32_t height,
                                         uint32_t k = 1) {
        static const FrameDumpCrop parsed = [] {
            FrameDumpCrop c;
            const char* v = NWII_CACHED_GETENV("NWIIU_FRAME_DUMP_CROP");
            unsigned x = 0, y = 0, w = 0, h = 0;
            if (v && std::sscanf(v, "%u,%u,%u,%u", &x, &y, &w, &h) == 4 &&
                w > 0 && h > 0) {
                c.valid = true;
                c.x = x; c.y = y; c.w = w; c.h = h;
            }
            return c;
        }();
        FrameDumpCrop c = parsed;
        // pmload: the crop is given in guest pixels; a NWIIU_RES_SCALE frame is k x larger.
        c.x *= k; c.y *= k; c.w *= k; c.h *= k;
        if (c.valid && (c.x + c.w > width || c.y + c.h > height)) {
            c.valid = false;
        }
        return c;
    }
    static bool scan_async_on() {
        static const bool on =
            scan_async_enabled(NWII_CACHED_GETENV("NWIIU_SCAN_ASYNC"));
        return on;
    }
    static int scan_async_level_on() {
        static const int level =
            scan_async_level(NWII_CACHED_GETENV("NWIIU_SCAN_ASYNC"));
        return level;
    }

    // Resolves the oldest in-flight scan readback: encode + upload into its
    // scan texture. Blocks on the fence only when `wait` is set.
    bool scan_async_resolve_oldest(bool wait) {
        return nwii::runtime::scan_async_resolve_oldest(
            scan_ring_, wait,
            [&](std::size_t i) { return gpu_->async_read_ready(scan_slots_[i].read); },
            [&](std::size_t i) { scan_async_resolve_slot(i); });
    }
    void scan_async_resolve_slot(std::size_t index) {
        auto& slot = scan_slots_[index];
        auto& destination = scan_targets_[slot.scan_target];
        const bool keep = destination.texture != nullptr &&
                          destination.width == slot.width * slot.up &&
                          destination.height == slot.height * slot.up &&
                          destination.static_texture;
        gpu_->finish_download_async(
            slot.read, [&](const uint8_t* raw, size_t) {
                if (!keep) {
                    return;  // the scan target was resized meanwhile
                }
                if (slot.plain) {
                    // NWIIU_SCAN_ASYNC=2: RGBA8 texels are the presented bytes
                    // (the sync path's download + no transfer).
                    const size_t bytes = static_cast<size_t>(slot.width) * slot.height * 4;
                    destination.pixels.resize(bytes);
                    std::memcpy(destination.pixels.data(), raw, bytes);
                } else if (scan_copy_fast_on()) {
                    // heapscan: same bytes, reused buffer, row bands in parallel
                    encode_raw_to_srgb_rgba8_into(
                        slot.format, slot.bytes_per_texel, raw,
                        static_cast<size_t>(slot.width) * slot.height,
                        destination.pixels, kScanCopyBands);
                } else {
                    destination.pixels = encode_raw_to_srgb_rgba8(
                        slot.format, slot.bytes_per_texel, raw,
                        static_cast<size_t>(slot.width) * slot.height);
                }
                destination.present = present_upscale(slot.width, slot.height, slot.up,
                                                       destination.pixels);
            });
        if (keep && destination.present == nullptr &&
            !SDL_UpdateTexture(destination.texture, nullptr,
                               destination.pixels.data(),
                               static_cast<int>(slot.width * slot.up * 4))) {
            fail("SDL GPU scan async upload");
        }
        if (keep) {
            ++destination.revision;
        }
    }
    // Brings the scan textures/pixels fully up to date (frame dumps, shutdown,
    // any synchronous scan writer).
    void scan_async_drain() {
        nwii::runtime::scan_async_drain(
            scan_ring_,
            [&](std::size_t i) { return gpu_->async_read_ready(scan_slots_[i].read); },
            [&](std::size_t i) { scan_async_resolve_slot(i); });
    }

    static bool scan_skip_drc_on() {
        static const bool on = scan_srgb_enabled(
            NWII_CACHED_GETENV("NWIIU_SCAN_SKIP_DRC"));
        return on;
    }

    void copy_to_scan(const Gx2State& state) {
        const uint32_t descriptor = state.last_scan_copy.args[0];
        const uint32_t scan_target = state.last_scan_copy.args[1];
        if (descriptor == 0 || scan_target >= scan_targets_.size()) {
            return;
        }
        if (scan_target == 1) {
            load_tv_copied_ = true;  // pmload: the TV scan target got a frame this swap
        }
        // pmspeed NWIIU_SCAN_SKIP_DRC=1: nothing presents or dumps the GamePad
        // scan target when it is hidden and NWIIU_DRC_DUMP is absent, so its
        // GPU readback (a device-wide wait + CPU encode, ~half of the scan
        // copy cost) is skipped.
        if (scan_target == 4 && scan_skip_drc_on() &&
            !gamepad_display_.visible() &&
            NWII_CACHED_GETENV("NWIIU_DRC_DUMP") == nullptr) {
            return;
        }
        const auto value = surface(descriptor);
        if (gpu_copy_on_) {
            flush_gpu_clear(target_key(value));
        }
        if (const auto gpu_source = gpu_targets_.find(target_key(value));
            gpu_source != gpu_targets_.end()) {
            auto& destination = scan_targets_[scan_target];
            // pmload NWIIU_RES_SCALE: the presented scan texture keeps the GPU
            // size of the target (2x), the guest-size scan buffer is separate.
            // hitches review: one pure sizing function (gx2_scan_convert.h)
            const ScanSyncSize scan_size = scan_sync_size(
                value.width, value.height, gpu_source->second.scale,
                present_up(scan_target, gpu_source->second.scale));
            const uint32_t scan_up = scan_size.up;
            const uint32_t scan_w = scan_size.present_w;
            const uint32_t scan_h = scan_size.present_h;
            if (destination.texture == nullptr ||
                destination.width != scan_w ||
                destination.height != scan_h ||
                !destination.static_texture) {
                SDL_DestroyTexture(destination.texture);
                destination.texture = SDL_CreateTexture(
                    renderer_, SDL_PIXELFORMAT_RGBA32,
                    SDL_TEXTUREACCESS_STATIC,
                    static_cast<int>(scan_w),
                    static_cast<int>(scan_h));
                destination.width = scan_w;
                destination.height = scan_h;
                destination.static_texture = true;
                if (destination.texture == nullptr ||
                    !SDL_SetTextureScaleMode(destination.texture,
                                             SDL_SCALEMODE_LINEAR) ||
                    !SDL_SetTextureBlendMode(destination.texture,
                                             SDL_BLENDMODE_NONE)) {
                    fail("SDL GPU scan target");
                }
            }
            // pmfix3 NWIIU_SCAN_SRGB: the TV/DRC scan buffer is sRGB-typed
            // (GX2SetTVBuffer format 0x4xx); the copy from a linear colour
            // buffer encodes. Float sources are read back in their own format.
            ScanTransfer scan_xfer = ScanTransfer::none;
            if (scan_srgb_on()) {
                const auto& scan_state = scan_target == 4 ? state.drc_scan_buffer
                                                          : state.tv_scan_buffer;
                scan_xfer = scan_transfer(value.format, scan_state.format);
                if (scan_formats_logged_++ < 4) {
                    std::fprintf(stderr,
                                 "SCAN-FORMAT target=%u scan=%X source=%X xfer=%s\n",
                                 scan_target, scan_state.format, value.format,
                                 scan_xfer == ScanTransfer::encode ? "encode"
                                 : scan_xfer == ScanTransfer::decode ? "decode"
                                                                     : "none");
                }
            }
            // pm-mfx step 3 NWIIU_UPSCALE_GPU_INPUT: no readback at all; the
            // scaler reads the target on the shared SDL_GPU Metal device.
            if (SDL_Texture* zc = present_upscale_gpu(
                    gpu_source->second, scan_size.in_w, scan_size.in_h, scan_up, scan_xfer)) {
                destination.present = zc;
                // 1x-size placeholder (dumps read the ring surface back)
                destination.pixels.resize(static_cast<size_t>(scan_size.in_w) *
                                          scan_size.in_h * 4);
                return;
            }
            std::vector<uint8_t> pixels;
            const bool async_plain = scan_async_plain(
                scan_async_level_on(), scan_target, scan_xfer != ScanTransfer::none,
                SplashGpu::is_rgba8_family(gpu_source->second.format));
            if (async_plain ||
                scan_async_eligible(
                    scan_async_on(), scan_target,
                    scan_xfer == ScanTransfer::encode,
                    SplashGpu::is_rgba8_family(gpu_source->second.format))) {
                const auto& t = gpu_source->second;
                // Resolve whatever the GPU has finished; block only when every
                // slot is still in flight.
                const auto index = scan_async_acquire(
                    scan_ring_, scan_async_blocked_,
                    [&](std::size_t i) { return gpu_->async_read_ready(scan_slots_[i].read); },
                    [&](std::size_t i) { scan_async_resolve_slot(i); });
                auto& slot = scan_slots_[index];
                slot.read = gpu_->begin_download_raw_async(t, true);
                slot.format = t.format;
                slot.bytes_per_texel = SplashGpu::texel_bytes(t.format);
                slot.scan_target = scan_target;
                slot.plain = async_plain;
                slot.width = t.width * t.scale;
                slot.height = t.height * t.scale;
                slot.up = scan_up;
                scan_ring_.submitted();
                if (destination.pixels.empty()) {
                    scan_async_drain();  // nothing to show yet: first frame sync
                }
                return;
            }
            // Any synchronous writer must not be overtaken by older frames.
            scan_async_drain();
            if (scan_xfer == ScanTransfer::encode &&
                !SplashGpu::is_rgba8_family(gpu_source->second.format)) {
                const auto& t = gpu_source->second;
                const auto raw = gpu_->download_raw(t, true);
                // hitches: the readback holds the target's texels (in_w x
                // in_h); scan_w x scan_h also carries the present factor.
                pixels = scan_sync_encode(t.format, SplashGpu::texel_bytes(t.format), raw,
                                          scan_size);
            } else {
                pixels = gpu_->download(gpu_source->second, true);
                scan_convert_rgba8(scan_xfer, pixels.data(), pixels.size() / 4);
            }
            destination.present =
                present_upscale(scan_size.in_w, scan_size.in_h, scan_up, pixels);
            destination.pixels = pixels;
            if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr &&
                scan_copies_ < 8) {
                uint8_t max_rgb = 0;
                size_t visible = 0;
                for (size_t i = 0; i + 3 < pixels.size(); i += 4) {
                    const uint8_t rgb = std::max(
                        pixels[i], std::max(pixels[i + 1], pixels[i + 2]));
                    max_rgb = std::max(max_rgb, rgb);
                    visible += rgb != 0;
                }
                ++scan_copies_;
                std::fprintf(stderr,
                             "GPU-SCANCOPY image=%08X scan=%u rgb=%u visible=%zu\n",
                             value.image, scan_target, max_rgb, visible);
            }
            if (destination.present == nullptr &&
                !SDL_UpdateTexture(destination.texture, nullptr,
                                   pixels.data(),
                                   static_cast<int>(scan_w * 4))) {
                fail("SDL GPU scan download");
            }
            ++destination.revision;
            return;
        }
        for (const auto& [candidate_key, candidate] : gpu_targets_) {
            if (std::get<0>(candidate_key) != value.image ||
                std::get<3>(candidate_key) != value.format ||
                std::get<4>(candidate_key) != value.image_size ||
                std::get<5>(candidate_key) != value.mode ||
                std::get<6>(candidate_key) != value.swizzle ||
                std::get<7>(candidate_key) != value.pitch) {
                continue;
            }
            auto& destination = scan_targets_[scan_target];
            if (destination.texture == nullptr ||
                destination.width != std::get<1>(candidate_key) ||
                destination.height != std::get<2>(candidate_key) ||
                !destination.static_texture) {
                SDL_DestroyTexture(destination.texture);
                destination.texture = SDL_CreateTexture(
                    renderer_, SDL_PIXELFORMAT_RGBA32,
                    SDL_TEXTUREACCESS_STATIC,
                    static_cast<int>(std::get<1>(candidate_key)),
                    static_cast<int>(std::get<2>(candidate_key)));
                destination.width = std::get<1>(candidate_key);
                destination.height = std::get<2>(candidate_key);
                destination.static_texture = true;
                if (destination.texture == nullptr ||
                    !SDL_SetTextureScaleMode(destination.texture,
                                             SDL_SCALEMODE_LINEAR) ||
                    !SDL_SetTextureBlendMode(destination.texture,
                                             SDL_BLENDMODE_NONE)) {
                    fail("SDL GPU scan view");
                }
            }
            scan_async_drain();
            if (gpu_copy_on_) {
                flush_gpu_clear(candidate_key);
            }
            const auto pixels = gpu_->download(candidate);
            destination.pixels = pixels;
            destination.present = nullptr;
            if (!SDL_UpdateTexture(
                    destination.texture, nullptr, pixels.data(),
                    static_cast<int>(std::get<1>(candidate_key) * 4u))) {
                fail("SDL GPU scan view upload");
            }
            ++destination.revision;
            if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr) {
                std::fprintf(stderr,
                             "GPU-SCANCOPY-ALIAS image=%08X source=%ux%u scan=%ux%u allocated=%ux%u bytes=%zu scan=%u\n",
                             value.image, std::get<1>(candidate_key),
                             std::get<2>(candidate_key), value.width,
                             value.height, destination.width,
                             destination.height, destination.pixels.size(),
                             scan_target);
                if (scan_target == 1 && scan_probe_logs_ < 8) {
                    uint8_t max_rgb = 0;
                    size_t visible = 0;
                    for (size_t i = 0; i + 3 < pixels.size(); i += 4) {
                        const uint8_t rgb = std::max(
                            pixels[i], std::max(pixels[i + 1], pixels[i + 2]));
                        max_rgb = std::max(max_rgb, rgb);
                        visible += rgb != 0;
                    }
                    ++scan_probe_logs_;
                    std::fprintf(stderr,
                                 "SCANALIAS-PROBE copy#%llu src_rgb=%u "
                                 "src_visible=%zu src_first=%u,%u,%u,%u "
                                 "uploaded=1\n",
                                 static_cast<unsigned long long>(
                                     state.scan_copy_count),
                                 max_rgb, visible, pixels[0], pixels[1],
                                 pixels[2], pixels[3]);
                }
            }
            return;
        }
        scan_async_drain();
        const auto source = targets_.find(target_key(value));
        if (source == targets_.end()) {
            if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr) {
                std::fprintf(stderr,
                             "SCANMISS image=%08X %ux%u fmt=%08X scan=%u "
                             "targets=%zu\n",
                             value.image, value.width, value.height,
                             value.format, scan_target, targets_.size());
            }
            return;
        }
        if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr &&
            (scan_copies_ < 40 || state.scan_copy_count % 500 == 0)) {
            ++scan_copies_;
            std::fprintf(stderr,
                         "SCANCOPY image=%08X %ux%u -> scan=%u tex=%p\n",
                         value.image, value.width, value.height, scan_target,
                         static_cast<void*>(source->second.texture));
        }
        auto& destination = scan_targets_[scan_target];
        if (destination.texture == nullptr ||
            destination.width != source->second.width ||
            destination.height != source->second.height ||
            destination.static_texture) {
            SDL_DestroyTexture(destination.texture);
            destination.texture = SDL_CreateTexture(
                renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET,
                static_cast<int>(source->second.width),
                static_cast<int>(source->second.height));
            destination.width = source->second.width;
            destination.height = source->second.height;
            destination.static_texture = false;
            destination.pixels.clear();
            if (destination.texture == nullptr ||
                !SDL_SetTextureScaleMode(destination.texture,
                                         SDL_SCALEMODE_LINEAR)) {
                fail("SDL GX2 scan target");
            }
        }
        destination.present = nullptr;
        if (!SDL_SetTextureBlendMode(source->second.texture,
                                     SDL_BLENDMODE_NONE) ||
            !SDL_SetRenderTarget(renderer_, destination.texture) ||
            !SDL_RenderTexture(renderer_, source->second.texture, nullptr,
                               nullptr) ||
            !SDL_SetTextureBlendMode(source->second.texture,
                                     SDL_BLENDMODE_BLEND)) {
            fail("SDL GX2 scan copy");
        }
        ++destination.revision;
        if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr && scan_target == 1 &&
            (scan_probe_logs_ < 8 || state.scan_copy_count % 500 == 0)) {
            ++scan_probe_logs_;
            const SDL_Rect probe{
                static_cast<int>(destination.width / 2),
                static_cast<int>(destination.height / 2), 1, 1};
            SDL_SetRenderTarget(renderer_, destination.texture);
            uint32_t dst_px = 0;
            if (SDL_Surface* shot = SDL_RenderReadPixels(renderer_, &probe);
                shot != nullptr) {
                dst_px = *static_cast<const uint32_t*>(shot->pixels);
                SDL_DestroySurface(shot);
            }
            SDL_SetRenderTarget(renderer_, source->second.texture);
            uint32_t src_px = 0;
            if (SDL_Surface* shot = SDL_RenderReadPixels(renderer_, &probe);
                shot != nullptr) {
                src_px = *static_cast<const uint32_t*>(shot->pixels);
                SDL_DestroySurface(shot);
            }
            std::fprintf(stderr, "SCANPROBE scancopy#%llu src=%08X dst=%08X\n",
                         static_cast<unsigned long long>(state.scan_copy_count), src_px,
                         dst_px);
        }
    }

    // ---- native movie path, direct tier (NWIIU_NATIVE_MOVIE=2) ----
    bool movie_active() const {
        return native_movie::direct_enabled() && native_movie::store().active();
    }

    // True when the draw must not execute (direct presentation covers it).
    bool movie_on_draw(const Gx2State& state) {
        if (!state.color_buffers[0].valid) {
            return false;
        }
        native_movie::DrawInfo info;
        const auto target_surface = color_surface(state.color_buffers[0].args[0]);
        info.target_image = target_surface.image;
        movie_sampled_.clear();
        try {
            const auto* translated_ptr = cached_shader_or_null(state);
            if (translated_ptr == nullptr) {
                return false;  // NWIIU_SHADER_ASYNC: translating; gpu_draw skips
            }
            const auto& translated = *translated_ptr;
            for (const uint32_t slot : translated.ps_sampler_slots) {
                if (slot >= state.pixel_texture_addresses.size() ||
                    state.pixel_texture_addresses[slot] == 0) {
                    continue;
                }
                const auto value = surface(state.pixel_texture_addresses[slot]);
                if (value.image == 0) {
                    continue;
                }
                if (const auto tag = movie_tag(value)) {
                    info.movie_serial = tag->serial;
                } else {
                    movie_sampled_.push_back(value.image);
                }
            }
        } catch (const std::exception&) {
            // Unknown shader: classified by its target only.
        }
        info.sampled_images = movie_sampled_;
        const bool blend = ((state.cb_color_control >> 8) & 1u) != 0;
        const float view_w = std::fabs(as_float(state.viewport.args[2]));
        const float view_h = std::fabs(as_float(state.viewport.args[3]));
        info.opaque_fullscreen =
            !blend && state.last_draw.count <= 6 &&
            (!state.viewport.valid ||
             (view_w + 1.0f >= static_cast<float>(target_surface.width) &&
              view_h + 1.0f >= static_cast<float>(target_surface.height)));
        const auto action = movie_cls_.on_draw(info);
        if (NWII_CACHED_GETENV("NWIIU_NATIVE_MOVIE_TRACE") != nullptr &&
            (info.movie_serial.has_value() || movie_trace_logs_ < 400) &&
            movie_trace_logs_++ < 2000) {
            std::fprintf(
                stderr,
                "NATIVE-MOVIE draw#%llu swap=%llu target=%08X %ux%u serial=%d "
                "sampled=%zu blend=%d count=%u vp=%d %gx%g full=%d direct=%d "
                "action=%s\n",
                static_cast<unsigned long long>(state.draw_count),
                static_cast<unsigned long long>(swap_count_),
                info.target_image, target_surface.width, target_surface.height,
                info.movie_serial.has_value()
                    ? static_cast<int>(*info.movie_serial) : -1,
                movie_sampled_.size(), blend ? 1 : 0, state.last_draw.count,
                state.viewport.valid ? 1 : 0, view_w, view_h,
                info.opaque_fullscreen ? 1 : 0, movie_cls_.direct() ? 1 : 0,
                action == native_movie::Action::skip ? "skip" : "execute");
        }
        if (action == native_movie::Action::skip) {
            ++movie_skipped_;
            return true;
        }
        return false;
    }

    // True when the scan copy is replaced by direct presentation.
    bool movie_on_scan(const Gx2State& state) {
        const uint32_t descriptor = state.last_scan_copy.args[0];
        if (descriptor == 0) {
            return false;
        }
        const auto serial =
            movie_cls_.on_scan_copy(surface(descriptor).image);
        if (!serial.has_value()) {
            return false;
        }
        if (state.last_scan_copy.args[1] == 1) {
            movie_present_ = serial;
        }
        return true;
    }

    // NWIIU_NATIVE_MOVIE_MATRIX=bt601_full|bt601|bt709 (default bt709) and
    // NWIIU_NATIVE_MOVIE_GAMMA (default 1; Color Splash's movie shader ends
    // in pow(x, 2.2), so its profile uses 2.2 to match the game picture).
    static native_movie::ConvertParams movie_params() {
        const char* matrix = NWII_CACHED_GETENV("NWIIU_NATIVE_MOVIE_MATRIX");
        const char* gamma = NWII_CACHED_GETENV("NWIIU_NATIVE_MOVIE_GAMMA");
        // pmfix3: with NWIIU_SCAN_SRGB the game's pow(x, 2.2) movie output is
        // the linear value the scan-out encode turns back into the video
        // value, so the direct present must not apply the power itself.
        return native_movie::params_for(
            matrix == nullptr ? "" : matrix,
            gamma == nullptr || scan_srgb_on()
                ? 1.0f
                : std::max(0.1f, std::strtof(gamma, nullptr)));
    }

    bool movie_present(uint32_t serial) {
        auto frame = native_movie::store().find(serial);
        if (frame == nullptr) {
            frame = movie_last_;
        }
        if (frame == nullptr) {
            return false;
        }
        if (movie_texture_ == nullptr || movie_width_ != frame->width ||
            movie_height_ != frame->height) {
            SDL_DestroyTexture(movie_texture_);
            const SDL_PropertiesID props = SDL_CreateProperties();
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER,
                                  SDL_PIXELFORMAT_RGBA32);
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER,
                                  SDL_TEXTUREACCESS_STREAMING);
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER,
                                  frame->width);
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER,
                                  frame->height);
            movie_texture_ = SDL_CreateTextureWithProperties(renderer_, props);
            SDL_DestroyProperties(props);
            if (movie_texture_ == nullptr ||
                !SDL_SetTextureScaleMode(movie_texture_,
                                         SDL_SCALEMODE_LINEAR) ||
                !SDL_SetTextureBlendMode(movie_texture_, SDL_BLENDMODE_NONE)) {
                fail("SDL native movie texture");
            }
            movie_width_ = frame->width;
            movie_height_ = frame->height;
            movie_nv12_serial_ = 0;
        }
        if (movie_nv12_serial_ != frame->serial) {
            native_movie::nv12_to_rgba(*frame, movie_params(), movie_rgba_);
            if (!SDL_UpdateTexture(movie_texture_, nullptr, movie_rgba_.data(),
                                   static_cast<int>(frame->width * 4))) {
                fail("SDL native movie upload");
            }
            movie_nv12_serial_ = frame->serial;
        }
        movie_last_ = frame;
        if (const char* dir = NWII_CACHED_GETENV("NWIIU_FRAME_DUMP")) {
            const char* text = NWII_CACHED_GETENV("NWIIU_FRAME_DUMP_INTERVAL");
            const uint64_t interval = text == nullptr
                ? uint64_t{64}
                : std::max<uint64_t>(1, std::strtoull(text, nullptr, 10));
            // pmspike: the movie path honours NWIIU_FRAME_DUMP_FROM/_TO like the
            // scan path (INTV=1 with a window dumped every movie frame and
            // filled b2's disk on 2026-11-29).
            if (swap_count_ % interval == 0 && frame_dump_window_open(swap_count_)) {
                std::filesystem::create_directories(dir);
                SDL_Texture* shot_target = SDL_CreateTexture(
                    renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET,
                    static_cast<int>(frame->width),
                    static_cast<int>(frame->height));
                if (shot_target != nullptr &&
                    SDL_SetRenderTarget(renderer_, shot_target) &&
                    SDL_RenderTexture(renderer_, movie_texture_, nullptr,
                                      nullptr)) {
                    if (SDL_Surface* shot =
                            SDL_RenderReadPixels(renderer_, nullptr)) {
                        const auto path =
                            std::filesystem::path(dir) /
                            ("frame_" + std::to_string(swap_count_) + ".bmp");
                        SDL_SaveBMP(shot, path.string().c_str());
                        SDL_DestroySurface(shot);
                    }
                }
                SDL_SetRenderTarget(renderer_, nullptr);
                SDL_DestroyTexture(shot_target);
                std::fprintf(stderr,
                             "FRAME swap=%llu native-movie serial=%u\n",
                             static_cast<unsigned long long>(swap_count_),
                             frame->serial);
            }
        }
        gamepad_display_.clear_touch_area();
        if (!present_geometry::window_presentable(SDL_GetWindowFlags(window_))) {
            return true;
        }
        int output_width = 0;
        int output_height = 0;
        if (!SDL_GetRenderOutputSize(renderer_, &output_width,
                                     &output_height)) {
            fail("SDL_GetRenderOutputSize");
        }
        const SDL_FRect destination = present_geometry::tv(output_width, output_height);
        if (!SDL_SetRenderTarget(renderer_, nullptr) ||
            !SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255) ||
            !SDL_RenderClear(renderer_) ||
            !SDL_RenderTexture(renderer_, movie_texture_, nullptr,
                               &destination) ||
            !draw_audio_button() ||
            !SDL_RenderPresent(renderer_)) {
            fail("SDL native movie present");
        }
        if (++movie_presents_ % 300 == 1) {
            std::fprintf(stderr,
                         "NATIVE-MOVIE presents=%llu skipped-draws=%llu "
                         "swap=%llu serial=%u\n",
                         static_cast<unsigned long long>(movie_presents_),
                         static_cast<unsigned long long>(movie_skipped_),
                         static_cast<unsigned long long>(swap_count_),
                         frame->serial);
        }
        return true;
    }

    // Called once per swap: retire the store after a long time with no tagged
    // texture and no open decoder session (frees ~50 MB, no stale frames).
    void movie_swap_housekeeping() {
        if (!native_movie::enabled() || !native_movie::store().active()) {
            return;
        }
        if (movie_tag_seen_) {
            movie_tag_seen_ = false;
            movie_idle_swaps_ = 0;
            return;
        }
        if (++movie_idle_swaps_ >= 120 &&
            !native_movie::store().session_open()) {
            native_movie::store().retire();
            movie_last_.reset();
            movie_tex_serials_.clear();
            movie_idle_swaps_ = 0;
            std::fprintf(stderr, "NATIVE-MOVIE store retired swap=%llu\n",
                         static_cast<unsigned long long>(swap_count_));
        }
    }

    void swap(const Gx2State& state) {
        target_dump_flush();  // pmfix: last group of the dumped swap
        if (swap_log_on()) {  // pmfix3 NWIIU_SWAP_LOG=1: draws per swap
            std::fprintf(stderr, "SWAPLOG swap=%llu draws=%llu\n",
                         static_cast<unsigned long long>(swap_count_),
                         static_cast<unsigned long long>(state.draw_count - swap_base_draw_));
        }
        ++swap_count_;
        swap_base_draw_ = state.draw_count;
        if (swap_count_ % progress::kLiveCountSwaps == 0) {  // csshaderlist S0
            std::fprintf(stderr, "%s\n",
                         progress::live_count_line(progress::read(), swap_count_,
                                                   "periodic").c_str());
        }
        if (prep_draw_mode_ != prepdraw::Mode::Off) {  // pm-prepdraw stage 0/1
            prep_draw_.end_swap(swap_count_);
            if (prep_draw_mode_ != prepdraw::Mode::Profile) {
                size_t bytes = 0;
                prep_draw_.for_each([&](const PrepRecord& r) { bytes += r.bytes; });
                prep_draw_bytes_ = bytes;
                if (bytes > prep_draw_budget_) {
                    prep_draw_.drop_idle(swap_count_, 2);
                }
            }
            if (swap_count_ % 150 == 0) {
                std::fprintf(stderr, "%s\n",
                             prepdraw::stats_line(swap_count_, prep_draw_.stats(),
                                                  prep_draw_.size()).c_str());
                prep_draw_.stats() = {};
            }
        }
        flightrec::note_swap(state.draw_count);
        if (native_movie::enabled()) {
            movie_swap_housekeeping();
            const auto serial = std::exchange(movie_present_, std::nullopt);
            movie_cls_.on_swap();
            if (serial.has_value() && movie_present(*serial)) {
                return;
            }
        }
        if (NWII_CACHED_GETENV("NWIIU_FRAG_DUMP") != nullptr && dbg_ub_addr_ != 0 &&
            swap_count_ % 20 == 0) {
            std::fprintf(stderr, "UB-AT-SWAP swap=%llu addr=%08X:", 
                         static_cast<unsigned long long>(swap_count_), dbg_ub_addr_);
            for (uint32_t i = 0; i < 12; ++i)
                std::fprintf(stderr, " %g", std::bit_cast<float>(mem_.read32(dbg_ub_addr_ + i * 4, 0)));
            std::fputc('\n', stderr);
        }
        auto& source = scan_targets_[1];
        const auto& drc = scan_targets_[4];
        static const uint64_t dump_interval = [] {
            const char* value = NWII_CACHED_GETENV("NWIIU_FRAME_DUMP_INTERVAL");
            return value == nullptr
                       ? uint64_t{64}
                       : std::max(uint64_t{1}, static_cast<uint64_t>(
                                                       std::strtoull(
                                                           value, nullptr, 10)));
        }();
        if (const char* dir = NWII_CACHED_GETENV("NWIIU_FRAME_DUMP");
            dir != nullptr && swap_count_ % dump_interval == 0 &&
            frame_dump_window_open(swap_count_)) {
            scan_async_drain();  // dumps always show the current swap's frame
            if (source.present != nullptr && mfx_zc_slot_ >= 0) {
                mfx_.read_surface(static_cast<uint32_t>(mfx_zc_slot_), source.pixels);
            }
            std::filesystem::create_directories(dir);
            std::fprintf(stderr,
                         "FRAME swap=%llu scan1=%p %ux%u bytes=%zu draw_count=%llu "
                         "scan_copy_count=%llu flush_count=%u "
                         "vsync_wait_count=%llu\n",
                         static_cast<unsigned long long>(swap_count_),
                         static_cast<void*>(source.texture), source.width,
                         source.height, source.pixels.size(),
                         static_cast<unsigned long long>(state.draw_count),
                         static_cast<unsigned long long>(
                             state.scan_copy_count),
                         state.flush_count,
                         static_cast<unsigned long long>(
                             state.vsync_wait_count));
            auto dump_texture = [&](Target& target,
                                    const std::string& name) {
                if (target.texture == nullptr) {
                    return;
                }
                SDL_Surface* shot = nullptr;
                uint32_t crop_k = 1;
                for (const auto& t : res_cfg_.targets) {
                    if (res_cfg_.on() && target.width == t.w * res_cfg_.scale &&
                        target.height == t.h * res_cfg_.scale) {
                        crop_k = res_cfg_.scale;
                    }
                }
                const auto crop = frame_dump_crop(target.width, target.height, crop_k);
                if (name == "frame" && crop.valid && target.static_texture &&
                    !target.pixels.empty()) {
                    // pmflick NWIIU_FRAME_DUMP_CROP=x,y,w,h: dump only a sub-rectangle.
                    shot = SDL_CreateSurfaceFrom(
                        static_cast<int>(crop.w), static_cast<int>(crop.h),
                        SDL_PIXELFORMAT_RGBA32,
                        target.pixels.data() +
                            (static_cast<size_t>(crop.y) * target.width + crop.x) * 4,
                        static_cast<int>(target.width * 4));
                } else if (target.static_texture && !target.pixels.empty()) {
                    shot = SDL_CreateSurfaceFrom(
                        static_cast<int>(target.width),
                        static_cast<int>(target.height),
                        SDL_PIXELFORMAT_RGBA32, target.pixels.data(),
                        static_cast<int>(target.width * 4));
                } else if (SDL_SetRenderTarget(renderer_, target.texture)) {
                    shot = SDL_RenderReadPixels(renderer_, nullptr);
                }
                if (shot != nullptr) {
                    const auto path =
                        std::filesystem::path(dir) /
                        (name + "_" + std::to_string(swap_count_) + ".bmp");
                    SDL_SaveBMP(shot, path.string().c_str());
                    SDL_DestroySurface(shot);
                }
            };
            dump_texture(source, "frame");
            if (NWII_CACHED_GETENV("NWIIU_DRC_DUMP") != nullptr) {
                // wwhd3: GamePad (scan target 4) frame next to the TV frame.
                dump_texture(scan_targets_[4], "drc");
            }
            if (swap_count_ == 128) {
                size_t index = 0;
                for (auto& [key, target] : targets_) {
                    char name[64];
                    std::snprintf(name, sizeof(name), "target%zu_%08X_%ux%u",
                                  index++, std::get<0>(key), target.width,
                                  target.height);
                    dump_texture(target, name);
                }
            }
        }
        const loadscreen::View load_view = load_overlay_step();
        if (source.texture == nullptr && !load_view.show) {
            return;
        }
        const char* dump_dir = present_dump_directory();
        // Skip the backbuffer work before SDL can wait on an occluded Metal
        // drawable. Keep guest rendering, audio, and a visible GamePad running.
        if (dump_dir == nullptr &&
            !present_geometry::window_presentable(SDL_GetWindowFlags(window_))) {
            if (gamepad_display_.layout() == GamePadLayout::corner) {
                gamepad_display_.clear_touch_area();
            }
            gamepad_display_.present_popup(drc.texture, drc.width, drc.height,
                                           drc.pixels, drc.revision);
            return;
        }
        int output_width = 0;
        int output_height = 0;
        if (!SDL_GetRenderOutputSize(renderer_, &output_width,
                                     &output_height)) {
            fail("SDL_GetRenderOutputSize");
        }
        const SDL_FRect destination = present_geometry::tv(output_width, output_height);
        // pmload: while the frame is not a valid game picture the loading card
        // replaces it (cross-fades back over load_view.alpha).
        if (!SDL_SetRenderTarget(renderer_, nullptr) ||
            !SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255) ||
            !SDL_RenderClear(renderer_) ||
            (source.texture != nullptr && !(load_view.show && load_view.alpha >= 1.0f) &&
             !SDL_RenderTexture(renderer_,
                                source.present != nullptr ? source.present : source.texture,
                                nullptr, &destination)) ||
            !gamepad_display_.draw_corner(drc.texture, drc.width, drc.height, destination,
                                         output_width, output_height)) {
            fail("SDL GX2 present");
        }
        if (load_view.show) {
            draw_load_card(load_view);
        }
        if (!draw_progress_overlay()) {
            fail("SDL GX2 present");
        }
        if (!draw_audio_button()) fail("SDL audio button");
        if (dump_dir != nullptr) present_dump(dump_dir);
        if (!SDL_RenderPresent(renderer_)) {
            fail("SDL GX2 present");
        }
        gamepad_display_.present_popup(drc.texture, drc.width, drc.height,
                                       drc.pixels, drc.revision);
    }

    // pmload NWIIU_PRESENT_DUMP=dir: the composited window frame (what the user
    // sees: scaled game frame + loading card / compile card) as
    // present_<swap>.bmp, every NWIIU_FRAME_DUMP_INTERVAL swaps inside the
    // NWIIU_FRAME_DUMP_FROM/_TO window. Optional NWIIU_PRESENT_DUMP_CROP=x,y,w,h
    // in window pixels.
    const char* present_dump_directory() const {
        const char* dir = NWII_CACHED_GETENV("NWIIU_PRESENT_DUMP");
        if (dir == nullptr) {
            return nullptr;
        }
        static const uint64_t interval = [] {
            const char* v = NWII_CACHED_GETENV("NWIIU_FRAME_DUMP_INTERVAL");
            return v == nullptr ? uint64_t{64}
                                : std::max(uint64_t{1}, static_cast<uint64_t>(
                                                            std::strtoull(v, nullptr, 10)));
        }();
        return swap_count_ % interval == 0 && frame_dump_window_open(swap_count_) ? dir : nullptr;
    }

    void present_dump(const char* dir) {
        std::filesystem::create_directories(dir);
        SDL_Rect crop{};
        unsigned x = 0, y = 0, w = 0, h = 0;
        const char* c = NWII_CACHED_GETENV("NWIIU_PRESENT_DUMP_CROP");
        const bool has_crop =
            c != nullptr && std::sscanf(c, "%u,%u,%u,%u", &x, &y, &w, &h) == 4 && w > 0 && h > 0;
        if (has_crop) {
            crop = {static_cast<int>(x), static_cast<int>(y), static_cast<int>(w),
                    static_cast<int>(h)};
        }
        SDL_Surface* shot =
            SDL_RenderReadPixels(renderer_, has_crop ? &crop : nullptr);
        if (shot != nullptr) {
            const auto path = std::filesystem::path(dir) /
                              ("present_" + std::to_string(swap_count_) + ".bmp");
            SDL_SaveBMP(shot, path.string().c_str());
            SDL_DestroySurface(shot);
        }
    }

    // pmload NWIIU_LOAD_OVERLAY=1: per-swap evidence -> loadscreen::Detector.
    loadscreen::View load_overlay_step() {
        if (!load_det_.config().enabled) {
            return {};
        }
        loadscreen::SwapEvidence e;
        e.now_ms = progress::now_ms();
        e.fallback_draws = std::exchange(load_fallback_draws_, 0u);
        e.tv_scan_copied = std::exchange(load_tv_copied_, false);
        {
            const uint64_t unpatched =
                loadscreen::unpatched_binds().load(std::memory_order_relaxed);
            e.unpatched_binds = static_cast<uint32_t>(
                std::min<uint64_t>(unpatched - load_unpatched_base_, 1u << 30));
            load_unpatched_base_ = unpatched;
        }
        if (shader_async::enabled()) {
            const uint64_t skipped = shader_async::queue().stats().skipped_draws;
            e.skipped_draws = static_cast<uint32_t>(
                std::min<uint64_t>(skipped - load_async_skipped_base_, 1u << 30));
            load_async_skipped_base_ = skipped;
        }
        const auto view = load_det_.step(e);
        if (view.show && view.alpha >= 1.0f && view.swaps_hidden == 1) {
            std::fprintf(stderr,
                         "LOAD-OVERLAY on swap=%llu reason=%s fallback_draws=%u "
                         "skipped=%u tv_copy=%d\n",
                         static_cast<unsigned long long>(swap_count_),
                         loadscreen::reason_name(view.reason), e.fallback_draws,
                         e.skipped_draws, e.tv_scan_copied ? 1 : 0);
        } else if (load_was_shown_ && !view.show) {
            std::fprintf(stderr, "LOAD-OVERLAY off swap=%llu episodes=%llu covered=%llu\n",
                         static_cast<unsigned long long>(swap_count_),
                         static_cast<unsigned long long>(load_det_.episodes()),
                         static_cast<unsigned long long>(load_det_.covered_swaps()));
        }
        load_was_shown_ = view.show;
        return view;
    }

    void draw_load_card(const loadscreen::View& view) {
        static const char* title = [] {
            const char* t = NWII_CACHED_GETENV("NWIIU_LOAD_TITLE");
            return t != nullptr && t[0] != '\0' ? t : "LOADING";
        }();
        const auto snap = progress::read();
        const float fraction =
            snap.replay_total != 0 && snap.replay_done < snap.replay_total
                ? static_cast<float>(snap.replay_done) / static_cast<float>(snap.replay_total)
                : -1.0f;
        char caption[96];
        std::snprintf(caption, sizeof caption, "%s  %.1f s",
                      loadscreen::reason_name(view.reason),
                      static_cast<double>(view.shown_ms) / 1000.0);
        progress::draw_loading(renderer_, title, caption, fraction, view.alpha,
                               progress::now_ms());
    }

    void dump_draw(const Gx2State& state) {
        const char* dir = NWII_CACHED_GETENV("NWIIU_SHADER_DUMP");
        if (dir == nullptr) {
            return;
        }
        if (const char* render = NWII_CACHED_GETENV("NWIIU_GPU_RENDER_SWAP");
            render != nullptr &&
            swap_count_ != std::strtoull(render, nullptr, 10)) {
            return;
        }
        std::filesystem::create_directories(dir);
        auto& memory = mem_;
        auto dump_range = [&](const char* name, uint32_t address,
                              uint32_t size) {
            const auto path = std::filesystem::path(dir) / name;
            if (!dumped_.insert(path.string()).second) {
                return;
            }
            std::vector<uint8_t> bytes(size);
            for (uint32_t i = 0; i < size; ++i) {
                bytes[i] = memory.read8(address + i, 0);
            }
            std::ofstream out(path, std::ios::binary);
            out.write(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()));
        };
        auto dump_program = [&](const char* kind, uint32_t shader,
                                uint32_t size_offset, uint32_t data_offset) {
            if (shader == 0) {
                return std::string{"none"};
            }
            const uint32_t size = memory.read32(shader + size_offset, 0);
            const uint32_t data = memory.read32(shader + data_offset, 0);
            char name[64];
            std::snprintf(name, sizeof(name), "%s_%08X_%u.bin", kind, data,
                          size);
            const auto path = std::filesystem::path(dir) / name;
            if (!dumped_.insert(path.string()).second) {
                return std::string{name};
            }
            std::vector<uint8_t> bytes(size);
            for (uint32_t i = 0; i < size; ++i) {
                bytes[i] = memory.read8(data + i, 0);
            }
            std::ofstream out(path, std::ios::binary);
            out.write(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()));
            return std::string{name};
        };
        const auto vs = dump_program("vs", state.vertex_shader_address, 0xD0,
                                     0xD4);
        const auto ps = dump_program("ps", state.pixel_shader_address, 0xA4,
                                     0xA8);
        const auto fs = dump_program("fs", state.fetch_shader_address, 0x08,
                                     0x0C);
        if (state.vertex_shader_address != 0) {
            dump_range("vs_regs.bin", state.vertex_shader_address, 0xD0);
            char object_name[64];
            std::snprintf(object_name, sizeof(object_name),
                          "vs_object_%08X.bin", state.vertex_shader_address);
            dump_range(object_name, state.vertex_shader_address, 0x128);
            const uint32_t attrib_count =
                memory.read32(state.vertex_shader_address + 0x104, 0);
            const uint32_t attrib_vars =
                memory.read32(state.vertex_shader_address + 0x108, 0);
            if (attrib_count > 0 && attrib_count <= 32 && attrib_vars != 0) {
                char attrib_name[64];
                std::snprintf(attrib_name, sizeof(attrib_name),
                              "vs_attribs_%08X_%u.bin", attrib_vars,
                              attrib_count);
                dump_range(attrib_name, attrib_vars, attrib_count * 16);
            }
        }
        if (state.pixel_shader_address != 0) {
            dump_range("ps_regs.bin", state.pixel_shader_address, 0xA4);
            char object_name[64];
            std::snprintf(object_name, sizeof(object_name),
                          "ps_object_%08X.bin", state.pixel_shader_address);
            dump_range(object_name, state.pixel_shader_address, 0xE8);
            // The Latte constant-cache bank can differ from the GX2 API
            // uniform-block location. Preserve the shader's declared block
            // table so a fallback can be matched to the game's binding slots.
            const uint32_t block_count =
                memory.read32(state.pixel_shader_address + 0xB0, 0);
            const uint32_t blocks =
                memory.read32(state.pixel_shader_address + 0xB4, 0);
            if (block_count > 0 && block_count <= 32 && blocks != 0) {
                char blocks_name[80];
                std::snprintf(blocks_name, sizeof(blocks_name),
                              "ps_uniform_blocks_%08X_%u.bin", blocks,
                              block_count);
                dump_range(blocks_name, blocks, block_count * 12);
            }
        }
        std::ofstream log(std::filesystem::path(dir) / "draws.log",
                          std::ios::app);
        log << "draw#" << state.draw_count << " vs=" << vs << " ps=" << ps
            << " fs=" << fs << " mode=" << state.last_draw.mode
            << " count=" << state.last_draw.count
            << " indexed=" << state.last_draw.indexed
            << " index_type=" << state.last_draw.index_type;
        if (state.fetch_shader_address != 0) {
            log << " fs_attribs="
                << memory.read32(state.fetch_shader_address + 0x10, 0);
        }
        for (size_t i = 0; i < state.attribute_buffers.size(); ++i) {
            const auto& buffer = state.attribute_buffers[i];
            if (buffer.valid) {
                log << " ab" << i << "=@" << std::hex << buffer.address
                    << std::dec << "+" << buffer.size << "/" << buffer.stride;
            }
        }
        for (size_t i = 0; i < state.pixel_texture_addresses.size(); ++i) {
            if (state.pixel_texture_addresses[i] != 0) {
                log << " tex" << i << "=@" << std::hex
                    << state.pixel_texture_addresses[i] << std::dec;
            }
        }
        log << '\n';
    }

    // Marks cached GPU texture signatures overlapping the invalidated ranges
    // (or all of them for a rangeless TEXTURE invalidate) for re-validation
    // at their next use.
    template <typename Map>
    static void invalidate_signatures(
        Map& signatures,
        const std::vector<std::pair<uint32_t, uint32_t>>& ranges,
        bool recheck_all) {
        for (auto& [key, state] : signatures) {
            bool hit = recheck_all;
            const uint32_t image = std::get<0>(key.first);
            const uint32_t recorded_size = std::get<4>(key.first);
            const uint32_t image_size =
                recorded_size != 0 ? recorded_size : 0x1000u;
            for (const auto& [buffer, size] : ranges) {
                if (hit) {
                    break;
                }
                hit = size == 0xFFFFFFFFu ||
                      (image < buffer + size && buffer < image + image_size);
            }
            if (hit) {
                texture_signature_invalidate(state);
            }
        }
    }

    void evict_invalidated_textures(
        const std::vector<std::pair<uint32_t, uint32_t>>& ranges,
        bool recheck_all = false) {
        if (!snapshot_async()) {
            invalidate_signatures(gpu_texture_sigs_, ranges, recheck_all);
        }
        if (ranges.empty()) {
            return;
        }
        for (auto it = textures_.begin(); it != textures_.end();) {
            const uint32_t image = std::get<0>(it->first.first);
            const uint32_t recorded_size = std::get<4>(it->first.first);
            const uint32_t image_size =
                recorded_size != 0 ? recorded_size : 0x1000u;
            bool overlaps = false;
            for (const auto& [buffer, size] : ranges) {
                if (size == 0xFFFFFFFFu) {
                    overlaps = true;
                    break;
                }
                if (image < buffer + size && buffer < image + image_size) {
                    overlaps = true;
                    break;
                }
            }
            if (overlaps) {
                SDL_DestroyTexture(it->second);
                it = textures_.erase(it);
            } else {
                ++it;
            }
        }
    }

    void service_audio() {
        std::string mode = "audio";
        if (const char* path = NWII_CACHED_GETENV("NWIIU_AUDIO_EXPERIMENT_FILE")) {
            std::ifstream file(path);
            std::string value;
            if (file >> value && (value == "no-aux" || value == "swap-clock" || value == "host-bulk" || value == "profile")) mode = value;
            if (mode != audio_experiment_mode_) {
                std::fprintf(stderr, "AUDIO-EXPERIMENT swap=%llu mode=%s\n",
                    static_cast<unsigned long long>(swap_count_), mode.c_str());
                cafe_.reset_audio_host_clock();
                audio_experiment_mode_ = mode;
            }
        }
        cafe_.set_audio_profile(mode == "profile");
        cafe_.set_audio_bulk(mode == "host-bulk");
        cafe_.set_audio_aux_enabled(mode != "no-aux");
        const char* clock = NWII_CACHED_GETENV("NWIIU_AUDIO_WALL_CLOCK");
        if (clock != nullptr && clock[0] == '1' && mode != "swap-clock") {
            cafe_.service_audio_clock(SDL_GetTicksNS());
        } else {
            cafe_.service_audio_frame();
        }
    }

    void queue_audio() {
        std::array<int16_t, CafeRuntime::kAudioFrameSamples> samples;
        while (cafe_.pop_audio_frame(samples)) {
            if (!SDL_PutAudioStreamData(
                    audio_, samples.data(),
                    static_cast<int>(samples.size() * sizeof(samples[0])))) {
                fail("SDL_PutAudioStreamData");
            }
        }
    }

    static void render_event(void* context, Gx2Event event,
                             const Gx2State& state) {
        auto& self = *static_cast<SplashRenderer*>(context);
        if (self.live_) {
            self.live_record(event, state);
            return;
        }
        if (self.async_) {
            self.async_record(event, state);
            return;
        }
        self.execute(event, state, nullptr);
    }

    // Runs one GX2 event. `async` is null in sync mode (guest-side swap work
    // done here, as before); in async mode it carries what the guest thread
    // already did at record time (texture invalidates, audio frames).
    struct AsyncCommand;
    void execute(Gx2Event event, const Gx2State& state,
                 const AsyncCommand* async) {
        current_async_ = async;
        // Keep synchronous geometry experiments independent of snapshots and
        // renderer scheduling; the same immutable owners exist in both modes.
        const auto sync_experiment = async == nullptr
            ? capture_experiment_mode(state.swap_count) : CaptureExperiment::baseline;
        const bool sync_stage_profile = sync_experiment == CaptureExperiment::stage_profile ||
                                        sync_experiment == CaptureExperiment::stage_reuse ||
                                        sync_experiment == CaptureExperiment::resident_geometry;
        render_timing_ = async != nullptr ? async->timing : sync_stage_profile;
        uniform_reserve_ = async != nullptr && async->uniform_reserve;
        static const bool resident_gate =
            resident_geometry_gate(NWII_CACHED_GETENV("NWIIU_RESIDENT_GEOMETRY"));
        static const bool resident_control =
            NWII_CACHED_GETENV("NWIIU_CAPTURE_EXPERIMENT_FILE") != nullptr;
        if (gpu_) gpu_->stage_settings(async != nullptr ? async->stage_reuse
                                          : sync_experiment == CaptureExperiment::stage_reuse,
                                      render_timing_,state.swap_count,
                                      async != nullptr ? async->resident_geometry
                                          : resident_geometry_enabled(
                                                resident_gate, resident_control,
                                                sync_experiment == CaptureExperiment::resident_geometry));
        CostScope event_cost(render_timing_ && event != Gx2Event::swap_scan_buffers
            ? &render_cost_.events[static_cast<size_t>(event)] : nullptr);
        if (render_timing_ && event == Gx2Event::draw) ++render_cost_.draws;
        const bool dumping = NWII_CACHED_GETENV("NWIIU_SHADER_DUMP") != nullptr;
        try {
            switch (event) {
            case Gx2Event::clear_color:
                target_dump_event(DumpEvent::clear);
                if (movie_active()) {
                    movie_cls_.on_clear(
                        surface(state.last_color_clear.args[0]).image);
                }
                clear(state);
                break;
            case Gx2Event::clear_depth_stencil:
                target_dump_event(DumpEvent::clear);
                depth_clear(state);
                break;
            case Gx2Event::draw:
                if (movie_active() && movie_on_draw(state)) {
                    break;
                }
                dump_draw(state);
                draw(state);
                break;
            case Gx2Event::copy_scan_buffer:
                target_dump_event(DumpEvent::scan_copy);
                if (movie_active() && movie_on_scan(state)) {
                    break;
                }
                copy_to_scan(state);
                break;
            case Gx2Event::swap_scan_buffers:
                {
                    CostScope swap_cost(render_timing_ ? &render_cost_.events[
                        static_cast<size_t>(Gx2Event::swap_scan_buffers)] : nullptr);
                    const uint64_t swap_t0 = framecost::now_ns();
                    swap(state);
                    last_swap_ns_ = framecost::now_ns() - swap_t0;  // csgpu FTR
                }
                if (texpreload::mode() != 0) tex_preload_swap();
                if (gpu_) gpu_->stage_frame_end();
                if (render_timing_ && ++render_cost_.swaps == 30) {
                    std::fprintf(stderr,
                        "RENDER-COST swap=%u frames=%llu draws=%llu draw_ms=%.3f "
                        "uniform_ms=%.3f submit_ms=%.3f clear_ms=%.3f depth_ms=%.3f "
                        "scan_ms=%.3f swap_ms=%.3f\n",
                        state.swap_count, static_cast<unsigned long long>(render_cost_.swaps),
                        static_cast<unsigned long long>(render_cost_.draws),
                        render_cost_.draw_ns / 1e6, render_cost_.uniform_ns / 1e6,
                        render_cost_.submit_ns / 1e6,
                        render_cost_.events[static_cast<size_t>(Gx2Event::clear_color)] / 1e6,
                        render_cost_.events[static_cast<size_t>(Gx2Event::clear_depth_stencil)] / 1e6,
                        render_cost_.events[static_cast<size_t>(Gx2Event::copy_scan_buffer)] / 1e6,
                        render_cost_.events[static_cast<size_t>(Gx2Event::swap_scan_buffers)] / 1e6);
                    render_cost_ = {};
                }
                fps_tick(state.swap_count);
                if (const uint64_t exit_swap = exit_swap_target();
                    exit_swap != 0 && swap_count_ >= exit_swap) {
                    // pmfix3 NWIIU_EXIT_SWAP: the data is in, stop the run
                    std::fprintf(stderr, "%s\n",
                                 progress::live_count_line(progress::read(), swap_count_,
                                                           "exit-swap").c_str());
                    std::fprintf(stderr, "EXIT-SWAP swap=%llu reached\n",
                                 static_cast<unsigned long long>(swap_count_));
                    std::fflush(stderr);
                    std::fflush(stdout);
#ifdef NWIIU_PGO_GEN
                    // NWIIU_PGO=gen: _Exit skips the profile writer, so write it here.
                    __llvm_profile_write_file();
#endif
                    std::_Exit(0);
                }
                if (current_live_ != nullptr) {
                    // csrender: taken on the guest thread at record time.
                    evict_invalidated_textures(current_live_->invalidates,
                                               current_live_->recheck);
                    if (!current_live_->audio.empty() &&
                        !SDL_PutAudioStreamData(
                            audio_, current_live_->audio.data(),
                            static_cast<int>(current_live_->audio.size() *
                                             sizeof(int16_t)))) {
                        fail("SDL_PutAudioStreamData");
                    }
                } else if (async == nullptr) {
                    {
                        auto invalidates = gx2_.take_texture_invalidates();
                        evict_invalidated_textures(
                            invalidates, gx2_.take_texture_recheck());
                    }
                    queue_audio();
                    service_audio();
                } else {
                    evict_invalidated_textures(async->invalidates);
                    if (!async->audio.empty() &&
                        !SDL_PutAudioStreamData(
                            audio_, async->audio.data(),
                            static_cast<int>(async->audio.size() *
                                             sizeof(int16_t)))) {
                        fail("SDL_PutAudioStreamData");
                    }
                }
                break;
            }
        } catch (const std::exception& error) {
            if (!dumping) {
                throw;
            }
            std::fprintf(stderr, "DUMP-SKIP: %s\n", error.what());
        }
    }

    // ---- asynchronous render ring --------------------------------
    struct CostScope {
        uint64_t* destination;
        std::chrono::steady_clock::time_point start;
        explicit CostScope(uint64_t* target) : destination(target),
            start(target ? std::chrono::steady_clock::now() :
                           std::chrono::steady_clock::time_point{}) {}
        ~CostScope() {
            if (destination) *destination += std::chrono::duration_cast<
                std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
        }
    };
    struct RenderCost {
        uint64_t swaps{}, draws{}, draw_ns{}, uniform_ns{}, submit_ns{};
        std::array<uint64_t, 6> events{};
    } render_cost_;
    bool uniform_reserve_{}; // render thread only; opt-in live comparison
    bool render_timing_{}; // render thread only; commands carry immutable timing selection
    struct CaptureProfile {
        uint64_t draws{}, bytes{}, prepare_ns{}, collect_ns{}, texture_ns{};
        uint64_t signature_ns{}, signature_checks{}, finalize_ns{}, enqueue_ns{};
        uint32_t reports{};
        std::chrono::steady_clock::time_point last_report{};
    } capture_profile_;

    struct AsyncCommand {
        AsyncCommand(Gx2Event value, const Gx2State& source)
            : event(value), state(source) {}
        Gx2Event event{};
        Gx2State state;
        RenderSnapshot snapshot;
        bool timing{}, uniform_reserve{}, stage_reuse{}, resident_geometry{};
        std::vector<std::pair<uint32_t, uint32_t>> invalidates;
        std::set<TextureKey> refresh;  // cached GPU textures to re-upload
        std::vector<int16_t> audio;
    };

    // Guest-thread read of a surface descriptor (live memory, not mem_).
    Surface surface_live(uint32_t descriptor) const {
        auto& memory = image_.memory;
        return {
            memory.read32(descriptor + 0x04, 0),
            memory.read32(descriptor + 0x08, 0),
            memory.read32(descriptor + 0x14, 0),
            memory.read32(descriptor + 0x20, 0),
            memory.read32(descriptor + 0x24, 0),
            memory.read32(descriptor + 0x30, 0),
            memory.read32(descriptor + 0x34, 0),
            memory.read32(descriptor + 0x3C, 0),
            memory.read32(descriptor + 0x84, 0),
        };
    }

    struct CaptureVertexLayout {
        std::array<uint32_t, 0xD0 / 4> registers{};
        std::vector<uint8_t> program;
        std::vector<LatteVertexInput> inputs;
    };
    // Guest-thread only. Validate contents on every use so rewritten shaders
    // at the same address cannot reuse an obsolete vertex layout.
    std::map<std::pair<uint32_t, uint32_t>, CaptureVertexLayout> capture_vertex_layouts_;

    bool capture_vertex_ranges(const Gx2State& state, RenderSnapshot& snapshot,
                               SnapshotTraffic* traffic = nullptr) {
        const char* enabled = NWII_CACHED_GETENV("NWIIU_CAPTURE_VTX_RANGE");
        if (enabled == nullptr || enabled[0] != '1' ||
            NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr ||
            NWII_CACHED_GETENV("NWIIU_GPU_DRAW_TRACE") != nullptr ||
            !vtx_range_on_ || state.last_draw.count == 0 ||
            state.last_draw.count > (1u << 20)) return false;
        try {
            auto& memory = image_.memory;
            std::array<uint32_t, 0xD0 / 4> registers;
            for (size_t i = 0; i < registers.size(); ++i)
                registers[i] = memory.read32(state.vertex_shader_address + i * 4, 0);
            const auto size = memory.read32(state.fetch_shader_address + 8, 0);
            const auto address = memory.read32(state.fetch_shader_address + 12, 0);
            if (size == 0 || size > 0x100000) return false;
            static thread_local std::vector<uint8_t> program;
            program.resize(size);
            memory.read_bytes(address, program, 0);
            if (capture_vertex_layouts_.size() >= 128) capture_vertex_layouts_.clear();
            auto& layout = capture_vertex_layouts_[
                {state.vertex_shader_address, state.fetch_shader_address}];
            if (layout.program != program || layout.registers != registers) {
                auto inputs = latte_vertex_inputs(program, registers);
                layout = {registers, program, std::move(inputs)};
            }
            static thread_local std::vector<uint32_t> indices;
            const auto range = drawprep::read_indices(
                memory, drawprep_desc(state.last_draw), indices);
            if (range.empty || range.max_index - range.min_index >=
                                   drawprep::max_range_vertices) return false;
            std::vector<std::pair<uint32_t, uint64_t>> ranges;
            for (const auto& input : layout.inputs) {
                if (input.buffer >= state.attribute_buffers.size()) return false;
                const auto& buffer = state.attribute_buffers[input.buffer];
                if (!buffer.valid || drawprep::element_bytes(input.data_format) == 0)
                    return false;
                const drawprep::StreamKey key{
                    buffer.address, buffer.stride, input.offset, input.data_format,
                    input.endian, input.num_format, input.is_signed,
                    range.min_index, range.max_index - range.min_index + 1,
                    buffer.stride == 0 ? 0u : buffer.size / buffer.stride};
                uint64_t begin = 0, end = 0;
                if (drawprep::stream_span(key, begin, end)) {
                    if (end <= begin || end > (uint64_t{1} << 32)) return false;
                    ranges.emplace_back(static_cast<uint32_t>(begin), end - begin);
                }
            }
            // The software fallback decodes the entire first buffer for these
            // layouts. Retain it even when the hardware draw uses a subset.
            const auto& first = state.attribute_buffers[0];
            if (first.valid && (first.stride == 8 || first.stride == 32))
                ranges.emplace_back(first.address, first.size);
            for (const auto& [begin, bytes] : ranges) {
                snapshot.add(begin, bytes);
                if (traffic) traffic->add(SnapshotTraffic::vertices, begin, bytes,
                                          snapshot.page_shift);
            }
            return true;
        } catch (const std::exception&) {
            return false;
        }
    }

    SharedShaderCaptures shared_shader_captures_; // guest thread only

    SharedBufferCaptures shared_vertex_captures_{512, 64u << 20, 4u << 20};

    enum class CaptureExperiment { baseline, measure, shader_reuse, vertex_reuse, profile, uniform_reserve, stage_reuse, stage_profile, resident_geometry };
    CaptureExperiment capture_experiment_{CaptureExperiment::baseline};
    int capture_focus_last_{-1};
    uint64_t capture_experiment_swap_{~uint64_t{0}}, traffic_draws_{}, capture_mode_start_{};
    uint32_t traffic_samples_{};
    SnapshotTraffic::Totals traffic_totals_;
    CaptureExperiment capture_experiment_mode(uint64_t swap) {
        static const char* path = NWII_CACHED_GETENV("NWIIU_CAPTURE_EXPERIMENT_FILE");
        if (path == nullptr) return CaptureExperiment::baseline;
        if (capture_experiment_swap_ == swap) return capture_experiment_;
        capture_experiment_swap_ = swap;
        std::string text;
        std::ifstream(path) >> text;
        const auto next = text == "resident-geometry" ? CaptureExperiment::resident_geometry
            : text == "stage-profile" ? CaptureExperiment::stage_profile
            : text == "stage-reuse" ? CaptureExperiment::stage_reuse
            : text == "uniform-reserve" ? CaptureExperiment::uniform_reserve
            : text == "profile" ? CaptureExperiment::profile
            : text == "measure" ? CaptureExperiment::measure
            : text == "vertex-reuse" ? CaptureExperiment::vertex_reuse
            : text == "shader-reuse" ? CaptureExperiment::shader_reuse
                                     : CaptureExperiment::baseline;
        if (next != capture_experiment_) {
            const auto& stats = shared_shader_captures_.stats();
            std::fprintf(stderr,
                "CAPTURE-EXPERIMENT swap=%llu mode=%s hits=%llu misses=%llu "
                "compared=%llu cache_copied=%llu\n",
                static_cast<unsigned long long>(swap),
                next == CaptureExperiment::measure ? "measure" :
                next == CaptureExperiment::shader_reuse ? "shader-reuse" :
                next == CaptureExperiment::vertex_reuse ? "vertex-reuse" :
                next == CaptureExperiment::profile ? "profile" :
                next == CaptureExperiment::uniform_reserve ? "uniform-reserve" :
                next == CaptureExperiment::stage_reuse ? "stage-reuse" :
                next == CaptureExperiment::resident_geometry ? "resident-geometry" :
                next == CaptureExperiment::stage_profile ? "stage-profile" : "baseline",
                static_cast<unsigned long long>(stats.hits),
                static_cast<unsigned long long>(stats.misses),
                static_cast<unsigned long long>(stats.compared),
                static_cast<unsigned long long>(stats.copied));
            const auto& vertex = shared_vertex_captures_.stats();
            std::fprintf(stderr,
                "VERTEX-REUSE swap=%llu mode=%s hits=%llu misses=%llu compared=%llu "
                "cache_copied=%llu fallback=%llu\n",
                static_cast<unsigned long long>(swap),
                next == CaptureExperiment::vertex_reuse ? "vertex-reuse" : "off",
                static_cast<unsigned long long>(vertex.hits),
                static_cast<unsigned long long>(vertex.misses),
                static_cast<unsigned long long>(vertex.compared),
                static_cast<unsigned long long>(vertex.copied),
                static_cast<unsigned long long>(vertex.fallback));
            capture_experiment_ = next;
            capture_mode_start_ = swap;
            capture_profile_ = {};
            traffic_draws_ = traffic_samples_ = 0;
            traffic_totals_ = {};
        }
        return next;
    }

    // Every guest range the renderer reads for this event (see the reads in
    // surface(), translate_shader(), shader_content_hash(), gpu_uniforms(),
    // the vertex stream builder, draw_indices() and decoded_pixels()).
    void async_capture(Gx2Event event, const Gx2State& state,
                       RenderSnapshot& snap, std::set<TextureKey>& refresh,
                       CaptureProfile* profile = nullptr,
                       SnapshotTraffic* traffic = nullptr) {
        auto& memory = image_.memory;
        const auto capture_range = [&](SnapshotTraffic::Kind kind,
                                       uint32_t address, uint64_t bytes) {
            snap.add(address, bytes);
            if (traffic) traffic->add(kind, address, bytes, snap.page_shift);
        };
        const auto descriptor = [&](uint32_t address) {
            if (address != 0) {
                capture_range(SnapshotTraffic::descriptors, address, 0x9C);
            }
        };
        // The renderer uses these descriptors without testing `valid`.
        for (const auto& buffer : state.color_buffers) {
            descriptor(buffer.args[0]);
        }
        descriptor(state.depth_buffer_address);
        descriptor(state.last_color_clear.args[0]);
        descriptor(state.last_depth_stencil_clear.args[0]);
        descriptor(state.last_scan_copy.args[0]);
        if (event != Gx2Event::draw) {
            return;
        }
        const auto program = [&](uint32_t address, uint32_t object_size,
                                 uint32_t size_offset, uint32_t data_offset) {
            if (address == 0) {
                return;
            }
            const auto capture = [&](uint32_t at, uint64_t bytes) {
                const char* enabled = NWII_CACHED_GETENV("NWIIU_SHARED_SHADER_CAPTURE");
                if (((enabled != nullptr && enabled[0] == '1') ||
                     capture_experiment_ == CaptureExperiment::shader_reuse) &&
                    shared_shader_captures_.add(memory, snap, at, bytes)) return;
                capture_range(SnapshotTraffic::shaders, at, bytes);
            };
            capture(address, object_size);
            try {
                const uint32_t size = memory.read32(address + size_offset, 0);
                const uint32_t data = memory.read32(address + data_offset, 0);
                capture(data, std::min<uint32_t>(size, 0x100000u));
            } catch (...) {
            }
        };
        program(state.vertex_shader_address, 0x120, 0xD0, 0xD4);
        program(state.pixel_shader_address, 0xC0, 0xA4, 0xA8);
        program(state.fetch_shader_address, 0x20, 0x08, 0x0C);
        for (const auto* blocks :
             {&state.vertex_uniform_blocks, &state.pixel_uniform_blocks}) {
            for (const auto& block : *blocks) {
                if (block.valid) {
                    capture_range(SnapshotTraffic::uniforms, block.address, block.size);
                }
            }
        }
        if (!capture_vertex_ranges(state, snap, traffic)) {
            for (const auto& buffer : state.attribute_buffers) {
                if (buffer.valid) {
                    if (capture_experiment_ == CaptureExperiment::vertex_reuse &&
                        shared_vertex_captures_.add(memory, snap, buffer.address, buffer.size))
                        continue;
                    capture_range(SnapshotTraffic::vertices, buffer.address, buffer.size);
                }
            }
        }
        const auto& draw = state.last_draw;
        if (draw.indexed) {
            const uint32_t size =
                draw.index_type == 0 || draw.index_type == 4 ? 2u : 4u;
            capture_range(SnapshotTraffic::indices, draw.indices,
                           uint64_t{draw.count} * size);
        }
        const auto capture_textures = [&](const auto& addresses) {
            for (const uint32_t address : addresses) {
                if (address == 0) {
                    continue;
                }
                descriptor(address);
                Surface value;
                try {
                    value = surface_live(address);
                } catch (...) {
                    continue;
                }
                if (value.image == 0) {
                    continue;
                }
                const auto key = texture_key(value);
                if (native_movie::enabled() && native_movie::store().active()) {
                    // A tagged plane: the render thread only needs the tag
                    // (the pixels come from the host frame).
                    std::array<uint8_t, native_movie::kTagSize> bytes{};
                    try {
                        memory.read_bytes(value.image, bytes, 0);
                    } catch (...) {
                    }
                    if (native_movie::decode_tag(bytes).has_value()) {
                        capture_range(SnapshotTraffic::textures, value.image,
                                       native_movie::kTagSize);
                        async_known_textures_.insert(key);
                        continue;
                    }
                }
                if (texture_revalidate_ &&
                    validate_texture_signature(
                        async_guest_sigs_[key], state.swap_count,
                        [&] {
                            const auto start = profile ? std::chrono::steady_clock::now()
                                : std::chrono::steady_clock::time_point{};
                            TextureSampleSignature* cached = nullptr;
                            static const bool sample_cache_enabled = [] {
                                const char* flag = NWII_CACHED_GETENV("NWIIU_TEX_SAMPLE_CACHE");
                                return flag != nullptr && flag[0] == '1';
                            }();
                            if (sample_cache_enabled) {
                                // Keep at most 128 textures (under 8 MiB of samples).
                                // Clearing loses only a performance hint.
                                if (async_sample_sigs_.size() >= 128 &&
                                    !async_sample_sigs_.contains(key))
                                    async_sample_sigs_.clear();
                                cached = &async_sample_sigs_[key];
                            }
                            const auto signature = content_signature(memory, value, cached);
                            if (profile) {
                                profile->signature_ns += std::chrono::duration_cast<
                                    std::chrono::nanoseconds>(
                                    std::chrono::steady_clock::now() - start).count();
                                ++profile->signature_checks;
                            }
                            return signature;
                        }) ==
                        TextureValidation::changed) {
                    // Rewritten in place: re-capture it for the render thread
                    // and have it re-upload the cached GPU texture.
                    async_known_textures_.erase(key);
                    refresh.insert(key);
                }
                // Both shader stages may sample an image; key it once.
                if (async_known_textures_.insert(key).second) {
                    const uint64_t size =
                        value.image_size != 0
                            ? value.image_size
                            : uint64_t{std::max(value.pitch, value.width)} *
                                  value.height * 16u;
                    capture_range(SnapshotTraffic::textures, value.image, size);
                    ++async_texture_copies_;
                    async_texture_bytes_ += size;
                }
            }
        };
        const auto texture_start = profile ? std::chrono::steady_clock::now()
            : std::chrono::steady_clock::time_point{};
        capture_textures(state.vertex_texture_addresses);
        capture_textures(state.pixel_texture_addresses);
        if (profile) profile->texture_ns += std::chrono::duration_cast<
            std::chrono::nanoseconds>(std::chrono::steady_clock::now() - texture_start).count();
        for (const uint32_t sampler : state.pixel_sampler_addresses) {
            if (sampler != 0) {
                capture_range(SnapshotTraffic::samplers, sampler, 0x0C);
            }
        }

    }

    void async_record(Gx2Event event, const Gx2State& state) {
        static const bool profile_enabled =
            NWII_CACHED_GETENV("NWIIU_CAPTURE_TIME_PROFILE") != nullptr;
        static const size_t profile_start = envparse::count_at_least(
            NWII_CACHED_GETENV("NWIIU_GRAPHICS_PROFILE_START_SWAP"), 0, 6000);
        const auto experiment = capture_experiment_mode(state.swap_count);
        const bool live_profile = (experiment == CaptureExperiment::profile ||
            experiment == CaptureExperiment::stage_profile ||
            experiment == CaptureExperiment::resident_geometry) &&
            state.swap_count - capture_mode_start_ < 120;
        const bool profile = (live_profile ||
            (profile_enabled && state.swap_count >= profile_start)) &&
            event == Gx2Event::draw && capture_profile_.reports < 64;
        const auto start = profile ? std::chrono::steady_clock::now()
            : std::chrono::steady_clock::time_point{};
        {
            std::lock_guard lock(async_mutex_);
            if (async_error_) {
                // Surface a render-thread failure on the guest thread, like
                // the synchronous path did.
                std::rethrow_exception(async_error_);
            }
        }
        auto command = std::make_unique<AsyncCommand>(event, state);
        command->timing = live_profile;
        command->uniform_reserve = experiment == CaptureExperiment::uniform_reserve;
        command->resident_geometry = experiment == CaptureExperiment::resident_geometry;
        command->stage_reuse = experiment == CaptureExperiment::stage_reuse ||
            experiment == CaptureExperiment::stage_profile;
        const auto prepared = profile ? std::chrono::steady_clock::now() : start;
        const bool measure = event == Gx2Event::draw &&
            experiment == CaptureExperiment::measure && traffic_samples_ < 256 &&
            traffic_draws_++ % 61 == 0;
        SnapshotTraffic traffic;
        async_capture(event, state, command->snapshot, command->refresh,
                      profile ? &capture_profile_ : nullptr, measure ? &traffic : nullptr);
        const auto collected = profile ? std::chrono::steady_clock::now() : start;
        command->snapshot.finalize(image_.memory);
        if (measure) {
            traffic.account(command->snapshot, traffic_totals_);
            if (++traffic_samples_ == 256) {
                std::fprintf(stderr,
                    "CAPTURE-BYTES swap=%llu samples=%u copied=%llu overlap=%llu unknown=%llu\n",
                    static_cast<unsigned long long>(state.swap_count), traffic_samples_,
                    static_cast<unsigned long long>(traffic_totals_.copied),
                    static_cast<unsigned long long>(traffic_totals_.overlap),
                    static_cast<unsigned long long>(traffic_totals_.unknown));
                constexpr std::array<const char*, SnapshotTraffic::kinds> names{
                    "descriptors", "shaders", "uniforms", "vertices", "indices", "textures", "samplers"};
                for (size_t i = 0; i < names.size(); ++i)
                    std::fprintf(stderr, "CAPTURE-CLASS name=%s exclusive=%llu requested=%llu\n",
                        names[i], static_cast<unsigned long long>(traffic_totals_.exclusive[i]),
                        static_cast<unsigned long long>(traffic_totals_.requested[i]));
            }
        }
        // Scratch may be overwritten after this callback. Never permit a
        // missing index capture to fall back to live scratch on the renderer.
        static const bool index_scratch = [] {
            const char* flag = NWII_CACHED_GETENV("NWIIU_DL_INDEX_SCRATCH");
            return flag != nullptr && flag[0] == '1';
        }();
        if (index_scratch && event == Gx2Event::draw && state.last_draw.indexed) {
            const auto& draw = state.last_draw;
            const uint32_t width = draw.index_type == 0 || draw.index_type == 4
                ? 2u : 4u;
            if (draw.count != 0 && command->snapshot.flat_span(
                    draw.indices, uint64_t{draw.count} * width) == nullptr) {
                fail("incomplete async index capture with replay index scratch");
            }
        }
        const auto finalized = profile ? std::chrono::steady_clock::now() : start;
        if (profile) {
            ++capture_profile_.draws;
            capture_profile_.bytes += command->snapshot.size_bytes();
        }
        if (NWII_CACHED_GETENV("NWIIU_ASYNC_CAPTURE_TRACE") != nullptr &&
            event == Gx2Event::draw && state.swap_count >= 6000) {
            const auto key = std::pair{state.vertex_shader_address,
                                       state.pixel_shader_address};
            if (async_capture_reported_.size() < 32 &&
                async_capture_reported_.insert(key).second) {
                std::fprintf(stderr,
                    "ASYNC-CAPTURE swap=%llu draw=%llu vs=%08X ps=%08X "
                    "bytes=%zu count=%u indexed=%u",
                    static_cast<unsigned long long>(state.swap_count),
                    static_cast<unsigned long long>(state.draw_count),
                    key.first, key.second, command->snapshot.size_bytes(),
                    state.last_draw.count, state.last_draw.indexed);
                for (size_t i = 0; i < state.vertex_uniform_blocks.size(); ++i) {
                    const auto& v = state.vertex_uniform_blocks[i];
                    const auto& p = state.pixel_uniform_blocks[i];
                    if (v.valid) std::fprintf(stderr, " vu%zu=%u", i, v.size);
                    if (p.valid) std::fprintf(stderr, " pu%zu=%u", i, p.size);
                }
                for (size_t i = 0; i < state.attribute_buffers.size(); ++i) {
                    const auto& a = state.attribute_buffers[i];
                    if (a.valid) std::fprintf(stderr, " ab%zu=%u/%u", i, a.size, a.stride);
                }
                std::fputc('\n', stderr);
            }
        }
        const bool swap = event == Gx2Event::swap_scan_buffers;
        if (swap) {
            command->invalidates = gx2_.take_texture_invalidates();
            invalidate_signatures(async_guest_sigs_, command->invalidates,
                                  gx2_.take_texture_recheck());
            // Only the software path's cache (textures_) is evicted by
            // invalidates; the GPU texture cache never is. Re-copy only keys
            // the software path has decoded.
            std::set<TextureKey> software;
            {
                std::lock_guard lock(async_mutex_);
                software = async_software_keys_;
            }
            for (auto it = async_known_textures_.begin();
                 it != async_known_textures_.end();) {
                if (!software.count(*it)) {
                    ++it;
                    continue;
                }
                const uint32_t image = std::get<0>(it->first);
                const uint32_t recorded = std::get<4>(it->first);
                const uint32_t image_size = recorded != 0 ? recorded : 0x1000u;
                bool overlaps = false;
                for (const auto& [buffer, size] : command->invalidates) {
                    if (size == 0xFFFFFFFFu ||
                        (image < buffer + size && buffer < image + image_size)) {
                        overlaps = true;
                        break;
                    }
                }
                it = overlaps ? async_known_textures_.erase(it) : std::next(it);
            }
            std::array<int16_t, CafeRuntime::kAudioFrameSamples> samples;
            while (cafe_.pop_audio_frame(samples)) {
                command->audio.insert(command->audio.end(), samples.begin(),
                                      samples.end());
            }
            service_audio();
        }
        async_snapshot_bytes_ += command->snapshot.size_bytes();
        {
            std::lock_guard lock(async_mutex_);
            async_queue_.push_back(std::move(command));
            if (swap) {
                ++async_swaps_queued_;
            }
            ++async_commands_;
        }
        async_cv_.notify_all();
        if (profile) {
            auto& p = capture_profile_;
            const auto now = std::chrono::steady_clock::now();
            const auto ns = [](auto duration) {
                return std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
            };
            p.prepare_ns += ns(prepared - start);
            p.collect_ns += ns(collected - prepared);
            p.finalize_ns += ns(finalized - collected);
            p.enqueue_ns += ns(now - finalized);
            if (p.last_report == std::chrono::steady_clock::time_point{})
                p.last_report = start;
            if (now - p.last_report >= std::chrono::seconds(2)) {
                std::fprintf(stderr,
                    "CAPTURE-TIME swap=%u window_ms=%.1f draws=%llu bytes=%llu "
                    "prepare_ms=%.3f collect_ms=%.3f texture_ms=%.3f "
                    "signature_ms=%.3f checks=%llu finalize_ms=%.3f enqueue_ms=%.3f\n",
                    state.swap_count,
                    std::chrono::duration<double, std::milli>(now - p.last_report).count(),
                    static_cast<unsigned long long>(p.draws),
                    static_cast<unsigned long long>(p.bytes), p.prepare_ns / 1e6,
                    p.collect_ns / 1e6, p.texture_ns / 1e6, p.signature_ns / 1e6,
                    static_cast<unsigned long long>(p.signature_checks),
                    p.finalize_ns / 1e6, p.enqueue_ns / 1e6);
                const auto reports = p.reports + 1;
                p = {};
                p.reports = reports;
                p.last_report = now;
            }
        }
        if (swap) {
            // Flip queue depth: at most async_frames_ frames ahead of the
            // render thread (like a console swap chain / GX2WaitForVsync).
            std::unique_lock lock(async_mutex_);
            if (async_swaps_queued_ - async_swaps_done_ > async_frames_) {
                const auto start = std::chrono::steady_clock::now();
                async_done_cv_.wait(lock, [&] {
                    return async_swaps_queued_ - async_swaps_done_ <=
                               async_frames_ ||
                           async_error_ != nullptr;
                });
                async_guest_wait_us_ +=
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - start)
                        .count();
            }
        }
    }

    void async_wake() {
        {
            std::lock_guard lock(async_mutex_);
            async_wake_ = true;
        }
        async_cv_.notify_all();
    }

    // Main thread: consume ring commands until woken (a main-thread wait
    // predicate may have changed) or the timeout passes with nothing queued.
    // Threaded mode: a guest / host thread may be held behind the prewarm tail; this (presenting)
    // thread then draws the compile card from its idle service loop. Returns the timeout to use.
    int service_tail_hold_card(int timeout_us) {
        if (auto* c = shcache::ShaderCache::instance(); c != nullptr && c->tail_hold_active()) {
            c->service_tail_hold();
            return std::min(timeout_us, 16000);
        }
        return timeout_us;
    }

    void async_service(int timeout_us) {
        timeout_us = service_tail_hold_card(timeout_us);
        std::unique_lock lock(async_mutex_);
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::microseconds(timeout_us);
        for (;;) {
            if (async_wake_) {
                async_wake_ = false;
                return;
            }
            if (async_queue_.empty()) {
                if (async_cv_.wait_until(lock, deadline) ==
                        std::cv_status::timeout &&
                    async_queue_.empty()) {
                    async_wake_ = false;
                    return;
                }
                continue;
            }
            auto command = std::move(async_queue_.front());
            async_queue_.pop_front();
            const bool failed = async_error_ != nullptr;
            lock.unlock();
            const auto start = std::chrono::steady_clock::now();
            if (!failed) {
                mem_.bind(&command->snapshot);
                try {
                    execute(command->event, command->state, command.get());
                } catch (...) {
                    std::lock_guard error_lock(async_mutex_);
                    async_error_ = std::current_exception();
                }
                mem_.bind(nullptr);
            }
            async_render_us_ +=
                std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - start)
                    .count();
            const bool swap =
                command->event == Gx2Event::swap_scan_buffers;
            command.reset();
            lock.lock();
            if (swap || async_error_ != nullptr) {
                if (swap) {
                    ++async_swaps_done_;
                }
                if (async_error_ != nullptr) {
                    async_swaps_done_ = async_swaps_queued_;
                }
                async_done_cv_.notify_all();
            }
        }
    }

    // ---- csrender: live-read render thread (NWIIU_RENDER_THREAD) --------
    // Snapshot mode (NWIIU_ASYNC_RENDER) keeps guest-side texture validation
    // and its reduced feature set; live mode reads guest memory like the
    // synchronous path, only on the render thread.
    bool snapshot_async() const { return async_ && !live_; }

    struct LiveCommand {
        Gx2Event event{};
        bool surface{};   // ordered surface request (op), not a GX2 event
        bool surface_async{};  // stage 2b: queued without a wait (predicted handled)
        uint64_t surface_key{};
        std::array<Gx2DescriptorCopy, 2> descriptors{};
        bool verified{};
        bool recheck{};
        Gx2SurfaceOp op{};
        Gx2State state;
        std::array<uint64_t, 5> verify{};
        std::vector<std::pair<uint32_t, uint32_t>> invalidates;
        std::vector<int16_t> audio;
        std::vector<rthread::SnapRange> snaps;  // stage 2c by-value draw inputs
        // stage 2d: content key of the DrawUse the copies were planned from
        // (0 = stage 2c set); VERIFY shadow (whole ranges, one kind each)
        uint64_t use_content{};
        uint32_t cube_mask{};   // by value (word 0 of each bound pixel texture == 3)
        bool cube_valid{};
        std::vector<rthread::SnapRange> shadow;
        std::vector<uint8_t> shadow_kind;
    };

    // NWIIU_RENDER_THREAD_VERIFY=1: content hash of the by-reference ranges
    // of a draw, per class (texture descriptors, samplers, uniform blocks,
    // indices, vertex buffers). Taken at record and again at execute; a
    // difference is a guest write that overtook the queued draw. Bindings
    // the shader does not use are included, so the count is an upper bound.
    static constexpr std::array<const char*, 5> kLiveVerifyNames{
        "texdesc", "sampler", "ublock", "index", "vertex"};
    // With stage 2c copies, `view` is the command's copies: the execute-time
    // hash then covers what the renderer actually reads.
    std::array<uint64_t, 5> live_ranges_hash(const Gx2State& state,
                                             const rthread::SnapView* view = nullptr) const {
        const auto& memory = image_.memory;
        std::array<rthread::RangeHash, 5> hash{};
        const auto add = [&](size_t kind, uint32_t address, uint64_t size) {
            if (address == 0 || size == 0) return;
            if (view != nullptr) {
                if (const uint8_t* p = view->find(address, size)) {
                    hash[kind].add(p, static_cast<size_t>(size));
                    return;
                }
            }
            try {
                memory.visit_bytes(address, size, 0,
                    [&](const uint8_t* data, size_t count) {
                        hash[kind].add(data, count);
                    });
            } catch (...) {
            }
        };
        for (const uint32_t a : state.vertex_texture_addresses) add(0, a, 0x9C);
        for (const uint32_t a : state.pixel_texture_addresses) add(0, a, 0x9C);
        for (const uint32_t a : state.pixel_sampler_addresses) add(1, a, 0x0C);
        for (const auto& b : state.vertex_uniform_blocks)
            if (b.valid) add(2, b.address, std::min<uint32_t>(b.size, 1u << 16));
        for (const auto& b : state.pixel_uniform_blocks)
            if (b.valid) add(2, b.address, std::min<uint32_t>(b.size, 1u << 16));
        const auto& draw = state.last_draw;
        if (draw.indexed && draw.indices != 0) {
            const uint64_t width = draw.index_type == 0 || draw.index_type == 4 ? 2 : 4;
            add(3, draw.indices, std::min<uint64_t>(draw.count * width, 1u << 20));
        }
        for (const auto& b : state.attribute_buffers)
            if (b.valid) add(4, b.address, std::min<uint32_t>(b.size, 1u << 16));
        std::array<uint64_t, 5> out{};
        for (size_t i = 0; i < out.size(); ++i) out[i] = hash[i].value;
        return out;
    }

    void live_rethrow() {
        std::lock_guard lock(async_mutex_);
        if (async_error_) std::rethrow_exception(async_error_);
    }

    // Guest thread: block until `ticket` commands are executed.
    void live_wait(uint64_t ticket, int kind) {
        if (live_ring_->completed() >= ticket) return;
        const auto start = std::chrono::steady_clock::now();
        const bool ok = live_ring_->wait(ticket);
        live_fence_n_[static_cast<size_t>(kind)].fetch_add(1, std::memory_order_relaxed);
        const uint64_t waited = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - start).count());
        live_fence_ns_[static_cast<size_t>(kind)].fetch_add(waited, std::memory_order_relaxed);
        live_fence_total_ns_.fetch_add(waited, std::memory_order_relaxed);  // csgpu FTR
        if (!ok) live_rethrow();
    }

    // Guest thread: queue one GX2 event. The state is by value (what the
    // console's command buffer carries); memory it points at is read live.
    void live_record(Gx2Event event, const Gx2State& state) {
        if (live_ring_->failed()) live_rethrow();
        LiveCommand& command = live_ring_->begin();
        command.surface = false;
        command.event = event;
        command.state = state;
        command.recheck = false;
        command.invalidates.clear();
        command.audio.clear();
        command.verified = live_verify_ && event == Gx2Event::draw;
        if (command.verified) command.verify = live_ranges_hash(state);
        command.snaps.clear();
        command.use_content = 0;
        command.shadow.clear();
        command.shadow_kind.clear();
        if (live_snap_ && event != Gx2Event::swap_scan_buffers) {
            const auto start = std::chrono::steady_clock::now();
            live_snap_capture(command, event, state);
            live_snap_ns_.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                        std::chrono::steady_clock::now() - start).count(),
                                    std::memory_order_relaxed);
            if (live_shadow_ && command.verified) live_shadow_capture(command, state);
        }
        if (event == Gx2Event::swap_scan_buffers) {
            if (live_desc_) live_desc_end_frame();
            command.invalidates = gx2_.take_texture_invalidates();
            command.recheck = gx2_.take_texture_recheck();
            std::array<int16_t, CafeRuntime::kAudioFrameSamples> samples;
            while (cafe_.pop_audio_frame(samples)) {
                command.audio.insert(command.audio.end(), samples.begin(),
                                     samples.end());
            }
            service_audio();
        }
        const uint64_t ticket = live_ring_->commit();
        live_commands_.fetch_add(1, std::memory_order_relaxed);
        if (live_serial_) live_wait(ticket, rthread::kFenceSerial);
    }

    // Render thread, stage 2d: publish what this shader pair reads (once per
    // pair and content key), for the guest thread's copy plan. A command whose
    // copies were planned from a different content key than the one executing
    // now counts as stale (its unread-by-plan bytes were read live).
    void live_use_publish(const Gx2State& state, const LatteTranslation& translated) {
        const uint64_t content = current_shader_hash_;
        if (current_live_->use_content != 0 && current_live_->use_content != content)
            live_use_stale_.fetch_add(1, std::memory_order_relaxed);
        const rthread::UseTable::Key key{state.vertex_shader_address,
                                         state.pixel_shader_address,
                                         state.fetch_shader_address};
        auto& seen = live_use_seen_[key];
        if (seen.published && seen.content == content) return;
        std::vector<uint8_t> instance(translated.vertex_inputs.size(), 0);
        if (instance_fetch_on()) {
            const auto& rates = fetch_rates(state);
            for (size_t i = 0; i < instance.size(); ++i)
                instance[i] = instance_rate_input(rates, translated.vertex_inputs[i].semantic) ? 1 : 0;
        }
        auto use = std::make_shared<const rthread::DrawUse>(rthread::make_draw_use(
            content, translated.vertex_inputs, instance, translated.vs_sampler_slots,
            translated.ps_sampler_slots, translated.vertex_uniform_blocks,
            translated.fragment_uniform_blocks, translated.vertex_fetch_blocks,
            translated.fragment_fetch_blocks));
        seen = {content, false, true};
        live_uses_.publish(key, std::move(use));
    }
    void live_use_mark_full(const Gx2State& state) {
        const rthread::UseTable::Key key{state.vertex_shader_address,
                                         state.pixel_shader_address,
                                         state.fetch_shader_address};
        auto& seen = live_use_seen_[key];
        if (seen.published && seen.full && seen.content == current_shader_hash_) return;
        seen = {current_shader_hash_, true, true};
        auto use = std::make_shared<rthread::DrawUse>();
        use->full = true;
        use->content = current_shader_hash_;
        live_uses_.publish(key, std::move(use));
    }

    // Guest thread, stage 2c: copy the by-reference inputs of a queued event
    // into the arena: for every event the colour / depth buffer descriptors
    // it may read (clears and scan copies too, so a later live read of a
    // re-initialised descriptor can never mix with a copied one), and for a
    // draw the ranges NWIIU_RENDER_THREAD_VERIFY checks. Bytes are those the
    // synchronous renderer would read at this point.
    void live_snap_capture(LiveCommand& command, Gx2Event event, const Gx2State& state) {
        const uint64_t ticket = live_ring_->submitted() + 1;
        std::array<uint64_t, 5> bytes{};
        std::array<uint64_t, 5> ranges{};
        auto& plan = live_snap_plan_;
        plan.clear();
        // stage 2e: descriptors from the shared, content-checked slots
        const uint64_t desc_done = live_desc_ ? live_ring_->completed() : 0;
        const size_t desc_first = command.snaps.size();
        // plan a range (copied at the next flush)
        const auto add = [&](uint32_t kind, uint32_t address, uint64_t size) {
            if (address == 0 || size == 0 || size > 0xFFFFFFFFull) return;
            if (live_desc_ && kind <= rthread::kSnapSampler &&
                size <= rthread::DescCache::kStride &&
                live_desc_add(command, desc_first, address, static_cast<uint32_t>(size),
                              ticket, desc_done))
                return;
            if (!plan.empty() && plan.back().address == address && plan.back().size >= size)
                return;  // same binding again
            plan.push_back({kind, address, size, 0});
        };
        // one arena allocation for every planned range (the consumer's
        // completed count is read once, not per range), then the copies;
        // returns the start of the block (nullptr: everything read live)
        const auto flush = [&]() -> uint8_t* {
            if (plan.empty()) return nullptr;
            uint64_t total = 0;
            for (auto& r : plan) {
                r.at = total;
                total += (r.size + 15) & ~uint64_t{15};
            }
            uint64_t offset = 0;
            uint8_t* to = total > live_snap_->capacity() ? nullptr : live_snap_->alloc(
                static_cast<size_t>(total), ticket,
                [this] { return live_ring_->completed(); },
                [this](uint64_t t) {
                    live_wait(t, rthread::kFenceSnap);
                    return true;
                },
                &offset);
            if (to == nullptr) {  // read live, as without the copy
                live_snap_overflow_.fetch_add(plan.size(), std::memory_order_relaxed);
                plan.clear();
                return nullptr;
            }
            for (auto& r : plan) {
                try {
                    image_.memory.read_bytes(
                        r.address, std::span<uint8_t>(to + r.at, static_cast<size_t>(r.size)), 0);
                } catch (...) {
                    r.size = 0;  // unmapped: the renderer meets the fault live, as before
                    continue;
                }
                command.snaps.push_back({r.address, static_cast<uint32_t>(r.size), offset + r.at});
                bytes[r.kind] += r.size;
                ++ranges[r.kind];
            }
            return to;
        };
        live_snap_descriptors(plan, state, add);
        command.cube_valid = false;
        if (event == Gx2Event::draw) {
            std::shared_ptr<const rthread::DrawUse> use;
            if (live_snap_level_ >= 2) {
                use = live_uses_.find({state.vertex_shader_address, state.pixel_shader_address,
                                       state.fetch_shader_address});
                if (use != nullptr && use->full) use = nullptr;
            }
            if (use != nullptr) {
                live_snap_narrow(command, state, *use, add, flush);
                command.use_content = use->content;
                ++live_snap_narrowed_;
            } else {
                live_snap_full(state, add, live_snap_vtx_max_);
                flush();
                live_snap_unplanned_ += live_snap_level_ >= 2;
            }
        } else {
            flush();
        }
        plan.clear();
        for (size_t i = 0; i < bytes.size(); ++i) {
            if (bytes[i] != 0) live_snap_bytes_[i].fetch_add(bytes[i], std::memory_order_relaxed);
            if (ranges[i] != 0) live_snap_range_n_[i].fetch_add(ranges[i], std::memory_order_relaxed);
        }
    }

    // Stage 2e (rthread::DescCache): serve one descriptor range of a command
    // from a shared slot whose bytes equal the live bytes now. false = not
    // served (fault, table full, no free slot): the caller plans the stage 2d
    // copy instead.
    bool live_desc_add(LiveCommand& command, size_t first, uint32_t address, uint32_t size,
                       uint64_t ticket, uint64_t done) {
        for (size_t i = first; i < command.snaps.size(); ++i) {
            const auto& r = command.snaps[i];
            if (r.address == address && r.size >= size) return true;  // already in this command
        }
        uint8_t buffer[rthread::DescCache::kStride];
        const uint8_t* live = image_.memory.flat_span(address, size);
        if (live == nullptr) {
            try {
                image_.memory.read_bytes(address, std::span<uint8_t>(buffer, size), 0);
            } catch (...) {
                return false;  // unmapped: the plan path meets it as before
            }
            live = buffer;
        }
        const uint64_t offset = live_desc_->get(address, size, live, ticket, done);
        if (offset == rthread::DescCache::kMiss) return false;
        command.snaps.push_back({address, size, offset});
        return true;
    }
    // Guest thread, at each swap: unmap descriptors unused in the frame and
    // fold the cache counters into the RT-STATS atomics.
    void live_desc_end_frame() {
        live_desc_->end_frame();
        const auto st = live_desc_->take_stats();
        live_desc_n_[0].fetch_add(st.hits, std::memory_order_relaxed);
        live_desc_n_[1].fetch_add(st.fills, std::memory_order_relaxed);
        live_desc_n_[2].fetch_add(st.rewrites, std::memory_order_relaxed);
        live_desc_n_[3].fetch_add(st.misses, std::memory_order_relaxed);
        live_desc_mapped_.store(live_desc_->mapped(), std::memory_order_relaxed);
    }

    // colour / depth buffer descriptors (GX2ColorBuffer 0x9C, GX2DepthBuffer
    // 0xAC) for every event, as the snapshot capture of NWIIU_ASYNC_RENDER
    // takes them (a clear and a later draw must read the same bytes).
    struct LivePlanned {
        uint32_t kind{}, address{};
        uint64_t size{}, at{};  // at = offset in the command's arena block
    };
    template <class Add>
    static void live_snap_descriptors(const std::vector<LivePlanned>& planned,
                                      const Gx2State& state, Add&& add) {
        const auto descriptor = [&](uint32_t address, uint32_t size) {
            if (address == 0) return;
            for (const auto& r : planned)
                if (r.address == address && r.size >= size) return;
            add(0, address, size);
        };
        for (const auto& buffer : state.color_buffers) descriptor(buffer.args[0], 0x9C);
        descriptor(state.depth_buffer_address, 0xAC);
        descriptor(state.last_color_clear.args[0], 0x9C);
        descriptor(state.last_depth_stencil_clear.args[0], 0xAC);
        descriptor(state.last_scan_copy.args[0], 0x9C);
    }

    // stage 2c set: every bound range of the draw (the ranges
    // NWIIU_RENDER_THREAD_VERIFY hashes). Vertex buffers over `vtx_max` stay live.
    template <class Add>
    void live_snap_full(const Gx2State& state, Add&& add, uint32_t vtx_max) {
        for (const uint32_t a : state.vertex_texture_addresses) add(0, a, 0x9C);
        for (const uint32_t a : state.pixel_texture_addresses) add(0, a, 0x9C);
        for (const uint32_t a : state.pixel_sampler_addresses) add(1, a, 0x0C);
        for (const auto& b : state.vertex_uniform_blocks)
            if (b.valid) add(2, b.address, std::min<uint32_t>(b.size, 1u << 16));
        for (const auto& b : state.pixel_uniform_blocks)
            if (b.valid) add(2, b.address, std::min<uint32_t>(b.size, 1u << 16));
        const auto& draw = state.last_draw;
        if (draw.indexed && draw.indices != 0) {
            const uint64_t width = draw.index_type == 0 || draw.index_type == 4 ? 2 : 4;
            add(3, draw.indices, std::min<uint64_t>(draw.count * width, 1u << 20));
        }
        for (const auto& b : state.attribute_buffers) {
            if (!b.valid || b.size == 0) continue;
            if (b.size > vtx_max) {
                live_snap_vtx_skipped_.fetch_add(1, std::memory_order_relaxed);
                live_snap_vtx_skipped_bytes_.fetch_add(b.size, std::memory_order_relaxed);
                continue;  // too large to copy per draw: read live
            }
            add(4, b.address, b.size);
        }
    }

    // stage 2d set: only what the pair's shaders read (snap_plan.h). Two
    // flushes: descriptors, textures, blocks and indices first (the drawn
    // vertex range comes from the copied indices), then the vertex spans.
    // The cube mask (word 0 of every bound pixel texture) travels by value.
    template <class Add, class Flush>
    void live_snap_narrow(LiveCommand& command, const Gx2State& state,
                          const rthread::DrawUse& use, Add&& add, Flush&& flush) {
        // wwhd2: with NWIIU_TEX_ARRAY the mask depends on the renderer's
        // target maps (static_array_texture), so it is read live, not snapped.
        const bool cube = latte_cube_enabled() && !latte_tex_array_enabled();
        const rthread::PlanOptions options{vtx_range_on_, ub_oor_read_enabled(), false};
        if (cube) {
            uint32_t mask = 0;
            try {
                for (size_t slot = 0; slot < state.pixel_texture_addresses.size() && slot < 32; ++slot) {
                    const uint32_t d = state.pixel_texture_addresses[slot];
                    if (d != 0 && image_.memory.read32(d, 0) == 3u) mask |= 1u << slot;
                }
                command.cube_mask = mask;
                command.cube_valid = true;
            } catch (...) {
                command.cube_valid = false;  // the renderer reads it live, as before
            }
        }
        rthread::plan_textures(state, use, options, add);
        rthread::plan_blocks(state, use, options, add);
        const auto& draw = state.last_draw;
        const auto desc = drawprep_desc(draw);
        const uint64_t index_bytes = draw.indexed ? uint64_t{draw.count} * drawprep::index_size(desc) : 0;
        const bool copy_indices = draw.indexed && draw.indices != 0 && index_bytes != 0 &&
                                  index_bytes <= (1u << 20);
        if (copy_indices) add(3, draw.indices, index_bytes);
        const size_t index_slot = copy_indices ? live_snap_plan_.size() - 1 : SIZE_MAX;
        const bool index_planned = copy_indices && live_snap_plan_.back().address == draw.indices &&
                                   live_snap_plan_.back().size >= index_bytes;
        uint8_t* block = flush();
        drawprep::IndexRange range;
        if (draw.indexed) {
            const bool copied = block != nullptr && index_planned &&
                                live_snap_plan_[index_slot].size != 0;
            if (copied) {
                range = rthread::scan_index_range(desc, block + live_snap_plan_[index_slot].at);
            } else if (draw.count != 0) {
                // not copied (too large / overflow): the range from live bytes,
                // as the renderer will read them
                try {
                    range = drawprep::read_indices(image_.memory, desc, live_snap_index_scratch_);
                } catch (...) {
                    range = {};
                }
            }
        } else {
            range = rthread::scan_index_range(desc, nullptr);
        }
        live_snap_plan_.clear();
        if (!use.inputs.empty()) {
            // stage 2e: how the renderer will read this draw's vertices
            // (drawn index range with NWIIU_VTX_RANGE, else whole buffers)
            const bool range_mode = options.vertex_ranges && !range.empty &&
                                    range.max_index - range.min_index < drawprep::max_range_vertices;
            live_vtx_mode_[range_mode ? 0 : (options.vertex_ranges ? 1 : 2)].fetch_add(
                1, std::memory_order_relaxed);
        }
        rthread::plan_vertices(state, use, options, range,
            [&](uint32_t kind, uint32_t address, uint64_t size) {
                if (size > live_snap_vtx_max_) {
                    live_snap_vtx_skipped_.fetch_add(1, std::memory_order_relaxed);
                    live_snap_vtx_skipped_bytes_.fetch_add(size, std::memory_order_relaxed);
                    return;
                }
                add(kind, address, size);
            });
        flush();
    }

    // VERIFY with level 2: the stage 2c set again, into the shadow arena, with
    // its class per range (rthread::ReadCheck compares every renderer read).
    void live_shadow_capture(LiveCommand& command, const Gx2State& state) {
        const uint64_t ticket = live_ring_->submitted() + 1;
        const auto add = [&](uint32_t kind, uint32_t address, uint64_t size) -> const uint8_t* {
            if (address == 0 || size == 0) return nullptr;
            uint64_t offset = 0;
            uint8_t* to = live_shadow_->alloc(
                static_cast<size_t>(size), ticket,
                [this] { return live_ring_->completed(); },
                [this](uint64_t t) {
                    live_wait(t, rthread::kFenceSnap);
                    return true;
                },
                &offset);
            if (to == nullptr) return nullptr;
            try {
                image_.memory.read_bytes(address, std::span<uint8_t>(to, static_cast<size_t>(size)), 0);
            } catch (...) {
                return nullptr;
            }
            command.shadow.push_back({address, static_cast<uint32_t>(size), offset});
            command.shadow_kind.push_back(static_cast<uint8_t>(kind));
            return to;
        };
        live_snap_full(state, add, 8u << 20);
    }

    // Guest thread: a surface operation that needs its result (or may write
    // guest memory). Runs on the render thread behind every queued event,
    // the guest waits (Cemu: finished when the GX2 call returns).
    // Stage 2b (NWIIU_RENDER_THREAD_SURF_ASYNC=1): copy / clear / depth copy
    // requests whose last answer for the same key was "handled" are queued
    // without the wait and answer "handled" at once; the descriptors travel
    // by value. If the render thread then does not handle one (a
    // misprediction) it runs the guest-RAM fallback itself, in queue order,
    // and the next request of that key is synchronous again.
    bool live_surface_request(const Gx2SurfaceOp& op) {
        if (op.kind == Gx2SurfaceOp::Kind::invalidate &&
            readback_policy_ == ReadbackPolicy::never) {
            return false;  // the hook would do nothing: no fence
        }
        if (live_ring_->failed()) live_rethrow();
        if (live_surf_async_ != 0 && live_predictor_.take_new_mispredicts()) {
            // The render thread already ran the fallback in order; drain so
            // the guest also sees its guest-RAM result from here on.
            live_wait(live_ring_->submitted(), rthread::kFenceSurface);
            static int logged = 0;
            if (logged++ < 16) {
                std::fprintf(stderr, "RT-SURF mispredict total=%llu: drained, key back to sync\n",
                             static_cast<unsigned long long>(live_predictor_.mispredicts()));
            }
        }
        std::array<Gx2DescriptorCopy, 2> descriptors{};
        uint64_t key = 0;
        if (op.kind != Gx2SurfaceOp::Kind::invalidate) {
            const auto sizes = gx2_surface_op_descriptor_sizes(op);
            const std::array<uint32_t, 2> addresses{op.a, op.b};
            bool captured = true;
            for (size_t i = 0; i < 2; ++i) {
                if (sizes[i] == 0 || addresses[i] == 0) continue;
                descriptors[i].address = addresses[i];
                descriptors[i].size = sizes[i];
                try {
                    image_.memory.read_bytes(
                        addresses[i], std::span<uint8_t>(descriptors[i].bytes.data(), sizes[i]), 0);
                } catch (...) {
                    descriptors[i] = {};
                    captured = false;
                }
            }
            if (captured) {
                // pmfix: content key, no descriptor addresses (a display-list
                // replayed GX2CopySurface passes moving replay-block copies).
                std::array<uint8_t, 2 * Gx2DescriptorCopy::kMaxBytes> bytes{};
                std::memcpy(bytes.data(), descriptors[0].bytes.data(), descriptors[0].size);
                std::memcpy(bytes.data() + descriptors[0].size, descriptors[1].bytes.data(),
                            descriptors[1].size);
                key = rthread::surface_op_key(static_cast<uint32_t>(op.kind), op.mode,
                                              op.sub_resource_args, descriptors[0].size != 0,
                                              descriptors[1].size != 0, bytes.data(),
                                              descriptors[0].size + descriptors[1].size);
            }
        }
        const bool kind_async = live_surf_async_ >= 2 ||
                                (live_surf_async_ == 1 && op.kind == Gx2SurfaceOp::Kind::clear);
        const bool queue_async = kind_async && key != 0 && live_predictor_.predict_handled(key);
        LiveCommand& command = live_ring_->begin();
        command.surface = true;
        command.surface_async = queue_async;
        command.surface_key = key;
        command.descriptors = descriptors;
        command.verified = false;
        command.op = op;
        const uint64_t ticket = live_ring_->commit();
        live_commands_.fetch_add(1, std::memory_order_relaxed);
        if (queue_async) {
            live_surface_async_n_.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
        live_wait(ticket, rthread::kFenceSurface);
        return live_surface_result_.load(std::memory_order_acquire);
    }

    // Render thread: one surface request from the ring.
    void live_execute_surface(const LiveCommand& command) {
        const bool has_copies = command.descriptors[0].size != 0 || command.descriptors[1].size != 0;
        desc_overlay_ = has_copies ? &command.descriptors : nullptr;
        bool handled = false;
        try {
            handled = surface_hook(command.op);
        } catch (...) {
            desc_overlay_ = nullptr;
            throw;
        }
        desc_overlay_ = nullptr;
        const size_t kind = static_cast<size_t>(command.op.kind) & 3;
        live_surface_n_[kind].fetch_add(1, std::memory_order_relaxed);
        if (handled) live_surface_yes_[kind].fetch_add(1, std::memory_order_relaxed);
        const bool mispredict = command.surface_key != 0 &&
            live_predictor_.resolve(command.surface_key, command.surface_async, handled);
        if (!command.surface_async) {
            live_surface_result_.store(handled, std::memory_order_release);
            return;
        }
        if (mispredict) {
            static int logged = 0;
            if (logged++ < 32) {
                std::fprintf(stderr,
                             "RT-SURF mispredict kind=%u a=%08X b=%08X sub=%08X key=%016llX swap=%llu: "
                             "guest-RAM fallback on the render thread\n",
                             static_cast<unsigned>(command.op.kind), command.op.a, command.op.b,
                             command.op.sub_resource_args,
                             static_cast<unsigned long long>(command.surface_key),
                             static_cast<unsigned long long>(swap_count_));
            }
            gx2_.apply_surface_fallback(command.op, command.descriptors);
        }
    }

    // Render (SDL main) thread: execute queued commands until interrupted
    // (the machine's main-thread wait predicate may have changed) or the
    // timeout passes with nothing queued.
    void live_service(int timeout_us) {
        timeout_us = service_tail_hold_card(timeout_us);
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::microseconds(timeout_us);
        for (;;) {
            LiveCommand* command = live_ring_->peek();
            if (command == nullptr) {
                if (live_ring_->wait_work(deadline) !=
                    rthread::Ring<LiveCommand>::Wake::work) {
                    return;
                }
                continue;
            }
            const auto start = std::chrono::steady_clock::now();
            bool swap = false;
            if (!live_ring_->failed()) {
                try {
                    if (command->surface) {
                        live_execute_surface(*command);
                    } else {
                        const rthread::SnapView view(
                            command->snaps.data(), command->snaps.size(),
                            live_snap_ ? live_snap_->base() : nullptr, &live_snap_sorted_);
                        if (command->verified) {
                            const auto now_hash = live_ranges_hash(
                                command->state, view.empty() ? nullptr : &view);
                            ++live_verify_draws_;
                            for (size_t i = 0; i < now_hash.size(); ++i)
                                live_verify_bad_[i] += now_hash[i] != command->verify[i];
                        }
                        // stage 2d VERIFY: compare every read with the shadow
                        const rthread::SnapView shadow(
                            command->shadow.data(), command->shadow.size(),
                            live_shadow_ ? live_shadow_->base() : nullptr, &live_shadow_sorted_);
                        const bool checked = live_shadow_ && command->verified && !shadow.empty();
                        if (checked) {
                            live_check_.begin(&shadow, command->shadow_kind.data());
                            mem_.check(&live_check_);
                        }
                        swap = command->event == Gx2Event::swap_scan_buffers;
                        current_live_ = command;
                        mem_.overlay(&view);
                        execute(command->event, command->state, nullptr);
                        mem_.overlay(nullptr);
                        current_live_ = nullptr;
                        if (checked) {
                            mem_.check(nullptr);
                            live_check_.end();
                        }
                    }
                } catch (...) {
                    current_live_ = nullptr;
                    mem_.overlay(nullptr);
                    mem_.check(nullptr);
                    if (live_check_.active()) live_check_.end();
                    {
                        std::lock_guard lock(async_mutex_);
                        async_error_ = std::current_exception();
                    }
                    live_ring_->fail();
                }
            }
            {
                const uint64_t busy = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - start).count());
                live_busy_ns_ += busy;
                live_busy_total_ns_.fetch_add(busy, std::memory_order_relaxed);  // csgpu FTR
                live_cmds_total_.fetch_add(1, std::memory_order_relaxed);
            }
            live_ring_->complete();
            if (swap && ++live_swaps_ % 300 == 0) live_stats();
        }
    }

    void live_stats() {
        const auto ring = live_ring_->stats();
        std::string fences;
        for (int kind = 0; kind < rthread::kFenceKinds; ++kind) {
            const uint64_t n = live_fence_n_[static_cast<size_t>(kind)].exchange(0);
            const uint64_t ns = live_fence_ns_[static_cast<size_t>(kind)].exchange(0);
            char text[96];
            std::snprintf(text, sizeof text, " %s=%.1f/%.2fms",
                          rthread::fence_name(kind), n / 300.0, ns / 300.0 / 1e6);
            fences += text;
        }
        // surface requests per frame by kind, and how many the GPU handled
        // (stage 2b: a handled copy / clear needs no guest-RAM fallback).
        static constexpr std::array<const char*, 4> kSurfaceNames{
            "invalidate", "copy", "clear", "copy_depth"};
        fences += " surface_kinds(n/handled per frame):";
        for (size_t kind = 0; kind < kSurfaceNames.size(); ++kind) {
            char text[96];
            std::snprintf(text, sizeof text, " %s=%.1f/%.1f", kSurfaceNames[kind],
                          live_surface_n_[kind].exchange(0) / 300.0,
                          live_surface_yes_[kind].exchange(0) / 300.0);
            fences += text;
        }
        {
            char text[96];
            std::snprintf(text, sizeof text, " surf_async=%.1f mispredict_total=%llu",
                          live_surface_async_n_.exchange(0) / 300.0,
                          static_cast<unsigned long long>(live_predictor_.mispredicts()));
            fences += text;
        }
        if (live_snap_) {
            // stage 2c copies per frame: KB per class, vertex buffers left
            // live for size, ranges that did not fit the arena (total)
            static constexpr std::array<const char*, 5> kSnapNames{
                "texdesc", "sampler", "ublock", "index", "vertex"};
            fences += " snap_kb(per frame):";
            for (size_t i = 0; i < kSnapNames.size(); ++i) {
                char text[64];
                std::snprintf(text, sizeof text, " %s=%.1f", kSnapNames[i],
                              live_snap_bytes_[i].exchange(0) / 300.0 / 1024.0);
                fences += text;
            }
            char text[320];
            std::snprintf(text, sizeof text,
                          " copy_ms=%.3f vtx_live=%.1f/%.1fKB overflow_total=%llu ranges(per frame):",
                          live_snap_ns_.exchange(0) / 300.0 / 1e6,
                          live_snap_vtx_skipped_.exchange(0) / 300.0,
                          live_snap_vtx_skipped_bytes_.exchange(0) / 300.0 / 1024.0,
                          static_cast<unsigned long long>(live_snap_overflow_.load()));
            fences += text;
            for (size_t i = 0; i < kSnapNames.size(); ++i) {
                std::snprintf(text, sizeof text, " %s=%.0f", kSnapNames[i],
                              live_snap_range_n_[i].exchange(0) / 300.0);
                fences += text;
            }
            if (live_snap_level_ >= 2) {
                // stage 2d: draws planned from a published DrawUse vs copied
                // as stage 2c (pair not yet translated / software path), uses
                // whose content key no longer matched at execute (total)
                const uint64_t narrowed = live_snap_narrowed_.exchange(0);
                const uint64_t unplanned = live_snap_unplanned_.exchange(0);
                std::snprintf(text, sizeof text,
                              " planned=%.1f%% unplanned=%.1f use_stale_total=%llu uses=%zu",
                              narrowed + unplanned == 0
                                  ? 0.0
                                  : 100.0 * static_cast<double>(narrowed) /
                                        static_cast<double>(narrowed + unplanned),
                              unplanned / 300.0,
                              static_cast<unsigned long long>(live_use_stale_.load()),
                              live_uses_.size());
                fences += text;
                std::snprintf(text, sizeof text, " vtx_draws(range/whole/off)=%.0f/%.0f/%.0f",
                              live_vtx_mode_[0].exchange(0) / 300.0,
                              live_vtx_mode_[1].exchange(0) / 300.0,
                              live_vtx_mode_[2].exchange(0) / 300.0);
                fences += text;
            }
            if (live_desc_) {
                // stage 2e: descriptor uses per frame served by a shared slot
                // (hit), a new slot (fill / rewrite = same address, new bytes)
                // or the stage 2d copy (miss); addresses mapped
                std::snprintf(text, sizeof text,
                              " desc(hit/fill/rewrite/miss per frame)=%.0f/%.1f/%.1f/%.1f desc_mapped=%llu",
                              live_desc_n_[0].exchange(0) / 300.0,
                              live_desc_n_[1].exchange(0) / 300.0,
                              live_desc_n_[2].exchange(0) / 300.0,
                              live_desc_n_[3].exchange(0) / 300.0,
                              static_cast<unsigned long long>(live_desc_mapped_.load()));
                fences += text;
            }
        }
        std::string verify;
        if (live_shadow_) {
            // stage 2d: per class, draws where a renderer read returned bytes
            // other than the record-time bytes (bad) and draws where a read of
            // a by-reference range was not served by the copies (cover_miss)
            char text[96];
            std::snprintf(text, sizeof text, " read_check draws=%llu reads=%llu bad:",
                          static_cast<unsigned long long>(live_check_.draws()),
                          static_cast<unsigned long long>(live_check_.checked()));
            verify += text;
            for (size_t i = 0; i < kLiveVerifyNames.size(); ++i) {
                std::snprintf(text, sizeof text, " %s=%llu", kLiveVerifyNames[i],
                              static_cast<unsigned long long>(live_check_.bad(i)));
                verify += text;
            }
            verify += " cover_miss:";
            for (size_t i = 0; i < kLiveVerifyNames.size(); ++i) {
                std::snprintf(text, sizeof text, " %s=%llu", kLiveVerifyNames[i],
                              static_cast<unsigned long long>(live_check_.miss(i)));
                verify += text;
            }
            std::snprintf(text, sizeof text, " first_bad=%08X", live_check_.first_bad_address());
            verify += text;
            // stage 2e: what the renderer actually read of the copied classes
            verify += " read_kb(per frame):";
            for (size_t i = 0; i < kLiveVerifyNames.size(); ++i) {
                std::snprintf(text, sizeof text, " %s=%.1f", kLiveVerifyNames[i],
                              live_check_.read_bytes(i) / 300.0 / 1024.0);
                verify += text;
            }
            live_check_.reset_counts();
            // the stage 2c whole-range hash below is an upper bound once the
            // copies are narrowed (unread bytes the guest rewrote count too)
            verify += " |";
        }
        if (live_verify_) {
            char text[64];
            std::snprintf(text, sizeof text, " verify_draws=%llu bad:",
                          static_cast<unsigned long long>(live_verify_draws_));
            verify += text;
            for (size_t i = 0; i < live_verify_bad_.size(); ++i) {
                std::snprintf(text, sizeof text, " %s=%llu", kLiveVerifyNames[i],
                              static_cast<unsigned long long>(live_verify_bad_[i]));
                verify += text;
            }
            live_verify_draws_ = 0;
            live_verify_bad_ = {};
        }
        // per frame over the last 300 swaps: commands, render-thread busy
        // time, fence waits as count/ms; ring totals since start.
        std::fprintf(stderr,
                     "RT-STATS swap=%llu cmds=%.0f busy_ms=%.2f fences(n/ms per frame):%s "
                     "depth_max=%llu full=%llu parks_guest=%llu parks_render=%llu%s\n",
                     static_cast<unsigned long long>(swap_count_),
                     live_commands_.exchange(0) / 300.0, live_busy_ns_ / 300.0 / 1e6,
                     fences.c_str(), static_cast<unsigned long long>(ring.max_depth),
                     static_cast<unsigned long long>(ring.full_waits),
                     static_cast<unsigned long long>(ring.producer_parks),
                     static_cast<unsigned long long>(ring.consumer_parks),
                     verify.c_str());
        live_busy_ns_ = 0;
        live_ring_->reset_max_depth();
    }

    bool live_{};
    bool live_serial_{};
    bool live_verify_{};
    std::unique_ptr<rthread::Ring<LiveCommand>> live_ring_;
    const LiveCommand* current_live_{};        // render thread only
    std::atomic<bool> live_surface_result_{};
    uint32_t live_surf_async_{};
    rthread::SurfacePredictor live_predictor_;
    std::atomic<uint64_t> live_surface_async_n_{};
    const std::array<Gx2DescriptorCopy, 2>* desc_overlay_{};  // render thread only
    std::atomic<uint64_t> live_commands_{};
    std::array<std::atomic<uint64_t>, rthread::kFenceKinds> live_fence_n_{};
    std::array<std::atomic<uint64_t>, 4> live_surface_n_{};
    std::array<std::atomic<uint64_t>, 4> live_surface_yes_{};
    std::array<std::atomic<uint64_t>, rthread::kFenceKinds> live_fence_ns_{};
    uint64_t live_busy_ns_{}, live_swaps_{};   // render thread only
    // csgpu NWIIU_FRAME_TRACE: monotonic totals for the per-frame FTR line
    std::atomic<uint64_t> live_busy_total_ns_{}, live_cmds_total_{}, live_fence_total_ns_{};
    uint64_t last_swap_ns_{};
    uint64_t ftr_busy_{}, ftr_cmds_{}, ftr_fence_{};
    // stage 2c (NWIIU_RENDER_THREAD_SNAP=1): arena of by-value draw inputs
    // (allocated by the guest thread, read by the render thread).
    std::unique_ptr<rthread::SnapArena> live_snap_;
    std::vector<rthread::SnapView::Sorted> live_snap_sorted_;  // render thread only
    uint32_t live_snap_vtx_max_{1u << 20};
    std::array<std::atomic<uint64_t>, 5> live_snap_bytes_{};
    std::atomic<uint64_t> live_snap_vtx_skipped_{}, live_snap_vtx_skipped_bytes_{};
    std::atomic<uint64_t> live_snap_overflow_{}, live_snap_ns_{};
    // stage 2e (NWIIU_RENDER_THREAD_SNAP_DESC=1): guest thread only
    std::unique_ptr<rthread::DescCache> live_desc_;
    std::array<std::atomic<uint64_t>, 4> live_desc_n_{};  // hit, fill, rewrite, miss
    std::atomic<uint64_t> live_desc_mapped_{};
    // narrowed draws by vertex read: drawn range, whole buffer (range empty /
    // pathological), whole buffer (VTX_RANGE off)
    std::array<std::atomic<uint64_t>, 3> live_vtx_mode_{};
    // stage 2d (NWIIU_RENDER_THREAD_SNAP=2)
    uint32_t live_snap_level_{};
    rthread::UseTable live_uses_;               // render thread publishes, guest reads
    struct LiveUseSeen { uint64_t content{}; bool full{}; bool published{}; };
    std::unordered_map<rthread::UseTable::Key, LiveUseSeen, rthread::UseTable::KeyHash>
        live_use_seen_;                         // render thread only
    std::atomic<uint64_t> live_snap_narrowed_{}, live_snap_unplanned_{};
    std::array<std::atomic<uint64_t>, 5> live_snap_range_n_{};
    std::vector<LivePlanned> live_snap_plan_;   // guest thread only
    std::atomic<uint64_t> live_use_stale_{};
    std::vector<uint32_t> live_snap_index_scratch_;  // guest thread only
    std::unique_ptr<rthread::SnapArena> live_shadow_;  // VERIFY read check
    std::vector<rthread::SnapView::Sorted> live_shadow_sorted_;  // render thread only
    rthread::ReadCheck live_check_;             // render thread only
    uint64_t live_verify_draws_{};             // render thread only
    std::array<uint64_t, 5> live_verify_bad_{};

    ExecutionImage& image_;
    CafeRuntime& cafe_;
    Gx2Runtime& gx2_;
    SdlGamePadDisplay gamepad_display_;
    SdlController controller_;
    SplashInputBindings bindings_{input_config_path()};
    bool capturing_gamepad_{};
    std::optional<std::string> previous_background_hint_;

    DsuController dsu_;
    // all renderer guest reads go through mem_ (live in sync mode,
    // the command's snapshot in async mode).
    RenderMemory mem_{image_.memory};
    bool async_{};
    uint64_t event_pump_ms_{};
    uint32_t async_frames_{2};
    std::mutex async_mutex_;
    std::condition_variable async_cv_;
    std::condition_variable async_done_cv_;
    std::deque<std::unique_ptr<AsyncCommand>> async_queue_;
    bool async_wake_{};
    uint64_t async_swaps_queued_{};
    uint64_t async_swaps_done_{};
    std::atomic<uint64_t> async_commands_{};
    std::exception_ptr async_error_;
    std::set<TextureKey> async_known_textures_;    // guest thread only
    std::set<std::pair<uint32_t, uint32_t>> async_capture_reported_;
    std::atomic<uint64_t> async_texture_copies_{}; // written by guest thread
    std::atomic<uint64_t> async_snapshot_bytes_{};
    std::atomic<uint64_t> async_guest_wait_us_{};
    std::atomic<uint64_t> async_render_us_{};
    std::atomic<bool> async_software_used_{};
    std::atomic<uint64_t> async_texture_bytes_{};
    std::set<TextureKey> async_software_keys_; // guarded by async_mutex_
    // Generic FPS counter: window title once a second (NWIIU_TITLE_FPS=0 off),
    // same line on stderr every 5 s.
    void fps_tick(uint32_t swap) {
        static const char* off = NWII_CACHED_GETENV("NWIIU_TITLE_FPS");
        static const char* base_env = NWII_CACHED_GETENV("NWIIU_WINDOW_TITLE");
        const uint64_t now = SDL_GetTicks();
        if (fps_last_ == 0) {
            fps_last_ = now;
            fps_log_ = now;
            return;
        }
        // pmasync: per-frame time spikes (NWIIU_FRAME_TIMES=1, logging only).
        static const int frame_times =
            framecost::frame_times_mode(NWII_CACHED_GETENV("NWIIU_FRAME_TIMES"));
        hostpc::on_swap(swap);  // cshotspot NWIIU_HOSTPC_SAMPLE (off: one cached bool)
        // cscombo3 NWIIU_GPU_TIME: frame tags + GT / GPU-TIME-WIN lines
        if (const int gt = gputime::mode(); gt != 0) gputime::on_swap(swap, gt);
        oplog::set_swap(swap);  // heapscan NWIIU_HEAP_OPLOG frame tag (one relaxed store)
        if ((swap & 63u) == 0 && oplog::on()) oplog::flush();
        if (frame_times != 0) {
            const uint64_t ns = SDL_GetTicksNS();
            if (frame_prev_ns_ != 0) {
                const double ms = static_cast<double>(ns - frame_prev_ns_) / 1e6;
                ++frame_n_;
                if (frame_times == 2) std::fprintf(stderr, "FT swap=%u ms=%.2f\n", swap, ms);
                frame_max_ms_ = std::max(frame_max_ms_, ms);
                frame_gt50_ += ms > 50.0;
                frame_gt100_ += ms > 100.0;
                // csgpu NWIIU_FRAME_TRACE=<lo>-<hi>: one FTR line per frame in range
                static uint32_t tr_lo = 0, tr_hi = 0;
                static const bool tr = gpuenc::parse_range(
                    NWII_CACHED_GETENV("NWIIU_FRAME_TRACE"), tr_lo, tr_hi);
                const bool trace = tr && swap >= tr_lo && swap <= tr_hi;
                std::string cost;
                if (framecost::on()) cost = framecost::take_and_reset();
                if (ms > 50.0) {
                    if (framecost::on()) {
                        std::fprintf(stderr, "FRAME-SPIKE swap=%u ms=%.1f cost %s\n", swap,
                                     ms, cost.c_str());
                    } else {
                        std::fprintf(stderr, "FRAME-SPIKE swap=%u ms=%.1f\n", swap,
                                     ms);
                    }
                }
                if (tr) {
                    const uint64_t busy = live_busy_total_ns_.load(std::memory_order_relaxed);
                    const uint64_t cmds = live_cmds_total_.load(std::memory_order_relaxed);
                    const uint64_t fence = live_fence_total_ns_.load(std::memory_order_relaxed);
                    if (trace)
                        std::fprintf(stderr,
                                     "FTR swap=%u ms=%.2f rt_busy=%.2f rt_cmds=%llu gwait=%.2f "
                                     "swap_ms=%.2f %s\n",
                                     swap, ms, (busy - ftr_busy_) / 1e6,
                                     static_cast<unsigned long long>(cmds - ftr_cmds_),
                                     (fence - ftr_fence_) / 1e6, last_swap_ns_ / 1e6,
                                     cost.c_str());
                    ftr_busy_ = busy;
                    ftr_cmds_ = cmds;
                    ftr_fence_ = fence;
                }
                // cscemu NWIIU_FRAME_COST=2: steady-state window averages
                if (framecost::window_on() && framecost::window().full()) {
                    std::fprintf(stderr, "%s\n", framecost::window().report(swap).c_str());
                    framecost::window().clear();
                }
            }
            frame_prev_ns_ = ns;
        }
        ++fps_frames_;
        if (now - fps_last_ < 1000) {
            return;
        }
        const double seconds = (now - fps_last_) / 1000.0;
        const double fps = fps_frames_ / seconds;
        char line[160];
        std::snprintf(line, sizeof line, "%s | %.1f fps | %.1f ms | swap %u",
                      base_env != nullptr ? base_env : "nWiiURecomp", fps,
                      fps > 0 ? 1000.0 / fps : 0.0, swap);
        if ((off == nullptr || off[0] != '0') && window_ != nullptr) {
            SDL_SetWindowTitle(window_, line);
        }
        if (now - fps_log_ >= 5000) {
            std::fprintf(stderr, "FPS %s\n", line);
            if (frame_n_ != 0) {
                std::fprintf(stderr,
                             "FRAMETIMES frames=%llu gt50=%llu gt100=%llu "
                             "max_ms=%.1f\n",
                             static_cast<unsigned long long>(frame_n_),
                             static_cast<unsigned long long>(frame_gt50_),
                             static_cast<unsigned long long>(frame_gt100_),
                             frame_max_ms_);
            }
            if (snapshot_async()) {
                const double window = (now - fps_log_) / 1000.0;
                std::fprintf(
                    stderr,
                    "ASYNC-STATS cmds=%llu snapshot=%.1f MB/s guest_wait=%.0f "
                    "ms/s render_busy=%.0f ms/s misses=%llu tex_copies=%llu "
                    "tex=%.1f MB/s software_path=%d\n",
                    static_cast<unsigned long long>(async_commands_.load()),
                    async_snapshot_bytes_.exchange(0) / 1048576.0 / window,
                    async_guest_wait_us_.exchange(0) / 1000.0 / window,
                    async_render_us_.exchange(0) / 1000.0 / window,
                    static_cast<unsigned long long>(mem_.misses()),
                    static_cast<unsigned long long>(async_texture_copies_.load()),
                    async_texture_bytes_.exchange(0) / 1048576.0 / window,
                    async_software_used_.load() ? 1 : 0);
            }
            fps_log_ = now;
        }
        fps_frames_ = 0;
        fps_last_ = now;
    }
    uint64_t fps_last_{}, fps_log_{};
    uint64_t frame_prev_ns_{}, frame_n_{}, frame_gt50_{}, frame_gt100_{};
    double frame_max_ms_{};
    uint32_t fps_frames_{};
    SDL_Window* window_{};
    SDL_Renderer* renderer_{};
    SDL_AudioStream* audio_{};
    bool audio_muted_{};
    std::string audio_experiment_mode_;
    std::unique_ptr<SplashGpu> gpu_;
    std::unique_ptr<shcache::PrewarmJob> prewarm_job_;
    progress::Overlay progress_overlay_;
    SplashGpu::Texture gpu_null_texture_;
    std::map<TargetKey, SplashGpu::Texture> gpu_targets_;
    std::map<TextureKey, SplashGpu::Texture> gpu_textures_;
    std::map<TextureKey, GuestMips> guest_mips_;
    std::map<TextureKey, BcNative> bc_native_;  // cscemu NWIIU_TEX_BC_NATIVE
    uint64_t bc_native_count_{};
    std::map<TextureKey, SplashGpu::Texture> gpu_cube_textures_;
    // Content signatures of guest textures (render thread / sync mode) and
    // the guest thread's own view in async mode.
    std::map<TextureKey, TextureSignatureState> gpu_texture_sigs_;
    // csplazapre NWIIU_TEX_PRELOAD state (main thread; the pool is below).
    std::map<TextureKey, uint64_t> tex_preload_seen_;   // announced, not yet used/adopted
    std::map<TextureKey, TexPreloadAdopted> tex_preload_adopted_;  // preloaded, not yet sampled
    uint64_t tex_preload_adopted_bytes_{};              // texpre-fix: their decoded bytes
    uint64_t tex_preload_queued_raw_{};                 // texpre-fix: raw snapshots in the pool
    std::vector<uint8_t> tex_preload_verify_buf_;
    texpreload::UnlistedCache tex_preload_unlisted_;    // texpre: failed the list check lately
    std::deque<TexPreloadJob> tex_preload_ready_;
    texpreload::Stats tex_preload_stats_, tex_preload_logged_;
    std::map<TextureKey, uint32_t> movie_tex_serials_;  // last tagged serial uploaded
    std::map<TextureKey, TextureSignatureState> async_guest_sigs_;
    std::map<TextureKey, TextureSampleSignature> async_sample_sigs_;
    const AsyncCommand* current_async_{};
    // NWIIU_RT_DIRECT_SAMPLE=1: sample live render targets on the GPU
    // (gx2_rt_sample.h). Default off until validated on more scenes/titles.
    bool rt_direct_sample_{rt_direct_sample_enabled(
        NWII_CACHED_GETENV("NWIIU_RT_DIRECT_SAMPLE"))};
    // tphd-perf NWIIU_RT_SNAPSHOT_GPU=1 (default off): the cpu_snapshot of an
    // RGBA8 scale-1 target is a GPU copy (gx2_rt_sample.h rt_snapshot_gpu_exact).
    bool rt_snapshot_gpu_on_{rt_snapshot_gpu_enabled(
        NWII_CACHED_GETENV("NWIIU_RT_SNAPSHOT_GPU"))};
    uint64_t rt_snapshot_gpu_copies_{}, rt_snapshot_cpu_copies_{};
    // NWIIU_TEX_REVALIDATE=0 opts out (perf A/B).
    bool texture_revalidate_{[] {
        const char* value = NWII_CACHED_GETENV("NWIIU_TEX_REVALIDATE");
        return value == nullptr || std::string_view(value) != "0";
    }()};
    // NWIIU_SURFACE_CACHE=1 (default off): surface state machine
    // (gx2_surface_cache.h) decides which GPU surface backs a sample.
    SurfaceCache surface_cache_;
    // NWIIU_RT_FORMATS=1 (default off): real colour-target formats + MRT.
    // NWIIU_SAMPLER_STATE=1 (default off): GX2 sampler words per slot.
    bool rt_formats_on_{rt_direct_sample_enabled(
        NWII_CACHED_GETENV("NWIIU_RT_FORMATS"))};
    bool sampler_state_on_{rt_direct_sample_enabled(
        NWII_CACHED_GETENV("NWIIU_SAMPLER_STATE"))};
    // NWIIU_GPU_COPY=1: GX2CopySurface / clears of GPU-resident surfaces stay
    // on the GPU (gx2_surface_copy.h). Needs the surface cache bookkeeping,
    // which is always maintained.
    bool gpu_copy_on_{gpu_copy_enabled(NWII_CACHED_GETENV("NWIIU_GPU_COPY"))};
    // NWIIU_RT_READBACK=never|invalidate|always (default never).
    ReadbackPolicy readback_policy_{
        parse_readback_policy(NWII_CACHED_GETENV("NWIIU_RT_READBACK"))};
    bool surface_cache_on_{rt_direct_sample_enabled(
        NWII_CACHED_GETENV("NWIIU_SURFACE_CACHE"))};
    std::map<TargetKey, SplashGpu::Texture> gpu_sample_copies_;
    std::map<TargetKey, Target> targets_;
    std::map<TextureKey, SDL_Texture*> textures_;
    // csshaderlist task 4: translations are immutable once built and shared between
    // this map and the content memo (a memo hit shares, it does not deep-copy).
    using SharedTranslation = std::shared_ptr<const LatteTranslation>;
    std::map<std::tuple<uint32_t, uint32_t, uint32_t, uint64_t>, SharedTranslation>
        shader_translations_;
    uint64_t current_shader_hash_{};
    // pmrender2 B gates (default off, gate off = legacy path bit for bit).
    static bool prep_gate(const char* name) {
        const char* v = std::getenv(name);
        return v != nullptr && v[0] != '\0' && !(v[0] == '0' && v[1] == '\0');
    }
    bool shader_memo_on_{prep_gate("NWIIU_SHADER_MEMO")};
    bool vtx_range_on_{prep_gate("NWIIU_VTX_RANGE")};
    bool vtx_cache_on_{prep_gate("NWIIU_VTX_CACHE")};
    // pmspeed3: span-hash stream signatures, zero-copy, shared per swap.
    bool vtx_cache_fast_on_{prep_gate("NWIIU_VTX_CACHE_FAST")};
    // pmgmem: cache hit / miss streams reference the cache entry (no copies).
    bool vtx_view_on_{prep_gate("NWIIU_VTX_VIEW")};
    static bool tex_sig_fast_sample() {
        static const bool on = prep_gate("NWIIU_TEX_SIG_FAST");
        return on;
    }
    drawprep::ShaderMemo shader_memo_;
    drawprep::StreamCache stream_cache_;
    uint64_t prep_seen_invalidates_{};
    uint32_t prep_inv_logged_{};
    uint64_t prep_unbounded_invalidates_{};
    bool prep_stats_on_{std::getenv("NWIIU_PREP_STATS") != nullptr};
    uint64_t prep_ns_shader_{}, prep_ns_streams_{};
    std::chrono::steady_clock::time_point prep_clock() const {
        return prep_stats_on_ ? std::chrono::steady_clock::now()
                              : std::chrono::steady_clock::time_point{};
    }
    uint64_t prep_since(std::chrono::steady_clock::time_point t0) const {
        return prep_stats_on_
                   ? static_cast<uint64_t>(
                         std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::steady_clock::now() - t0)
                             .count())
                   : 0;
    }
    std::vector<uint32_t> prep_source_indices_;
    std::vector<uint32_t> prep_triangles_;
    uint64_t prep_stats_swap_{};
    uint64_t prep_verts_decoded_{}, prep_verts_legacy_{}, prep_draws_{},
        prep_fallback_draws_{};
    SharedTranslation uncached_shader_;
    // wwhd3 NWIIU_SHADER_ASYNC_DISK_HIT: in-line disk-hit loads per swap (0 = off).
    const uint32_t async_disk_hit_budget_{
        shader_async::disk_hit_budget(NWII_CACHED_GETENV("NWIIU_SHADER_ASYNC_DISK_HIT"))};
    shader_async::SwapBudget async_disk_hit_swap_;
    std::unordered_map<uint64_t, SharedTranslation> shader_content_memo_;  // pmspike
    std::mutex ready_translations_mutex_;  // pmasync worker -> render thread
    std::map<std::tuple<uint32_t, uint32_t, uint32_t, uint64_t>,
             LatteTranslation>
        ready_translations_;
    std::array<Target, 5> scan_targets_{};
    // pmload NWIIU_RES_SCALE: scene targets at N x guest size (res_scale.h).
    resscale::Config res_cfg_{resscale::config_from_env(
        [](const char* name) { return std::getenv(name); })};
    uint32_t rs(uint32_t w, uint32_t h) const {
        const uint32_t k = resscale::scale_for(res_cfg_, w, h);
        if (res_cfg_.on()) {
            static std::set<std::pair<uint32_t, uint32_t>> seen;
            if (seen.insert({w, h}).second) {
                std::fprintf(stderr, "RES-SCALE target %ux%u -> x%u\n", w, h, k);
            }
        }
        return k;
    }
    // pmload NWIIU_UPSCALE=metalfx: spatial upscale of the presented TV frame.
    bool mfx_on_{metalfx::parse_enabled(std::getenv("NWIIU_UPSCALE")) &&
                 resscale::parse_scale(std::getenv("NWIIU_RES_SCALE")) == 1};
    uint32_t mfx_scale_{metalfx::parse_scale(std::getenv("NWIIU_UPSCALE_SCALE"))};
    // pm-mfx: sharpness switches (metalfx_upscale.h).
    float mfx_lod_bias_{mfx_on_ ? metalfx::parse_lod_bias(
                                      std::getenv("NWIIU_UPSCALE_LOD_BIAS"), mfx_scale_)
                                : 0.0f};
    metalfx::Options mfx_options_{
        metalfx::parse_color_mode(std::getenv("NWIIU_UPSCALE_COLOR")),
        metalfx::parse_sharpen(std::getenv("NWIIU_UPSCALE_SHARPEN")),
        metalfx::parse_zerocopy(std::getenv("NWIIU_UPSCALE_ZEROCOPY")),
        metalfx::parse_defer(std::getenv("NWIIU_UPSCALE_DEFER"))};
    bool mfx_stats_{std::getenv("NWIIU_UPSCALE_STATS") != nullptr &&
                    std::getenv("NWIIU_UPSCALE_STATS")[0] == '1'};
    metalfx::Timing mfx_sum_{};
    uint32_t mfx_frames_{};
    std::array<SDL_Texture*, metalfx::kSurfaceRing> mfx_ring_tex_{};
    int mfx_zc_slot_{-1};
    bool mfx_zc_on_{};
    // pm-mfx step 3 NWIIU_UPSCALE_GPU_INPUT=1
    bool mfx_gpu_in_gate_{std::getenv("NWIIU_UPSCALE_GPU_INPUT") != nullptr &&
                          std::string_view(std::getenv("NWIIU_UPSCALE_GPU_INPUT")) == "1"};
    bool mfx_gpu_in_tried_{};
    uint32_t mfx_gpu_in_fail_{};
    metalfx::Spatial mfx_;
    uint32_t mfx_in_w_{}, mfx_in_h_{};
    bool mfx_failed_{};
    MacMenuControls menu_controls_;
    std::optional<GamePadLayout> requested_layout_;
    std::optional<uint32_t> requested_upscale_;
    GamePadLayout shown_layout_{GamePadLayout::hidden};
    uint32_t shown_upscale_{};

    static std::filesystem::path input_config_path() {
        if (const char* custom = std::getenv("NWIIU_INPUT_CONFIG"); custom && *custom) {
            return std::filesystem::absolute(custom);
        }
        if (const char* home = std::getenv("HOME"); home && *home) {
#if defined(__APPLE__)
            return std::filesystem::path(home) / "Library/Application Support/nWiiURecomp/splash-controls.ini";
#else
            return std::filesystem::path(home) / ".config/nWiiURecomp/splash-controls.ini";
#endif
        }
        return std::filesystem::absolute("splash-controls.ini");
    }

    static void input_control(void* context, InputControlAction action, int index, const char* value,
                              InputControlsView& view) {
        auto& renderer = *static_cast<SplashRenderer*>(context);
        auto& bindings = renderer.bindings_;
        auto candidate = bindings;
        auto& controller = renderer.controller_;
        const auto devices = controller.devices();
        view.status.clear();
        bool save = false;
        switch (action) {
            case InputControlAction::source:
                if (index >= 0 && index < int(std::size(SplashInputBindings::sources))) {
                    candidate.source = static_cast<InputSource>(index);
                    save = true;
                }
                break;
            case InputControlAction::device:
                if (index == 0) {
                    candidate.device.clear();
                    save = true;
                } else if (index > 0 && size_t(index) <= devices.size()) {
                    candidate.device = devices[index - 1].key;
                    save = true;
                }
                break;
            case InputControlAction::key:
            case InputControlAction::gamepad:
            case InputControlAction::clear_key:
            case InputControlAction::clear_gamepad: {
                const bool keyboard = action == InputControlAction::key || action == InputControlAction::clear_key;
                save = candidate.rebind(size_t(index), keyboard, value ? value : "");
                if (!save) view.status = "Input could not be bound.";
                break;
            }
            case InputControlAction::reset:
                candidate.reset();
                save = true;
                break;
            case InputControlAction::reload:
                if (candidate.load(view.status)) {
                    bindings = std::move(candidate);
                    controller.select(bindings.device);
                    view.status = "Bindings reloaded.";
                }
                break;
            case InputControlAction::edit_file: {
                std::error_code ec;
                if (!std::filesystem::exists(bindings.path(), ec)) {
                    bindings.save(view.status);
                }
                break;
            }
            case InputControlAction::refresh:
                break;
        }
        if (save && candidate.save(view.status)) {
            bindings = std::move(candidate);
            controller.select(bindings.device);
            view.status = "Bindings saved.";
        }
        view.file = bindings.path().string();
        view.source = static_cast<int>(bindings.source);
        view.can_capture_gamepad = controller.gamepad() && SDL_GamepadConnected(controller.gamepad());
        view.device = 0;
        view.devices = {"First Available"};
        for (const auto& device : devices) {
            view.devices.push_back(device.name);
            if (device.key == bindings.device) view.device = int(view.devices.size() - 1);
        }
        if (!bindings.device.empty() && view.device == 0) {
            view.devices.emplace_back("Selected Controller Disconnected");
            view.device = int(view.devices.size() - 1);
        }
        view.rows.clear();
        for (size_t i = 0; i < SplashInputBindings::count; ++i) {
            view.rows.push_back({splash_actions[i].label, bindings.name(i, true), bindings.name(i, false)});
        }
    }

    static void request_menu_control(void* context, MenuControl control, int value) {
        auto& renderer = *static_cast<SplashRenderer*>(context);
        switch (control) {
            case MenuControl::gamepad:
                renderer.requested_layout_ = static_cast<GamePadLayout>(value);
                break;
            case MenuControl::upscale:
                renderer.requested_upscale_ = static_cast<uint32_t>(value);
                break;
            case MenuControl::toggle_mute:
                if (!renderer.toggle_audio_mute()) {
                    std::fprintf(stderr, "SDL audio mute: %s\n", SDL_GetError());
                }
                break;
        }
    }

    uint32_t active_upscale() const { return mfx_on_ && !mfx_failed_ ? mfx_scale_ : 1u; }

    void apply_menu_controls() {
        if (requested_layout_) {
            gamepad_display_.select_layout(*requested_layout_);
            requested_layout_.reset();
        }
        if (requested_upscale_) {
            const uint32_t scale = *requested_upscale_;
            requested_upscale_.reset();
            if (!res_cfg_.on() && scale != active_upscale()) {
                scan_async_drain();
                SDL_FlushRenderer(renderer_);
                mfx_.reset();
                release_mfx_ring();
                mfx_zc_on_ = false;
                mfx_gpu_in_tried_ = false;
                mfx_gpu_in_fail_ = 0;
                mfx_failed_ = false;
                mfx_on_ = scale > 1;
                mfx_scale_ = scale;
                mfx_lod_bias_ = metalfx::parse_lod_bias(
                    NWII_CACHED_GETENV("NWIIU_UPSCALE_LOD_BIAS"), scale);
            }
        }
        const auto layout = gamepad_display_.layout();
        const auto scale = active_upscale();
        if (layout != shown_layout_ || scale != shown_upscale_) {
            menu_controls_.update(static_cast<int>(layout), scale);
            shown_layout_ = layout;
            shown_upscale_ = scale;
        }
    }

    // Extra present factor for the TV scan frame of an unscaled (1x) target.
    uint32_t present_up(uint32_t scan_target, uint32_t target_scale) const {
        return scan_target == 1 && target_scale == 1 && mfx_on_ && !mfx_failed_
                   ? mfx_scale_
                   : 1u;
    }
    void release_mfx_ring() {
        for (auto*& t : mfx_ring_tex_) {
            SDL_DestroyTexture(t);
            t = nullptr;
        }
        mfx_zc_slot_ = -1;
        for (auto& scan : scan_targets_) {
            scan.present = nullptr;
        }
    }
    // pm-mfx zero-copy: one SDL Metal renderer texture per IOSurface ring slot.
    bool build_mfx_ring(uint32_t w, uint32_t h) {
        release_mfx_ring();
        const char* name = SDL_GetRendererName(renderer_);
        if (!mfx_.surface_mode() || name == nullptr || std::string_view(name) != "metal") {
            return false;
        }
        for (uint32_t i = 0; i < metalfx::kSurfaceRing; ++i) {
            const SDL_PropertiesID props = SDL_CreateProperties();
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER,
                                  SDL_PIXELFORMAT_ARGB8888);  // BGRA bytes
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER,
                                  SDL_TEXTUREACCESS_STATIC);
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, w);
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, h);
            SDL_SetPointerProperty(props, SDL_PROP_TEXTURE_CREATE_METAL_PIXELBUFFER_POINTER,
                                   mfx_.surface(i));
            mfx_ring_tex_[i] = SDL_CreateTextureWithProperties(renderer_, props);
            SDL_DestroyProperties(props);
            if (mfx_ring_tex_[i] == nullptr ||
                !SDL_SetTextureScaleMode(mfx_ring_tex_[i], SDL_SCALEMODE_LINEAR) ||
                !SDL_SetTextureBlendMode(mfx_ring_tex_[i], SDL_BLENDMODE_NONE)) {
                std::fprintf(stderr, "METALFX zero-copy SDL texture failed: %s\n",
                             SDL_GetError());
                release_mfx_ring();
                return false;
            }
        }
        return true;
    }
    // pixels (in_w x in_h RGBA8) -> up x larger; falls back to nearest when
    // MetalFX is unavailable so the texture size always matches. Zero-copy:
    // returns the ring texture to present (pixels keep the 1x frame);
    // otherwise nullptr and pixels hold the up x frame.
    SDL_Texture* present_upscale(uint32_t in_w, uint32_t in_h, uint32_t up,
                                 std::vector<uint8_t>& pixels) {
        if (up <= 1) {
            return nullptr;
        }
        ensure_mfx(in_w, in_h, up);
        return upscale_cpu_input(in_w, in_h, up, pixels);
    }
    // (Re)configures the scaler for in_w x in_h -> up x (once per size).
    void ensure_mfx(uint32_t in_w, uint32_t in_h, uint32_t up) {
        if (!mfx_failed_ && !mfx_gpu_in_tried_) {
            mfx_gpu_in_tried_ = true;
            // pm-mfx step 3: borrow the SDL_GPU Metal device before the first configure
            if (mfx_gpu_in_gate_ && mfx_options_.surface_out) {
                const bool ok = mfx_.use_device(gpu_->metal_device(), gpu_->metal_queue());
                std::fprintf(stderr, "METALFX gpu-input %s defer=%d\n",
                             ok ? "on (shared SDL_GPU MTLDevice, no 1x readback)"
                                : "unavailable (stock SDL / not Metal): readback path",
                             mfx_options_.defer ? 1 : 0);
            }
        }
        if (!mfx_failed_ &&
            (!mfx_.ready() || mfx_in_w_ != in_w || mfx_in_h_ != in_h)) {
            bool ok = mfx_.configure(in_w, in_h, in_w * up, in_h * up, mfx_options_);
            mfx_zc_on_ = false;
            if (ok && mfx_options_.surface_out) {
                mfx_zc_on_ = build_mfx_ring(in_w * up, in_h * up);
                if (!mfx_zc_on_) {  // gated fallback: today's copy path
                    auto copy = mfx_options_;
                    copy.surface_out = false;
                    ok = mfx_.configure(in_w, in_h, in_w * up, in_h * up, copy);
                }
                std::fprintf(stderr, "METALFX zero-copy %s\n",
                             mfx_zc_on_ ? "on (IOSurface ring, no readback/upload)"
                                        : "unavailable: copy path");
            }
            if (ok) {
                mfx_in_w_ = in_w;
                mfx_in_h_ = in_h;
                std::fprintf(stderr,
                             "METALFX spatial scaler %ux%u -> %ux%u color=%s sharpen=%.2f "
                             "lod_bias=%.2f\n",
                             in_w, in_h, in_w * up, in_h * up,
                             mfx_options_.color == metalfx::ColorMode::srgb ? "srgb"
                                                                            : "perceptual",
                             mfx_options_.sharpen, mfx_lod_bias_);
            } else {
                mfx_failed_ = true;
                std::fprintf(stderr, "METALFX unavailable: nearest upscale\n");
            }
        }
    }
    void add_mfx_stats() {
        if (!mfx_stats_) {
            return;
        }
        const auto& t = mfx_.last_timing();
        mfx_sum_.upload_ms += t.upload_ms;
        mfx_sum_.gpu_ms += t.gpu_ms;
        mfx_sum_.readback_ms += t.readback_ms;
        if (++mfx_frames_ == 300) {
            std::fprintf(stderr,
                         "METALFX-STATS frames=300 upload_ms=%.3f gpu_ms=%.3f "
                         "readback_ms=%.3f total_ms=%.3f input=%s\n",
                         mfx_sum_.upload_ms / 300, mfx_sum_.gpu_ms / 300,
                         mfx_sum_.readback_ms / 300,
                         (mfx_sum_.upload_ms + mfx_sum_.gpu_ms + mfx_sum_.readback_ms) / 300,
                         mfx_.shared_device() ? "gpu" : "cpu");
            mfx_sum_ = {};
            mfx_frames_ = 0;
        }
    }
    // pm-mfx step 3: the scaler reads the SDL_GPU target directly (see
    // metalfx::gpu_input_eligible). nullptr = not taken (caller reads back).
    SDL_Texture* present_upscale_gpu(const SplashGpu::Texture& source, uint32_t in_w,
                                     uint32_t in_h, uint32_t up, ScanTransfer xfer) {
        if (!mfx_gpu_in_gate_ || up <= 1 || mfx_failed_ ||
            (xfer != ScanTransfer::none && xfer != ScanTransfer::encode)) {
            return nullptr;
        }
        ensure_mfx(in_w, in_h, up);
        if (!metalfx::gpu_input_eligible(mfx_gpu_in_gate_, mfx_zc_on_, mfx_.shared_device(), up,
                                         true) ||
            mfx_failed_) {
            return nullptr;
        }
        scan_async_drain();  // older async frames must not land after this one
        gpu_->flush();       // the frame's draws are on the shared queue before ours
        mfx_zc_slot_ = mfx_.upscale_texture_to_surface(gpu_->metal_texture(source),
                                                       xfer == ScanTransfer::encode);
        if (mfx_zc_slot_ < 0) {
            if (mfx_gpu_in_fail_++ < 4) {
                std::fprintf(stderr, "METALFX gpu-input frame failed: readback path\n");
            }
            return nullptr;
        }
        add_mfx_stats();
        return mfx_ring_tex_[static_cast<uint32_t>(mfx_zc_slot_)];
    }
    SDL_Texture* upscale_cpu_input(uint32_t in_w, uint32_t in_h, uint32_t up,
                                   std::vector<uint8_t>& pixels) {
        std::vector<uint8_t> out;
        SDL_Texture* zc = nullptr;
        if (!mfx_failed_ && mfx_zc_on_) {
            mfx_zc_slot_ = mfx_.upscale_to_surface(pixels.data());
            zc = mfx_zc_slot_ >= 0 ? mfx_ring_tex_[static_cast<uint32_t>(mfx_zc_slot_)]
                                   : nullptr;
        }
        if (!mfx_failed_ && (zc != nullptr || (!mfx_zc_on_ && mfx_.upscale(pixels.data(), out)))) {
            if (zc == nullptr) {
                pixels = std::move(out);
            }
            add_mfx_stats();
            return zc;
        }
        mfx_failed_ = true;
        if (mfx_zc_on_) {
            release_mfx_ring();
            mfx_zc_on_ = false;
        }
        pixels = resscale::upsample_nearest(pixels.data(), in_w, in_h, 4, up);
        return nullptr;
    }
    // pmload NWIIU_LOAD_OVERLAY
    loadscreen::Detector load_det_{loadscreen::config_from_env(
        [](const char* name) { return std::getenv(name); })};
    uint32_t load_fallback_draws_{};
    bool load_tv_copied_{};
    bool load_was_shown_{};
    uint64_t load_async_skipped_base_{};
    uint64_t load_unpatched_base_{};
    // pmspeed2 NWIIU_SCAN_ASYNC: fenced scan readbacks in flight.
    struct ScanAsyncSlot {
        SplashGpu::AsyncRead read;
        HostFormat format{};
        uint32_t bytes_per_texel{};
        uint32_t up{1};  // pmload: present upscale factor
        uint32_t scan_target{};
        uint32_t width{};
        uint32_t height{};
        bool plain{};  // tphd-perf NWIIU_SCAN_ASYNC=2: RGBA8 bytes, no encode
    };
    ScanAsyncRing<3> scan_ring_;
    std::array<ScanAsyncSlot, 3> scan_slots_{};
    uint64_t scan_async_blocked_{};
    Target feedback_target_;
    std::set<std::string> dumped_;
    uint64_t swap_count_{};
    native_movie::FrameClassifier movie_cls_;
    std::vector<uint32_t> movie_sampled_;
    std::optional<uint32_t> movie_present_;
    std::shared_ptr<const native_movie::Frame> movie_last_;
    SDL_Texture* movie_texture_{};
    uint32_t movie_width_{};
    uint32_t movie_height_{};
    uint32_t movie_nv12_serial_{};
    std::vector<uint8_t> movie_rgba_;
    uint64_t movie_presents_{};
    uint64_t movie_skipped_{};
    uint64_t movie_trace_logs_{};
    uint32_t movie_idle_swaps_{};
    bool movie_tag_seen_{};
    uint32_t dbg_ub_addr_{};  // debug
    uint64_t scan_copies_{};
    uint64_t composite_logs_{};
    uint64_t probe_logs_{};
    uint64_t scan_probe_logs_{};
    uint64_t clear_logs_{};
    uint64_t quad_logs_{};
    uint64_t overlay_logs_{};
    std::map<SDL_Texture*, std::array<float, 4>> pending_clears_;
    // pmrender: NWIIU_RASTER_STATE=1 (default off) - depth + raster state.
    bool raster_on_{raster_state_enabled(NWII_CACHED_GETENV("NWIIU_RASTER_STATE"))};
    std::map<DepthMapKey, DepthEntry> depth_targets_;
    std::map<TargetKey, DepthClear> pending_depth_clears_;
    struct RasterTrace {
        uint64_t draws{}, depth{}, test{}, write{}, stencil{}, cull{},
            mask_partial{}, half_z{}, viewport{}, scissor{}, clears{};
    } rt_;
    SDL_GPUTexture* bound_depth_{};
    // pmfix: F1 NWIIU_MRT_ACTIVE (active colour set), F2 NWIIU_DEPTH_SAMPLE_FIX
    // (depth-as-texture from the current draw's attachment). Both default off.
    bool mrt_active_on_{mrt_active_enabled(NWII_CACHED_GETENV("NWIIU_MRT_ACTIVE"))};
    bool depth_fix_on_{rt_direct_sample_enabled(
        NWII_CACHED_GETENV("NWIIU_DEPTH_SAMPLE_FIX"))};
    bool rt_mip_on_{rt_mip_enabled(NWII_CACHED_GETENV("NWIIU_RT_MIP"))};
    bool tex_r16_on_{tex_r16_enabled(NWII_CACHED_GETENV("NWIIU_TEX_R16"))};
    // zgfx2: R4_G4 in the sampled (red = low nibble) order, gx2_format.h;
    // default on, NWIIU_TEX_R4G4_SWAP=0 restores the upload order.
    bool tex_r4g4_swap_{tex_r4g4_swap_enabled(NWII_CACHED_GETENV("NWIIU_TEX_R4G4_SWAP"))};
    bool vtx_int_on_{vtx_int_enabled(NWII_CACHED_GETENV("NWIIU_VTX_INT"))};
    // pm-prepdraw: NWIIU_PREP_DRAW (stage 0 implements only =profile; =1 and
    // =verify are not implemented yet and behave as off).
    prepdraw::Mode prep_draw_mode_{prepdraw::parse_mode(NWII_CACHED_GETENV("NWIIU_PREP_DRAW"))};
    prepdraw::Table<PrepRecord> prep_draw_;
    std::vector<drawprep::StreamKey> prep_keys_;
    std::unordered_map<uint64_t, uint8_t> prep_stale_counts_;
    std::unordered_set<uint64_t> prep_blacklist_;
    size_t prep_draw_bytes_{};
    size_t prep_draw_budget_{[] {
        const char* v = NWII_CACHED_GETENV("NWIIU_PREP_DRAW_MB");
        const unsigned long long mb = v != nullptr ? std::strtoull(v, nullptr, 10) : 64;
        return static_cast<size_t>(mb == 0 ? 64 : mb) << 20;
    }()};
    std::vector<uint8_t> prep_draw_index_copy_;
    bool depth_copy_on_{rt_direct_sample_enabled(
        NWII_CACHED_GETENV("NWIIU_DEPTH_COPY"))};
    bool visual_trace_on_{NWII_CACHED_GETENV("NWIIU_VISUAL_TRACE") != nullptr ||
                          NWII_CACHED_GETENV("NWIIU_TARGET_DUMP") != nullptr ||
                          NWII_CACHED_GETENV("NWIIU_TARGET_PROBE") != nullptr};
    uint32_t cur_depth_image_{};
    TargetDumpGroup dump_pending_;
    uint64_t swap_base_draw_{};  // state.draw_count at the last swap (pmfix3)
    TexSource last_sample_src_{TexSource::static_upload};
    std::vector<Gx2RtKey> sample_outputs_;
    std::map<uint64_t, uint32_t> ps_export_masks_;
    std::map<uint32_t, std::pair<uint64_t, uint64_t>> gpu_write_stamps_;
    std::map<std::pair<uint32_t, uint32_t>, SplashGpu::Texture> mrt_placeholders_;
    std::map<std::tuple<uint32_t, uint32_t, uint32_t>, SplashGpu::Texture>
        depth_only_placeholders_;  // wwhd4 NWIIU_DEPTH_ONLY_PASS
    uint64_t depth_only_passes_{};
    std::map<DepthMapKey, SplashGpu::Texture> depth_snapshots_;
    std::map<TargetKey, DepthArrayEntry> depth_arrays_;  // wwhd4 NWIIU_DEPTH_ARRAY
    uint64_t depth_array_copies_{};
    uint32_t depth_array_logs_{};
    std::set<std::tuple<uint32_t, uint32_t, uint32_t>> shader_traces_;
    // csplazapre: last member, so its workers are joined before anything a
    // decode job reads is destroyed.
    std::unique_ptr<texpreload::Pool<TexPreloadJob>> tex_preload_pool_;
};

} // namespace nwii::runtime

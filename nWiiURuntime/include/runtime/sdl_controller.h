#pragma once

#include "runtime/vpad_input.h"

#include <SDL3/SDL.h>

#include <cstdio>
#include <string>
#include <vector>

namespace nwii::runtime {

class SdlController {
public:
    SdlController() = default;
    ~SdlController() { shutdown(); }
    SdlController(const SdlController&) = delete;
    SdlController& operator=(const SdlController&) = delete;

    void initialize(const char* mappings) {
        // SDL defaults this driver to off because some bridges also expose HID.
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_WII, "1");
        if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
            std::fprintf(stderr, "CONTROLLER SDL unavailable: %s\n", SDL_GetError());
            return;
        }
        initialized_ = true;
        if (mappings && *mappings) {
            const int count = SDL_AddGamepadMappingsFromFile(mappings);
            if (count < 0) {
                std::fprintf(stderr, "CONTROLLER could not load %s: %s\n", mappings, SDL_GetError());
            } else {
                std::fprintf(stderr, "CONTROLLER loaded %d mappings from %s\n", count, mappings);
            }
        }
        open_first();
    }

    void shutdown() {
        if (!initialized_) return;
        close();
        SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
        initialized_ = false;
    }

    void handle(const SDL_Event& event) {
        if (event.type == SDL_EVENT_GAMEPAD_ADDED ||
            event.type == SDL_EVENT_GAMEPAD_REMAPPED ||
            event.type == SDL_EVENT_GAMEPAD_REMOVED) {
            choose_device();
        }
    }

    struct Device {
        SDL_JoystickID id;
        std::string key;
        std::string name;
    };

    std::vector<Device> devices() const {
        std::vector<Device> result;
        if (!initialized_) return result;
        int count = 0;
        SDL_JoystickID* ids = SDL_GetGamepads(&count);
        for (int i = 0; i < count; ++i) {
            char guid[33]{};
            SDL_GUIDToString(SDL_GetGamepadGUIDForID(ids[i]), guid, sizeof(guid));
            size_t ordinal = 1;
            const std::string prefix = std::string(guid) + ":";
            for (const auto& existing : result) {
                if (existing.key.starts_with(prefix)) ++ordinal;
            }
            const char* name = SDL_GetGamepadNameForID(ids[i]);
            result.push_back({ids[i], prefix + std::to_string(ordinal),
                              name ? name : "SDL Gamepad"});
        }
        SDL_free(ids);
        return result;
    }

    void select(std::string key) {
        requested_ = std::move(key);
        choose_device();
    }

    SDL_Gamepad* gamepad() const { return gamepad_; }
    SDL_JoystickID id() const { return id_; }

    VpadInput read() const {
        if (!gamepad_ || !SDL_GamepadConnected(gamepad_)) return {};
        using namespace vpad_button;
        static constexpr struct {
            SDL_GamepadButton sdl;
            uint32_t vpad;
        } buttons[] = {
            {SDL_GAMEPAD_BUTTON_EAST, a}, {SDL_GAMEPAD_BUTTON_SOUTH, b},
            {SDL_GAMEPAD_BUTTON_NORTH, x}, {SDL_GAMEPAD_BUTTON_WEST, y},
            {SDL_GAMEPAD_BUTTON_DPAD_UP, up}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN, down},
            {SDL_GAMEPAD_BUTTON_DPAD_LEFT, left}, {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, right},
            {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, l}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, r},
            {SDL_GAMEPAD_BUTTON_LEFT_STICK, stick_l}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK, stick_r},
            {SDL_GAMEPAD_BUTTON_START, plus}, {SDL_GAMEPAD_BUTTON_BACK, minus},
            {SDL_GAMEPAD_BUTTON_GUIDE, home},
        };
        VpadInput state;
        for (const auto& button : buttons) {
            if (SDL_GetGamepadButton(gamepad_, button.sdl)) state.buttons |= button.vpad;
        }
        if (SDL_GetGamepadAxis(gamepad_, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) >= 16384) {
            state.buttons |= zl;
        }
        if (SDL_GetGamepadAxis(gamepad_, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) >= 16384) {
            state.buttons |= zr;
        }
        state.sticks = {axis(SDL_GAMEPAD_AXIS_LEFTX), -axis(SDL_GAMEPAD_AXIS_LEFTY),
                        axis(SDL_GAMEPAD_AXIS_RIGHTX), -axis(SDL_GAMEPAD_AXIS_RIGHTY)};
        normalize_vpad_sticks(state.sticks, 0.14f);
        return state;
    }

private:
    void open(SDL_JoystickID id) {
        gamepad_ = SDL_OpenGamepad(id);
        if (!gamepad_) return;
        id_ = id;
        const char* name = SDL_GetGamepadName(gamepad_);
        std::fprintf(stderr, "CONTROLLER SDL connected: %s\n", name ? name : "Unknown");
    }

    void open_first() {
        choose_device();
    }

    void choose_device() {
        const auto available = devices();
        if (requested_.empty() && gamepad_ && SDL_GamepadConnected(gamepad_)) return;
        for (const auto& device : available) {
            if (!requested_.empty() && device.key != requested_) continue;
            if (device.id == id_ && SDL_GamepadConnected(gamepad_)) return;
            close();
            open(device.id);
            if (gamepad_) return;
        }
        close();
    }

    void close() {
        if (gamepad_) SDL_CloseGamepad(gamepad_);
        gamepad_ = nullptr;
        id_ = 0;
    }

    float axis(SDL_GamepadAxis which) const {
        const auto raw = SDL_GetGamepadAxis(gamepad_, which);
        return static_cast<float>(raw) / (raw < 0 ? 32768.0f : 32767.0f);
    }

    SDL_Gamepad* gamepad_{};
    SDL_JoystickID id_{};
    bool initialized_{};
    std::string requested_;
};

} // namespace nwii::runtime

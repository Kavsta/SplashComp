#pragma once

#include "runtime/vpad_input.h"

#include <SDL3/SDL.h>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <unistd.h>
#include <utility>

namespace nwii::runtime {

enum class InputSource { automatic, keyboard, gamepad, dsu };

struct InputAction {
    const char* name;
    const char* label;
    uint32_t mask;
    SDL_Scancode key;
    const char* gamepad;
};

inline constexpr InputAction splash_actions[] = {
    {"a", "A", vpad_button::a, SDL_SCANCODE_SPACE, "east"},
    {"b", "B", vpad_button::b, SDL_SCANCODE_RETURN, "south"},
    {"x", "X", vpad_button::x, SDL_SCANCODE_T, "north"},
    {"y", "Y", vpad_button::y, SDL_SCANCODE_Y, "west"},
    {"plus", "Plus / Pause", vpad_button::plus, SDL_SCANCODE_P, "start"},
    {"minus", "Minus", vpad_button::minus, SDL_SCANCODE_UNKNOWN, "back"},
    {"up", "D-pad Up", vpad_button::up, SDL_SCANCODE_UP, "dpup"},
    {"down", "D-pad Down", vpad_button::down, SDL_SCANCODE_DOWN, "dpdown"},
    {"left", "D-pad Left", vpad_button::left, SDL_SCANCODE_LEFT, "dpleft"},
    {"right", "D-pad Right", vpad_button::right, SDL_SCANCODE_RIGHT, "dpright"},
    {"l", "L", vpad_button::l, SDL_SCANCODE_UNKNOWN, "leftshoulder"},
    {"r", "R", vpad_button::r, SDL_SCANCODE_UNKNOWN, "rightshoulder"},
    {"zl", "ZL", vpad_button::zl, SDL_SCANCODE_UNKNOWN, "+lefttrigger"},
    {"zr", "ZR", vpad_button::zr, SDL_SCANCODE_UNKNOWN, "+righttrigger"},
    {"left_click", "Left Stick Click", vpad_button::stick_l, SDL_SCANCODE_UNKNOWN, "leftstick"},
    {"right_click", "Right Stick Click", vpad_button::stick_r, SDL_SCANCODE_UNKNOWN, "rightstick"},
    {"home", "Home", vpad_button::home, SDL_SCANCODE_UNKNOWN, "guide"},
    {"left_stick_left", "Left Stick Left", 0, SDL_SCANCODE_A, "-leftx"},
    {"left_stick_right", "Left Stick Right", 0, SDL_SCANCODE_D, "+leftx"},
    {"left_stick_down", "Left Stick Down", 0, SDL_SCANCODE_S, "+lefty"},
    {"left_stick_up", "Left Stick Up", 0, SDL_SCANCODE_W, "-lefty"},
    {"right_stick_left", "Right Stick Left", 0, SDL_SCANCODE_J, "-rightx"},
    {"right_stick_right", "Right Stick Right", 0, SDL_SCANCODE_L, "+rightx"},
    {"right_stick_down", "Right Stick Down", 0, SDL_SCANCODE_K, "+righty"},
    {"right_stick_up", "Right Stick Up", 0, SDL_SCANCODE_I, "-righty"},
};

class SplashInputBindings {
public:
    static constexpr size_t count = std::size(splash_actions);
    static constexpr size_t stick_start = count - 8;
    static constexpr std::string_view sources[] = {"automatic", "keyboard", "gamepad", "dsu"};

    explicit SplashInputBindings(std::filesystem::path path) : path_(std::move(path)) {
        reset();
    }

    void reset() {
        source = InputSource::automatic;
        device.clear();
        for (size_t i = 0; i < count; ++i) {
            keys_[i] = splash_actions[i].key;
            set(i, false, splash_actions[i].gamepad);
        }
    }

    std::string name(size_t index, bool keyboard) const {
        if (keyboard) {
            return keys_[index] == SDL_SCANCODE_UNKNOWN ? "" : SDL_GetScancodeName(keys_[index]);
        }
        const auto& binding = gamepad_[index];
        if (binding.axis != SDL_GAMEPAD_AXIS_INVALID) {
            return std::string(binding.direction < 0 ? "-" : "+") +
                   SDL_GetGamepadStringForAxis(binding.axis);
        }
        if (binding.button != SDL_GAMEPAD_BUTTON_INVALID) {
            return button_name(binding.button);
        }
        return "";
    }

    bool set(size_t index, bool keyboard, const std::string& value) {
        if (index >= count) return false;
        if (keyboard) {
            const auto key = value.empty() ? SDL_SCANCODE_UNKNOWN : SDL_GetScancodeFromName(value.c_str());
            if (!value.empty() && key == SDL_SCANCODE_UNKNOWN) return false;
            keys_[index] = key;
            return true;
        }
        GamepadBinding binding;
        if (!value.empty()) {
            if (value.front() == '+' || value.front() == '-') {
                binding.axis = SDL_GetGamepadAxisFromString(value.c_str() + 1);
                if (binding.axis == SDL_GAMEPAD_AXIS_INVALID) return false;
                binding.direction = value.front() == '-' ? -1 : 1;
            } else {
                binding.button = button_from_name(value);
                if (binding.button == SDL_GAMEPAD_BUTTON_INVALID) return false;
            }
        }
        gamepad_[index] = binding;
        return true;
    }

    bool rebind(size_t index, bool keyboard, const std::string& value) {
        if (index >= count) return false;
        const auto previous = name(index, keyboard);
        if (!set(index, keyboard, value)) return false;
        const auto next = name(index, keyboard);
        if (next.empty() || next == previous) return true;
        bool swapped = false;
        for (size_t i = 0; i < count; ++i) {
            if (i != index && name(i, keyboard) == next) {
                set(i, keyboard, swapped ? "" : previous);
                swapped = true;
            }
        }
        return true;
    }

    static const char* button_name(SDL_GamepadButton button) {
        for (const auto& face : faces_) {
            if (button == face.button) return face.name;
        }
        return SDL_GetGamepadStringForButton(button);
    }

    VpadInput keyboard_input(const bool* keys, int num_keys) const {
        return read([&](size_t i) {
            const auto key = keys_[i];
            return static_cast<float>(keys && key != SDL_SCANCODE_UNKNOWN && key < num_keys && keys[key]);
        });
    }

    VpadInput gamepad_input(SDL_Gamepad* pad) const {
        if (!pad || !SDL_GamepadConnected(pad)) return {};
        auto input = read([&](size_t i) {
            const auto& binding = gamepad_[i];
            if (binding.axis != SDL_GAMEPAD_AXIS_INVALID) {
                const int raw = SDL_GetGamepadAxis(pad, binding.axis) * binding.direction;
                return raw <= 0 ? 0.0f : std::min(1.0f, static_cast<float>(raw) / 32767.0f);
            }
            return static_cast<float>(binding.button != SDL_GAMEPAD_BUTTON_INVALID &&
                                      SDL_GetGamepadButton(pad, binding.button));
        });
        normalize_vpad_sticks(input.sticks, 0.14f);
        return input;
    }

    bool load(std::string& error) {
        std::ifstream file(path_);
        if (!file) {
            error = "Could not open the bindings file.";
            return false;
        }
        SplashInputBindings candidate(path_);
        std::string line;
        for (size_t number = 1; std::getline(file, line); ++number) {
            trim(line);
            if (line.empty() || line.front() == '#') continue;
            auto delimiter = line.find('=');
            if (delimiter != std::string::npos) {
                auto key = line.substr(0, delimiter);
                auto value = line.substr(delimiter + 1);
                trim(key);
                trim(value);
                if (candidate.parse(key, value)) continue;
            }
            error = "Invalid binding on line " + std::to_string(number) + ".";
            return false;
        }
        if (!file.eof()) {
            error = "Could not read the bindings file.";
            return false;
        }
        *this = std::move(candidate);
        return true;
    }

    bool save(std::string& error) const {
        std::error_code ec;
        std::filesystem::create_directories(path_.parent_path(), ec);
        if (ec) {
            error = "Could not create the controls folder.";
            return false;
        }
        auto pattern = path_.string() + ".XXXXXX";
        const int fd = mkstemp(pattern.data());
        if (fd < 0) {
            error = "Could not create the bindings file.";
            return false;
        }
        FILE* file = fdopen(fd, "w");
        if (!file) {
            close(fd);
            std::filesystem::remove(pattern, ec);
            error = "Could not open the bindings file for writing.";
            return false;
        }
        std::fprintf(file, "# Empty bindings are disabled. Gamepad axis names start with + or -.\n"
                           "source = %s\ndevice = %s\n\n",
                     sources[static_cast<size_t>(source)].data(), device.c_str());
        for (const bool keyboard : {true, false}) {
            for (size_t i = 0; i < count; ++i) {
                std::fprintf(file, "%s.%s = %s\n", keyboard ? "keyboard" : "gamepad",
                             splash_actions[i].name, name(i, keyboard).c_str());
            }
            std::fputc('\n', file);
        }
        const bool wrote = !std::ferror(file);
        const bool closed = std::fclose(file) == 0;
        if (wrote && closed) {
            std::filesystem::rename(pattern, path_, ec);
            if (!ec) return true;
        }
        std::filesystem::remove(pattern, ec);
        error = "Could not save the bindings file.";
        return false;
    }

    const std::filesystem::path& path() const { return path_; }
    InputSource source{};
    std::string device;

private:
    static constexpr struct {
        SDL_GamepadButton button;
        const char* name;
    } faces_[] = {
        {SDL_GAMEPAD_BUTTON_EAST, "east"}, {SDL_GAMEPAD_BUTTON_SOUTH, "south"},
        {SDL_GAMEPAD_BUTTON_NORTH, "north"}, {SDL_GAMEPAD_BUTTON_WEST, "west"},
    };

    static SDL_GamepadButton button_from_name(const std::string& value) {
        for (const auto& face : faces_) {
            if (value == face.name) return face.button;
        }
        return SDL_GetGamepadButtonFromString(value.c_str());
    }

    struct GamepadBinding {
        SDL_GamepadButton button{SDL_GAMEPAD_BUTTON_INVALID};
        SDL_GamepadAxis axis{SDL_GAMEPAD_AXIS_INVALID};
        int direction{1};
    };

    template<class Sample>
    static VpadInput read(Sample sample) {
        VpadInput result;
        for (size_t i = 0; i < stick_start; ++i) {
            if (sample(i) >= 0.5f) result.buttons |= splash_actions[i].mask;
        }
        for (size_t i = 0; i < result.sticks.size(); ++i) {
            const auto negative = stick_start + i * 2;
            result.sticks[i] = sample(negative + 1) - sample(negative);
        }
        return result;
    }

    static void trim(std::string& value) {
        const auto start = value.find_first_not_of(" \t\r");
        value = start == std::string::npos ? "" : value.substr(start, value.find_last_not_of(" \t\r") - start + 1);
    }

    bool parse(std::string_view key, const std::string& value) {
        if (key == "source") {
            for (size_t i = 0; i < std::size(sources); ++i) {
                if (value == sources[i]) {
                    source = static_cast<InputSource>(i);
                    return true;
                }
            }
            return false;
        }
        if (key == "device") {
            device = value;
            return true;
        }
        const bool keyboard = key.starts_with("keyboard.");
        if (!keyboard && !key.starts_with("gamepad.")) return false;
        key.remove_prefix(keyboard ? 9 : 8);
        for (size_t i = 0; i < count; ++i) {
            if (key == splash_actions[i].name) return set(i, keyboard, value);
        }
        return false;
    }

    std::filesystem::path path_;
    std::array<SDL_Scancode, count> keys_{};
    std::array<GamepadBinding, count> gamepad_{};
};

} // namespace nwii::runtime

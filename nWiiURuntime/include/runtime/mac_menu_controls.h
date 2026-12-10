#pragma once

#include <string>
#include <vector>

namespace nwii::runtime {

enum class MenuControl { gamepad, upscale, toggle_mute };
enum class InputControlAction {
    refresh, source, device, key, gamepad, clear_key, clear_gamepad, reset, reload, edit_file
};

struct InputControlsRow {
    std::string label;
    std::string keyboard;
    std::string gamepad;
};

struct InputControlsView {
    std::string file;
    std::string status;
    int source{};
    int device{};
    bool can_capture_gamepad{};
    std::vector<std::string> devices;
    std::vector<InputControlsRow> rows;
};

class MacMenuControls {
public:
    using Action = void (*)(void*, MenuControl, int);
    using InputAction = void (*)(void*, InputControlAction, int, const char*, InputControlsView&);

    MacMenuControls() = default;
    MacMenuControls(const MacMenuControls&) = delete;
    MacMenuControls& operator=(const MacMenuControls&) = delete;
#if defined(__APPLE__)
    ~MacMenuControls();
    void attach(void* context, Action action, int layout, int scale, bool can_upscale,
                InputAction input_action = nullptr);
    void update(int layout, int scale);
    void set_muted(bool muted);
    void capture_gamepad(const char* value);
    void input_devices_changed();
    bool wants_gamepad_capture() const;
    bool editing_input() const;
    void detach();
#else
    void attach(void*, Action, int, int, bool, InputAction = nullptr) {}
    void update(int, int) {}
    void set_muted(bool) {}
    void capture_gamepad(const char*) {}
    void input_devices_changed() {}
    bool wants_gamepad_capture() const { return false; }
    bool editing_input() const { return false; }
    void detach() {}
#endif
    bool attached() const { return controls_ != nullptr; }

private:
    void* controls_{};
};

} // namespace nwii::runtime

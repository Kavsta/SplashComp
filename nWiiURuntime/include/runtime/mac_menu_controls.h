#pragma once

namespace nwii::runtime {

enum class MenuControl { gamepad, upscale, toggle_mute };

class MacMenuControls {
public:
    using Action = void (*)(void*, MenuControl, int);

    MacMenuControls() = default;
    MacMenuControls(const MacMenuControls&) = delete;
    MacMenuControls& operator=(const MacMenuControls&) = delete;
#if defined(__APPLE__)
    ~MacMenuControls();
    void attach(void* context, Action action, int layout, int scale, bool can_upscale);
    void update(int layout, int scale);
    void set_muted(bool muted);
    void detach();
#else
    void attach(void*, Action, int, int, bool) {}
    void update(int, int) {}
    void set_muted(bool) {}
    void detach() {}
#endif
    bool attached() const { return controls_ != nullptr; }

private:
    void* controls_{};
};

} // namespace nwii::runtime

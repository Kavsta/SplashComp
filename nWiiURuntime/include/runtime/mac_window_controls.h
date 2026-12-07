#pragma once

namespace nwii::runtime {

enum class WindowControl { gamepad, upscale };

class MacWindowControls {
public:
    using Action = void (*)(void*, WindowControl, int);

    MacWindowControls() = default;
    MacWindowControls(const MacWindowControls&) = delete;
    MacWindowControls& operator=(const MacWindowControls&) = delete;
#if defined(__APPLE__)
    ~MacWindowControls();
    void attach(void* window, void* context, Action action, int layout, int scale, bool can_upscale);
    void update(int layout, int scale);
    void detach();
#else
    void attach(void*, void*, Action, int, int, bool) {}
    void update(int, int) {}
    void detach() {}
#endif
    bool attached() const { return controls_ != nullptr; }

private:
    void* controls_{};
};

} // namespace nwii::runtime

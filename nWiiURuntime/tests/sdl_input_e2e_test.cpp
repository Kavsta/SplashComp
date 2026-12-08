// pm33: end-to-end input tests for the upstream SDL input paths (cdbad00 SdlGamePadDisplay,
// 4407dbf 16:9 presentation, c659634 SdlController), synthetic events only, no device and no game:
//  1. GamePad touch: window pointer events -> SdlGamePadDisplay -> CafeRuntime touch queue ->
//     the VPADRead import, for the corner inset of a 16:9 and a letterboxed 16:10 window
//     (inside / outside / drag clamped at the edge / motion without a press / hidden layout /
//     focus loss and clear_touch_area cancelling a drag).
//  2. SdlController: an SDL virtual gamepad updated at 1 kHz (every step read back, a button and
//     a stick changed in the same step seen together), unplug -> neutral, a new pad is picked up.
// Skips (77) when SDL has no dummy video driver; the controller part is skipped when a physical
// gamepad is connected (never drive or alter a real pad).
#include "runtime/cafe_runtime.h"
#include "runtime/executor.h"
#include "runtime/sdl_controller.h"
#include "runtime/sdl_gamepad_display.h"
#include "runtime/sdl_present_geometry.h"
#include "test_support.h"

#include <SDL3/SDL.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

using namespace nwii::runtime;

namespace {
constexpr uint32_t kReturn = 0x02000000;
constexpr uint32_t kData = 0x10000000;
constexpr uint32_t kVpadRead = 0xC000102C;

struct Guest {
    ExecutionImage image;
    std::unique_ptr<CafeRuntime> cafe;
    std::unique_ptr<Executor> executor;
    Guest() {
        image.memory.map(kData, 0x200, {true, true, false});
        image.memory.map(kReturn, 4, {true, false, true}, {reinterpret_cast<const uint8_t*>("\x48\0\0\0"), 4});
        image.imports.emplace(kVpadRead, ImportTarget{"vpad", "VPADRead"});
        cafe = std::make_unique<CafeRuntime>(image);
        executor = std::make_unique<Executor>(image);
        cafe->register_imports(*executor);
    }
    struct Sample { uint16_t x, y; bool down; };
    Sample read() {
        CPUContext cpu;
        cpu.pc = kVpadRead;
        cpu.lr = kReturn;
        cpu.gpr[3] = 0;
        cpu.gpr[4] = kData;
        cpu.gpr[5] = 1;
        test::require(executor->run(cpu, 1).category == StopCategory::instruction_budget, "VPADRead runs");
        return {image.memory.read16(kData + 0x52, 0), image.memory.read16(kData + 0x54, 0),
                image.memory.read16(kData + 0x56, 0) == 1};
    }
};

SDL_Event button(SDL_Window* w, bool down, float x, float y, Uint8 which = SDL_BUTTON_LEFT) {
    SDL_Event e{};
    e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.windowID = SDL_GetWindowID(w);
    e.button.button = which;
    e.button.down = down;
    e.button.x = x;
    e.button.y = y;
    return e;
}
SDL_Event motion(SDL_Window* w, float x, float y) {
    SDL_Event e{};
    e.type = SDL_EVENT_MOUSE_MOTION;
    e.motion.windowID = SDL_GetWindowID(w);
    e.motion.x = x;
    e.motion.y = y;
    return e;
}
SDL_Event window_event(SDL_Window* w, SDL_EventType type) {
    SDL_Event e{};
    e.type = type;
    e.window.windowID = SDL_GetWindowID(w);
    return e;
}

bool near(int a, int b, int tol = 2) { return std::abs(a - b) <= tol; }

void touch_case(int win_w, int win_h) {
    SDL_Window* window = SDL_CreateWindow("pm33 touch", win_w, win_h, 0);
    if (window == nullptr) std::printf("SDL_CreateWindow: %s (driver %s)\n", SDL_GetError(), SDL_GetCurrentVideoDriver());
    test::require(window != nullptr, "dummy-driver window");
    SDL_Renderer* renderer = SDL_CreateRenderer(window, nullptr);
    test::require(renderer != nullptr, "software renderer for the dummy window");
    SDL_Texture* scan = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, 854, 480);
    test::require(scan != nullptr, "GamePad scan texture");
    int out_w = 0, out_h = 0, pt_w = 0, pt_h = 0;
    SDL_GetRenderOutputSize(renderer, &out_w, &out_h);
    SDL_GetWindowSize(window, &pt_w, &pt_h);

    Guest guest;
    SdlGamePadDisplay pad(*guest.cafe);
    pad.initialize(window, renderer, GamePadLayout::corner);
    const SDL_FRect tv = present_geometry::tv(out_w, out_h);
    test::require(pad.draw_corner(scan, 854, 480, tv, out_w, out_h), "corner inset drawn");
    const SDL_FRect inset = present_geometry::gamepad_inset(tv, 854, 480);
    // window points for a fraction (fx, fy) of the inset (drawable pixels and points share fractions)
    const auto at = [&](float fx, float fy) {
        return SDL_FPoint{(inset.x + fx * inset.w) / out_w * pt_w, (inset.y + fy * inset.h) / out_h * pt_h};
    };
    const auto raw_x = [](float fx) { return int(std::lround(fx * 4095)); };
    const auto raw_y = [](float fy) { return int(std::lround((1 - fy) * 4094 + 1)); };

    auto p = at(0.5f, 0.5f);
    auto e = button(window, true, p.x, p.y);
    test::require(pad.handle(e), "a press inside the inset is GamePad touch");
    auto s = guest.read();
    test::require(s.down && near(s.x, raw_x(0.5f)) && near(s.y, raw_y(0.5f)),
                  "inset centre -> raw (2048, 2048), touching");
    p = at(1.6f, 0.25f);  // drag leaves the inset to the right: clamped to the edge
    e = motion(window, p.x, p.y);
    test::require(pad.handle(e), "drag motion stays captured outside the inset");
    s = guest.read();
    test::require(s.down && s.x == 4095 && near(s.y, raw_y(0.25f)), "drag outside clamps x to 4095");
    e = button(window, false, p.x, p.y);
    test::require(pad.handle(e), "release ends the drag");
    s = guest.read();
    test::require(!s.down && s.x == 4095, "release at the last (clamped) position");

    e = motion(window, at(0.5f, 0.5f).x, at(0.5f, 0.5f).y);
    test::require(!pad.handle(e), "motion without a press is not touch");
    e = button(window, true, 4.0f, 4.0f);
    test::require(!pad.handle(e), "a press on the TV picture outside the inset is not touch");
    e = button(window, true, at(0.5f, 0.5f).x, at(0.5f, 0.5f).y, SDL_BUTTON_RIGHT);
    test::require(!pad.handle(e), "only the primary button touches");
    for (const auto [fx, fy] : {std::pair{0.5f, -0.05f}, std::pair{-0.05f, 0.5f}}) {
        e = button(window, true, at(fx, fy).x, at(fx, fy).y);
        test::require(!pad.handle(e), "a press just above / left of the inset is not touch");
    }
    if (tv.x > 1.0f) {  // pillarboxed: the bar right of the picture is not part of the inset
        e = button(window, true, at(1.05f, 0.5f).x, at(1.05f, 0.5f).y);
        test::require(!pad.handle(e), "the bar right of the TV picture is not touch");
    }
    if (tv.y > 1.0f) {  // letterboxed: the bar under the picture is not part of the inset
        e = button(window, true, at(0.5f, 0.5f).x, (tv.y + tv.h + 2.0f) / out_h * pt_h);
        test::require(!pad.handle(e), "the letterbox bar below the TV picture is not touch");
    }
    p = at(0.999f, 0.999f);
    e = button(window, true, p.x, p.y);
    test::require(pad.handle(e), "bottom-right corner of the inset");
    s = guest.read();
    test::require(s.down && near(s.x, 4095, 6) && near(s.y, 1, 6),
                  "inset bottom-right -> raw (4095, 1): inset sits in the TV picture's corner");
    pad.handle(window_event(window, SDL_EVENT_WINDOW_FOCUS_LOST));
    s = guest.read();
    test::require(!s.down, "focus loss during a drag releases the touch");
    e = button(window, false, p.x, p.y);
    test::require(!pad.handle(e), "a release after the cancel is not a touch event");

    e = button(window, true, at(0.25f, 0.75f).x, at(0.25f, 0.75f).y);
    test::require(pad.handle(e), "new press");
    test::require(guest.read().down, "touching");
    pad.clear_touch_area();  // a loading card replaced the picture
    test::require(!guest.read().down, "clear_touch_area cancels the drag");
    e = button(window, true, at(0.25f, 0.75f).x, at(0.25f, 0.75f).y);
    test::require(!pad.handle(e), "no touch area until the inset is drawn again");

    pad.select_layout(GamePadLayout::hidden);
    test::require(!pad.visible() && pad.layout() == GamePadLayout::hidden, "hidden layout");
    test::require(pad.draw_corner(scan, 854, 480, tv, out_w, out_h), "hidden: draw_corner is a no-op");
    e = button(window, true, at(0.5f, 0.5f).x, at(0.5f, 0.5f).y);
    test::require(!pad.handle(e), "hidden GamePad: no touch");
    pad.select_layout(GamePadLayout::corner);
    test::require(pad.draw_corner(scan, 854, 480, tv, out_w, out_h), "corner again");
    test::require(pad.handle(button(window, true, at(0.5f, 0.5f).x, at(0.5f, 0.5f).y)), "touch again");
    pad.handle(button(window, false, at(0.5f, 0.5f).x, at(0.5f, 0.5f).y));
    pad.shutdown();
    SDL_DestroyTexture(scan);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
}

SDL_JoystickID attach(const char* name) {
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.name = name;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    return SDL_AttachVirtualJoystick(&desc);
}

void controller_case() {
    SdlController controller;
    controller.initialize(nullptr);
    const auto pump = [&controller] {
        SDL_UpdateJoysticks();
        SDL_Event event;
        while (SDL_PollEvent(&event)) controller.handle(event);
    };
    const SDL_JoystickID id = attach("pm33 1 kHz pad");
    test::require(id != 0, "virtual pad attached");
    SDL_Joystick* js = SDL_OpenJoystick(id);
    test::require(js != nullptr, "virtual pad opened");
    pump();
    int seen = 0;
    for (int i = 0; i < 1000; ++i) {  // 1 kHz: one update per step, read back every step
        const Sint16 lx = Sint16((i % 64) * 512);
        const bool b = (i % 2) == 0;
        SDL_SetJoystickVirtualAxis(js, SDL_GAMEPAD_AXIS_LEFTX, lx);
        SDL_SetJoystickVirtualButton(js, SDL_GAMEPAD_BUTTON_SOUTH, b);
        pump();
        const auto st = controller.read();
        const float raw = float(lx) / 32767.0f;
        const float want = raw <= 0.14f ? 0.0f : std::min(1.0f, (raw - 0.14f) / 0.86f);
        test::require(((st.buttons & vpad_button::b) != 0) == b && std::abs(st.sticks[0] - want) < 1e-4f,
                      "every 1 kHz step: the button and the stick of that step are read together");
        seen += b;
        SDL_DelayNS(1000000);
    }
    test::require(seen == 500, "all steps read");
    SDL_CloseJoystick(js);
    test::require(SDL_DetachVirtualJoystick(id), "virtual pad detached");
    pump();
    const auto gone = controller.read();
    test::require(gone.buttons == 0 && gone.sticks == std::array<float, 4>{}, "unplug: neutral input");
    const SDL_JoystickID id2 = attach("pm33 second pad");
    SDL_Joystick* js2 = SDL_OpenJoystick(id2);
    test::require(id2 != 0 && js2 != nullptr, "second virtual pad attached");
    pump();
    SDL_SetJoystickVirtualButton(js2, SDL_GAMEPAD_BUTTON_START, true);
    pump();
    test::require(controller.read().buttons == vpad_button::plus, "a newly plugged pad is picked up (START = PLUS)");
    SDL_CloseJoystick(js2);
    SDL_DetachVirtualJoystick(id2);
    pump();
    controller.shutdown();
}
}  // namespace

int main() {
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");  // windows + software renderer, no display
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        std::printf("skip: SDL dummy video / gamepad unavailable: %s\n", SDL_GetError());
        return 77;
    }
    touch_case(1280, 720);   // 16:9: the TV picture fills the window
    touch_case(1440, 900);   // 16:10: letterboxed TV picture, inset inside the picture's corner
    touch_case(2560, 1080);  // ultrawide: pillarboxed TV picture
    int devices = 0;
    SDL_free(SDL_GetGamepads(&devices));
    if (devices != 0) {
        std::printf("touch cases ok; controller case skipped: a physical gamepad is connected\n");
        SDL_Quit();
        return 0;
    }
    controller_case();
    SDL_Quit();
    std::printf("sdl_input_e2e_test: ok\n");
    return 0;
}

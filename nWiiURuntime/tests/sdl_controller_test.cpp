#include "runtime/sdl_controller.h"
#include "test_support.h"

using namespace nwii::runtime;

int main() {
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (!SDL_Init(SDL_INIT_GAMEPAD)) return 77;
    int devices = 0;
    SDL_free(SDL_GetGamepads(&devices));
    if (devices != 0) {
        SDL_Quit();
        return 77;  // Don't select or alter a physical controller during this test.
    }

    SdlController controller;
    controller.initialize(nullptr);
    const auto pump = [&controller] {
        SDL_Event event;
        while (SDL_PollEvent(&event)) controller.handle(event);
    };

    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.name = "VPAD regression fixture";
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    test::require(id != 0, "virtual controller attached");
    SDL_Joystick* joystick = SDL_OpenJoystick(id);
    test::require(joystick != nullptr, "virtual joystick opened");
    pump();

    test::require(SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_EAST, true),
                  "virtual east button set");
    test::require(SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_LEFT_STICK, true),
                  "virtual stick click set");
    test::require(SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_LEFTY, -32768),
                  "virtual left stick tilted up");
    test::require(SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_RIGHTX, 1000),
                  "virtual right stick near center");
    test::require(SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 32767),
                  "virtual trigger pulled");
    pump();
    const auto state = controller.read();
    test::require(state.buttons == (vpad_button::a | vpad_button::stick_l | vpad_button::zr),
                  "SDL position, click and trigger reach the correct VPAD bits");
    test::require(state.sticks[1] == 1.0f && state.sticks[2] == 0.0f,
                  "SDL Y points up and the radial dead zone filters drift");

    SDL_CloseJoystick(joystick);
    test::require(SDL_DetachVirtualJoystick(id), "virtual controller detached");
    pump();
    const auto unplugged = controller.read();
    test::require(unplugged.buttons == 0 && unplugged.sticks == std::array<float, 4>{},
                  "controller unplug restores neutral input");
    controller.shutdown();
    SDL_Quit();
}

#include "runtime/sdl_present_geometry.h"
#include "test_support.h"

#include <cmath>
#include <initializer_list>

using namespace nwii::runtime::present_geometry;

static bool near(float a, float b) {
    return std::abs(a - b) < 0.01f;
}

static void require_rect(SDL_FRect actual, SDL_FRect expected, const char* message) {
    test::require(near(actual.x, expected.x) && near(actual.y, expected.y) &&
                  near(actual.w, expected.w) && near(actual.h, expected.h), message);
}

int main() {
    test::require(window_presentable(SDL_WINDOW_INPUT_FOCUS),
                  "focused window can present");
    test::require(window_presentable(SDL_WINDOW_FULLSCREEN),
                  "visible fullscreen window can present without focus");
    for (auto flag : {SDL_WINDOW_OCCLUDED, SDL_WINDOW_HIDDEN, SDL_WINDOW_MINIMIZED}) {
        test::require(!window_presentable(SDL_WINDOW_FULLSCREEN | flag),
                      "covered or hidden fullscreen window skips presentation");
        test::require(!window_presentable(flag | SDL_WINDOW_INPUT_FOCUS),
                      "focus cannot override the visibility flags");
    }
    require_rect(tv(1920, 1080), {0, 0, 1920, 1080}, "16:9 fills the drawable");
    const auto laptop = tv(1440, 900);
    require_rect(laptop, {0, 45, 1440, 810}, "16:10 adds even bars above and below");
    const auto ultrawide = tv(2560, 1080);
    require_rect(ultrawide, {320, 0, 1920, 1080}, "ultrawide adds even bars on both sides");
    require_rect(tv(0, 900), {}, "empty drawable produces an empty picture");

    for (uint32_t scale : {1u, 2u, 3u}) {
        require_rect(fit(1440, 900, 1280 * scale, 720 * scale), laptop,
                     "native and upscaled texture sizes fit the same area");
    }

    for (auto picture : {laptop, ultrawide}) {
        const auto inset = gamepad_inset(picture, 854, 480);
        test::require(near(inset.x + inset.w, picture.x + picture.w) &&
                      near(inset.y + inset.h, picture.y + picture.h) &&
                      near(inset.w * 480.0f / 854.0f, inset.h),
                      "GamePad keeps its shape inside the TV lower-right corner");
    }
    require_rect(fit(854, 640, 854, 480), {0, 80, 854, 480},
                 "separate GamePad still fits its own window");
}

// pm-mfx2: renders the compile card and the loading card with an SDL software
// renderer at 1280x720 and 2560x1440 (synthetic counters) and checks the crisp
// text path draws real antialiased glyphs. NWIIU_CARD_TEST_DUMP=<dir> also
// writes card_<w>.bmp / loading_<w>.bmp for a visual check.
#include "runtime/compile_card.h"
#include "test_support.h"

#include <SDL3/SDL.h>

#include <cstdio>
#include <cstdlib>
#include <string>

using namespace nwii::runtime;

namespace {
// distinct grey levels in the panel text area: the debug font gives ~2
// (on/off), antialiased crisp text many
int grey_levels(SDL_Surface* s) {
    bool seen[256] = {};
    int n = 0;
    SDL_Surface* c = SDL_ConvertSurface(s, SDL_PIXELFORMAT_RGBA32);
    const auto* p = static_cast<const uint8_t*>(c->pixels);
    for (int y = c->h / 3; y < 2 * c->h / 3; ++y) {
        for (int x = c->w / 4; x < 3 * c->w / 4; ++x) {
            const uint8_t* q = p + y * c->pitch + x * 4;
            if (q[0] > 120 && q[0] == q[1]) {  // near-white text pixels
                if (!seen[q[0]]) { seen[q[0]] = true; ++n; }
            }
        }
    }
    SDL_DestroySurface(c);
    return n;
}
}  // namespace

int main() {
    const char* dump = std::getenv("NWIIU_CARD_TEST_DUMP");
    for (const int W : {1280, 2560}) {
        const int H = W * 9 / 16;
        SDL_Surface* surf = SDL_CreateSurface(W, H, SDL_PIXELFORMAT_RGBA32);
        test::require(surf != nullptr, "surface");
        SDL_Renderer* r = SDL_CreateSoftwareRenderer(surf);
        test::require(r != nullptr, "software renderer");
        progress::View v;
        v.mode = progress::Mode::Card;
        v.fraction = 0.42f;
        v.done = 420;
        v.total = 1000;
        SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
        SDL_RenderClear(r);
        progress::draw_card(r, v, 1234);
        SDL_RenderPresent(r);
        const int levels = grey_levels(surf);
        std::printf("card %dx%d: %d grey levels in text\n", W, H, levels);
#if defined(__APPLE__)
        test::require(levels > 12, "crisp antialiased card text");
#endif
        if (dump != nullptr) {
            SDL_SaveBMP(surf, (std::string(dump) + "/card_" + std::to_string(W) + ".bmp").c_str());
        }
        SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
        SDL_RenderClear(r);
        progress::draw_loading(r, "LOADING", "Compiling shaders 420 / 1000", 0.42f, 1.0f, 1234);
        SDL_RenderPresent(r);
        if (dump != nullptr) {
            SDL_SaveBMP(surf, (std::string(dump) + "/loading_" + std::to_string(W) + ".bmp").c_str());
        }
        progress::detail::text_cache().clear();
        SDL_DestroyRenderer(r);
        SDL_DestroySurface(surf);
    }
    return 0;
}

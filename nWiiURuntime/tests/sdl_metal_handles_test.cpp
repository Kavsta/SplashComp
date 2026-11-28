// pm-mfx: smoke test for tools/sdl-patched (0001-gpu-metal-native-handles).
// With a stock SDL the properties are absent and the test only checks that the
// probe reports that cleanly; with the patched SDL (NWIIU_EXPECT_SDL_PATCH=1)
// the device, queue and texture-handle function must be present and the
// function must return a non-null handle for a real texture.
#include <SDL3/SDL.h>

#include <cstdio>
#include <cstdlib>

#include "test_support.h"

int main() {
    if (!SDL_Init(SDL_INIT_VIDEO)) {  // SDL_GPU needs the video subsystem
        std::printf("SDL_Init failed: %s (skipped)\n", SDL_GetError());
        return 0;
    }
    SDL_GPUDevice* dev = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_MSL, false, "metal");
    const char* expect = std::getenv("NWIIU_EXPECT_SDL_PATCH");
    const bool expect_patch = expect != nullptr && expect[0] == '1';
    if (dev == nullptr) {
        std::printf("no Metal SDL_GPU device here: %s (skipped)\n", SDL_GetError());
        test::require(!expect_patch, "NWIIU_EXPECT_SDL_PATCH=1 needs a Metal SDL_GPU device");
        SDL_Quit();
        return 0;
    }
    const SDL_PropertiesID props = SDL_GetGPUDeviceProperties(dev);
    void* mtl_dev = SDL_GetPointerProperty(props, "SDL.gpu.device.metal.device", nullptr);
    void* queue = SDL_GetPointerProperty(props, "SDL.gpu.device.metal.command_queue", nullptr);
    using HandleFn = void* (*)(SDL_GPUTexture*);
    auto* fn = reinterpret_cast<HandleFn>(
        SDL_GetPointerProperty(props, "SDL.gpu.device.metal.texture_handle_fn", nullptr));
    const bool patched = mtl_dev != nullptr && queue != nullptr && fn != nullptr;
    std::printf("SDL %d patched=%d\n", SDL_GetVersion(), patched ? 1 : 0);
    if (expect_patch) {
        test::require(patched, "patched SDL exposes device, queue and handle function");
    }
    test::require(patched || (mtl_dev == nullptr && fn == nullptr),
                  "either all handles or none (no half-patched build)");
    if (patched) {
        SDL_GPUTextureCreateInfo info{};
        info.type = SDL_GPU_TEXTURETYPE_2D;
        info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
        info.width = 64;
        info.height = 32;
        info.layer_count_or_depth = 1;
        info.num_levels = 1;
        SDL_GPUTexture* tex = SDL_CreateGPUTexture(dev, &info);
        test::require(tex != nullptr, "texture created");
        test::require(fn(tex) != nullptr, "texture handle function returns the MTLTexture");
        test::require(fn(nullptr) == nullptr, "null texture -> null handle");
        SDL_ReleaseGPUTexture(dev, tex);
    }
    SDL_DestroyGPUDevice(dev);
    SDL_Quit();
    return 0;
}

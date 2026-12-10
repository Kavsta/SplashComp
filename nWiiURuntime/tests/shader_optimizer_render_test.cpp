#include "runtime/splash_gpu.h"
#include "test_support.h"

#include <shaderc/shaderc.hpp>
#include <bit>
#include <set>

using namespace nwii::runtime;

namespace {
std::vector<uint32_t> compile(const char* text, shaderc_shader_kind kind) {
    shaderc::Compiler compiler;
    const auto result = compiler.CompileGlslToSpv(text, kind, "shader-optimizer-render-test");
    test::require(result.GetCompilationStatus() == shaderc_compilation_status_success,
                  result.GetErrorMessage());
    return {result.cbegin(), result.cend()};
}

std::vector<uint8_t> render(const LatteTranslation& shader, bool candidate) {
    SplashGpu gpu(candidate);
    auto target = gpu.create_target(32, 32);
    std::array<SplashGpu::VertexStream, 3> streams;
    for (size_t i = 0; i < streams.size(); ++i) {
        auto& s = streams[i];
        s.location = 0;
        s.format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2;
        s.pitch = 8;
        std::vector<uint8_t> bytes(64u << 10);
        const float extent = i == 1 ? 1.0f : 3.0f;
        const std::array<float, 6> vertices{-1, -1, extent, -1, -1, extent};
        std::memcpy(bytes.data(), vertices.data(), sizeof(vertices));
        if (i == 2) s.data = std::move(bytes); // mixed transient/resident bindings
        else s.view = std::make_shared<const std::vector<uint8_t>>(std::move(bytes));
    }
    constexpr std::array<uint32_t, 3> indices{0, 1, 2};
    std::vector<uint8_t> images;
    std::set<std::vector<uint8_t>> distinct;
    for (uint32_t frame = 0; frame < 12; ++frame) {
        gpu.stage_settings(false, false, frame, false);
        gpu.clear(target, {0, 0, 0, 1});
        for (uint32_t draw = 0; draw < 40; ++draw) {
            // Change geometry and uniforms with queued draws across many batches.
            if (frame == 7 && draw == 0) {
                auto changed = std::make_shared<std::vector<uint8_t>>(*streams[0].view);
                const float x = -0.5f;
                std::memcpy(changed->data(), &x, sizeof(x));
                streams[0].view = std::move(changed);
            }
            const std::array<uint32_t, 4> vu{
                std::bit_cast<uint32_t>(1.0f), std::bit_cast<uint32_t>(1.0f),
                std::bit_cast<uint32_t>(0.0f), std::bit_cast<uint32_t>(0.0f)};
            const std::array<uint32_t, 4> fu{
                std::bit_cast<uint32_t>(frame % 3 == 0 ? 1.0f : 0.25f),
                std::bit_cast<uint32_t>(frame % 3 == 1 ? 1.0f : 0.25f),
                std::bit_cast<uint32_t>(frame % 3 == 2 ? 1.0f :
                                       draw % 2 ? 0.25f : 0.75f),
                std::bit_cast<uint32_t>(1.0f)};
            gpu.draw({1, 2, 0}, shader, target,
                     std::span<const SplashGpu::VertexStream>(&streams[draw % 3], 1),
                     indices, vu, fu, {}, {});
        }
        auto pixels = gpu.download_raw(target);
        test::require(std::any_of(pixels.begin(), pixels.end(), [](auto v) {
                          return v != 0 && v != 255;
                      }), "offscreen test renders coloured pixels, not only clears");
        distinct.insert(pixels);
        images.insert(images.end(), pixels.begin(), pixels.end());
        gpu.stage_frame_end();
    }
    test::require(distinct.size() >= 4, "geometry and uniform changes alter rendered output");
    // Submit many buffers without readback waits before destruction/eviction.
    for (unsigned i = 0; i < 80; ++i) {
        gpu.stage_settings(false, false, i, false);
        gpu.clear(target, {0, 0, 0, 1});
        constexpr auto one = std::bit_cast<uint32_t>(1.0f);
        const std::array<uint32_t, 4> vu{one, one, 0, 0}, fu{0, one, 0, one};
        gpu.draw({1, 2, 0}, shader, target, std::span(streams).first(1), indices,
                 vu, fu, {}, {});
        gpu.flush();
    }
    auto final = gpu.download_raw(target);
    images.insert(images.end(), final.begin(), final.end());
    gpu.release(target);
    return images;
}
} // namespace

int main() {
    // Opt in explicitly: a green CPU-only CTest run must not imply GPU coverage.
    if (std::getenv("NWIIU_GPU_RENDER_TEST") == nullptr || !spirvopt::available()) {
        std::puts("SKIP: requires SPIRV-Tools and NWIIU_GPU_RENDER_TEST=1 for actual GPU rendering");
        return 77;
    }
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    LatteTranslation shader;
    shader.vertex_spirv = compile(R"(#version 450
layout(location=0) in vec2 position;
layout(set=1,binding=0) uniform VS { vec4 transform; } v;
void main() { gl_Position = vec4(position * v.transform.xy + v.transform.zw, 0.5, 1); }
)", shaderc_vertex_shader);
    shader.fragment_spirv = compile(R"(#version 450
layout(location=0) out vec4 color;
layout(set=3,binding=0) uniform PS { vec4 color; } p;
void main() {
    vec4 R[128];
    for (int i=0; i<128; ++i) R[i]=vec4(0.0);
    for (int i=0; i<4; ++i) R[i]=p.color*float(i+1);
    int idx=int(gl_FragCoord.x)%4;
    color=R[idx]/float(idx+1)+R[127];
}
)", shaderc_fragment_shader);
    test::require(render(shader, false) == render(shader, true),
                  "optimized shaders render byte-identical geometry and uniform changes");
    SDL_Quit();
    std::puts("PASS: optimized fragment shaders match original rendering on the GPU");
}

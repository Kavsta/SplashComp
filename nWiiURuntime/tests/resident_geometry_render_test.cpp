#include "runtime/splash_gpu.h"
#include "test_support.h"

#include <shaderc/shaderc.hpp>
#include <bit>
#include <set>

using namespace nwii::runtime;

namespace {
std::vector<uint32_t> compile(const char* text, shaderc_shader_kind kind) {
    shaderc::Compiler compiler;
    const auto result = compiler.CompileGlslToSpv(text, kind, "resident-test");
    test::require(result.GetCompilationStatus() == shaderc_compilation_status_success,
                  result.GetErrorMessage());
    return {result.cbegin(), result.cend()};
}

std::vector<uint8_t> render(const LatteTranslation& shader, bool candidate,
                            bool slab = false) {
    // pm30: NWIIU_RESIDENT_SLAB is read when the SplashGpu is created.
    setenv("NWIIU_RESIDENT_SLAB", slab ? "1" : "0", 1);
    SplashGpu gpu;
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
        gpu.stage_settings(false, false, frame, candidate);
        gpu.clear(target, {0, 0, 0, 1});
        for (uint32_t draw = 0; draw < 40; ++draw) {
            // Force multiple batches, fresh owners, updated uniforms, and a
            // cache disable while earlier draws are still recorded.
            if (frame == 5 && draw == 2) gpu.stage_settings(false, false, frame, false);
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
        gpu.stage_settings(false, false, i, candidate && (i % 7 != 0));
        gpu.clear(target, {0, 0, 0, 1});
        constexpr auto one = std::bit_cast<uint32_t>(1.0f);
        const std::array<uint32_t, 4> vu{one, one, 0, 0}, fu{0, one, 0, one};
        gpu.draw({1, 2, 0}, shader, target, std::span(streams).first(1), indices,
                 vu, fu, {}, {});
        gpu.flush();
    }
    auto final = gpu.download_raw(target);
    images.insert(images.end(), final.begin(), final.end());
    // pm30: 1300 fresh 64 KB vectors pass the cache's 64 MB bound, so entries
    // are evicted and (with slabs) their ranges are reused by later uploads
    // into buffers that earlier command buffers still read.
    for (uint32_t i = 0; i < 1300; ++i) {
        gpu.stage_settings(false, false, 1000 + i, candidate);
        if (i % 100 == 0) gpu.clear(target, {0, 0, 0, 1});
        std::vector<uint8_t> bytes(64u << 10, static_cast<uint8_t>(i));
        const float x0 = -1.0f + static_cast<float>(i % 7) * 0.25f;
        const float y1 = -0.5f + static_cast<float>(i % 5) * 0.4f;
        const std::array<float, 6> vertices{x0, -1, 1, -1, x0, y1};
        std::memcpy(bytes.data(), vertices.data(), sizeof(vertices));
        SplashGpu::VertexStream s;
        s.location = 0;
        s.format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2;
        s.pitch = 8;
        s.view = std::make_shared<const std::vector<uint8_t>>(std::move(bytes));
        constexpr auto one = std::bit_cast<uint32_t>(1.0f);
        const std::array<uint32_t, 4> vu{one, one, 0, 0};
        const std::array<uint32_t, 4> fu{
            std::bit_cast<uint32_t>(static_cast<float>(i % 11) / 10.0f),
            std::bit_cast<uint32_t>(static_cast<float>(i % 13) / 12.0f),
            std::bit_cast<uint32_t>(static_cast<float>(i % 3) / 2.0f), one};
        gpu.draw({1, 2, 0}, shader, target, std::span<const SplashGpu::VertexStream>(&s, 1),
                 indices, vu, fu, {}, {});
        if (i % 100 == 99) {
            auto pixels = gpu.download_raw(target);
            images.insert(images.end(), pixels.begin(), pixels.end());
        }
        if (i % 30 == 29) gpu.stage_frame_end();
    }
    gpu.release(target);
    return images;
}
} // namespace

int main() {
    // Opt in explicitly: a green CPU-only CTest run must not imply GPU coverage.
    if (std::getenv("NWIIU_GPU_RENDER_TEST") == nullptr) {
        std::puts("SKIP: set NWIIU_GPU_RENDER_TEST=1 for actual GPU rendering");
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
void main() { color = p.color; }
)", shaderc_fragment_shader);
    const auto transient = render(shader, false);
    test::require(transient == render(shader, true),
                  "resident and transient paths render byte-identical changed scenes");
    test::require(transient == render(shader, true, true),
                  "slab-resident (NWIIU_RESIDENT_SLAB=1) renders byte-identical scenes, "
                  "including evicted ranges reused in place");
    SDL_Quit();
    std::puts("PASS: resident geometry (dedicated and slab buffers) matches transient rendering on the GPU");
}

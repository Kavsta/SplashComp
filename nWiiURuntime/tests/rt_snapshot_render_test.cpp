// tphd-perf NWIIU_RT_SNAPSHOT_GPU (opt-in GPU test, NWIIU_GPU_RENDER_TEST=1):
// the snapshot of a sampled RGBA8 render target taken as a GPU copy holds the
// same bytes as the legacy CPU snapshot (download, wait, upload into a new
// RGBA8 texture), and the copy lands at its place in the command stream
// (after the clears recorded before it, unaffected by the ones after it).
#include "runtime/gx2_rt_sample.h"
#include "runtime/splash_gpu.h"
#include "test_support.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace nwii::runtime;

namespace {
std::vector<uint8_t> pattern(uint32_t w, uint32_t h, uint32_t seed) {
    std::vector<uint8_t> px(size_t{w} * h * 4);
    for (auto& b : px) {
        seed = seed * 1664525u + 1013904223u;
        b = static_cast<uint8_t>(seed >> 24);
    }
    return px;
}

void snapshot_paths_agree(uint32_t w, uint32_t h) {
    SplashGpu gpu;
    const auto content = pattern(w, h, w * 131u + h);
    auto target = gpu.create_target(w, h, content);
    test::require(target.format == HostFormat::rgba8 && target.scale == 1,
                  "test target is a plain RGBA8 target");
    // legacy CPU snapshot
    const auto downloaded = gpu.download(target);
    auto cpu_snapshot = gpu.create_texture(w, h, downloaded);
    // GPU copy into a snapshot shaped like the CPU one
    const RtSnapshotShape shape{true, target.width, target.height, target.scale,
                                target.levels};
    test::require(rt_snapshot_gpu_exact(true, shape, nullptr),
                  "the decision takes the GPU copy for this target");
    auto gpu_snapshot = gpu.create_texture(w, h, {});
    gpu.copy(target, gpu_snapshot, stream::CopyWhy::rt_snapshot);
    const auto a = gpu.download(cpu_snapshot);
    const auto b = gpu.download(gpu_snapshot);
    test::require(a == content, "CPU snapshot holds the target bytes");
    test::require(a == b, "GPU-copy snapshot is byte-identical to the CPU snapshot");

    // Stream order: clear, snapshot, clear again; the snapshot sees the first
    // clear only, like a download taken at that point.
    gpu.clear(target, {1.0f, 0.0f, 0.0f, 1.0f});
    gpu.copy(target, gpu_snapshot, stream::CopyWhy::rt_snapshot);
    gpu.clear(target, {0.0f, 0.0f, 1.0f, 1.0f});
    const auto after = gpu.download(gpu_snapshot);
    test::require(after.size() == size_t{w} * h * 4, "snapshot size");
    bool red = true;
    for (size_t i = 0; i < after.size(); i += 4) {
        red = red && after[i] == 255 && after[i + 1] == 0 && after[i + 2] == 0 &&
              after[i + 3] == 255;
    }
    test::require(red, "GPU snapshot holds the content at its point in the stream");
    const auto live = gpu.download(target);
    test::require(live[2] == 255 && live[0] == 0, "later clear reached the target only");
    gpu.release(cpu_snapshot);
    gpu.release(gpu_snapshot);
    gpu.release(target);
}
}  // namespace

int main() {
    if (std::getenv("NWIIU_GPU_RENDER_TEST") == nullptr) {
        std::puts("SKIP: set NWIIU_GPU_RENDER_TEST=1 for actual GPU rendering");
        return 77;
    }
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    snapshot_paths_agree(64, 32);
    snapshot_paths_agree(1920, 1080);
    snapshot_paths_agree(854, 480);
    SDL_Quit();
    std::puts("PASS: GPU-copy RT snapshots match the CPU snapshots");
    return 0;
}

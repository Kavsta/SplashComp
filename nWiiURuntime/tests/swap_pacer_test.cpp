// Synthetic tests for wall-clock vblank pacing (fake clock, no real sleeping).
#include "runtime/cafe_runtime.h"
#include "runtime/executor.h"
#include "runtime/gx2_runtime.h"
#include "runtime/swap_pacer.h"
#include "test_support.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace {
using nwii::runtime::CPUContext;
using nwii::runtime::CafeRuntime;
using nwii::runtime::ExecutionImage;
using nwii::runtime::Executor;
using nwii::runtime::SwapPacer;

constexpr int64_t kP = SwapPacer::kNtscVblankNs;

struct Fake {
    int64_t now{1000000000};
    std::vector<int64_t> slept_to;
    std::unique_ptr<SwapPacer> make(double cap = 0.0) {
        return std::make_unique<SwapPacer>(
            [this] { return now; },
            [this](int64_t t) {
                slept_to.push_back(t);
                if (t > now) now = t;
            },
            kP, cap);
    }
};

// Simulate `frames` swaps where each frame costs `work_ns` of CPU time.
std::vector<int64_t> run_frames(Fake& f, SwapPacer& p, uint32_t interval,
                                int frames, int64_t work_ns) {
    std::vector<int64_t> flips;
    for (int i = 0; i < frames; ++i) {
        f.now += work_ns;
        p.swap(interval);
        flips.push_back(f.now);
    }
    return flips;
}

double rate(const std::vector<int64_t>& flips) {
    return (flips.size() - 1) * 1e9 / (flips.back() - flips.front());
}

void test_interval_rates() {
    Fake a;
    auto p1 = a.make();
    auto f1 = run_frames(a, *p1, 1, 600, 5000000); // fast host, 5 ms frames
    test::require(rate(f1) > 59.8 && rate(f1) < 60.1, "interval 1 -> 59.94/s");
    Fake b;
    auto p2 = b.make();
    auto f2 = run_frames(b, *p2, 2, 600, 5000000);
    test::require(rate(f2) > 29.9 && rate(f2) < 30.05,
                  "interval 2 -> 29.97/s");
}

void test_fast_host_40fps_is_capped_to_30() {
    Fake a;
    auto p = a.make();
    // 25 ms frames (40 fps unpaced), interval 2: still 29.97.
    auto f = run_frames(a, *p, 2, 600, 25000000);
    test::require(rate(f) > 29.9 && rate(f) < 30.05, "40fps host -> 29.97/s");
}

void test_no_bursts_and_no_debt() {
    Fake a;
    auto p = a.make();
    std::vector<int64_t> flips;
    for (int i = 0; i < 200; ++i) {
        // Every 20th frame is a 200 ms hitch (~12 vblanks late).
        a.now += (i % 20 == 19) ? 200000000 : 10000000;
        p->swap(2);
        flips.push_back(a.now);
    }
    for (size_t i = 1; i < flips.size(); ++i) {
        test::require(flips[i] - flips[i - 1] >= 2 * kP - 1,
                      "no flip closer than interval vblanks (no burst)");
    }
    // After a hitch the very next frame is back on the 2-vblank cadence:
    // flips stay on the absolute grid.
    for (int64_t t : flips) {
        test::require((t - flips[0]) % kP == 0, "flip lands on a vblank");
    }
}

void test_wait_for_vsync_wakes_on_vblank() {
    Fake a;
    auto p = a.make();
    p->wait_vsync(); // starts the grid at t0 = 1e9; next vblank = t0 + P
    test::require(a.now == 1000000000 + kP, "first wait ends on vblank 1");
    a.now += kP / 3;
    uint64_t v = p->wait_vsync();
    test::require(v == 2 && a.now == 1000000000 + 2 * kP,
                  "mid-interval wait ends on the next vblank");
    // Already exactly on a vblank: waits a full period, never returns early.
    const int64_t before = a.now;
    p->wait_vsync();
    test::require(a.now == before + kP, "on-vblank wait takes a full period");
}

void test_counters_monotonic() {
    Fake a;
    auto p = a.make();
    uint64_t last_vb = 0, last_flips = 0;
    for (int i = 0; i < 100; ++i) {
        a.now += (i * 7919) % 40000000;
        const uint64_t vb = p->swap(1 + (i % 3));
        test::require(vb >= last_vb && p->flips() == last_flips + 1,
                      "flip vblank and flip count monotonic");
        last_vb = vb;
        last_flips = p->flips();
        if (i % 5 == 0) {
            p->wait_vsync();
            test::require(p->vblank_now() >= last_vb,
                          "vblank counter never behind last flip");
        }
    }
}

void test_interval_zero_flips_immediately() {
    Fake a;
    auto p = a.make();
    for (int i = 0; i < 10; ++i) {
        a.now += 1000000;
        p->swap(0);
    }
    test::require(a.slept_to.empty(), "interval 0 never sleeps");
}

void test_fps_cap() {
    Fake a;
    auto p = a.make(20.0); // 20 fps hard cap below interval 1 (59.94)
    auto f = run_frames(a, *p, 1, 200, 1000000);
    test::require(rate(f) > 19.5 && rate(f) < 20.2, "fps cap holds 20/s");
}

// Handler integration: GX2SwapScanBuffers / GX2WaitForVsync use the pacer and
// GX2SetSwapInterval feeds it; counters advance once per flip.
void test_gx2_handlers_use_pacer() {
    constexpr uint32_t kReturn = 0x02000000, kSwap = 0xC0006A00,
                       kInterval = 0xC0006A04, kVsync = 0xC0006A08;
    ExecutionImage image;
    constexpr std::array<uint8_t, 4> branch{0x48, 0, 0, 0};
    image.memory.map(kReturn, branch.size(), {true, false, true}, branch);
    image.imports.emplace(kSwap, nwii::runtime::ImportTarget{
                                     "gx2", "GX2SwapScanBuffers"});
    image.imports.emplace(kInterval, nwii::runtime::ImportTarget{
                                         "gx2", "GX2SetSwapInterval"});
    image.imports.emplace(kVsync, nwii::runtime::ImportTarget{
                                      "gx2", "GX2WaitForVsync"});
    CafeRuntime runtime(image);
    Executor executor(image);
    runtime.register_imports(executor);
    Fake f;
    runtime.gx2().set_swap_pacer(f.make());

    auto call = [&](uint32_t pc, uint32_t r3) {
        CPUContext cpu;
        cpu.pc = pc;
        cpu.lr = kReturn;
        cpu.gpr[3] = r3;
        executor.run(cpu, 1);
    };
    call(kInterval, 2);
    const int64_t start = f.now;
    for (int i = 0; i < 30; ++i) {
        f.now += 8000000;
        call(kSwap, 0);
    }
    const double secs = (f.now - start) / 1e9;
    test::require(runtime.gx2().state().swap_count == 30 &&
                      runtime.gx2().state().flip_count == 30,
                  "swap/flip counters advance once per swap");
    test::require(30 / secs > 29.5 && 30 / secs < 31.0,
                  "GX2SwapScanBuffers paces to 29.97/s at interval 2");
    const int64_t before = f.now;
    call(kVsync, 0);
    test::require(f.now > before && f.now <= before + kP + 1 &&
                      runtime.gx2().state().vsync_wait_count == 1,
                  "GX2WaitForVsync waits on the host vblank clock");
}
} // namespace

int main() {
    test_interval_rates();
    test_fast_host_40fps_is_capped_to_30();
    test_no_bursts_and_no_debt();
    test_wait_for_vsync_wakes_on_vblank();
    test_counters_monotonic();
    test_interval_zero_flips_immediately();
    test_fps_cap();
    test_gx2_handlers_use_pacer();
    return 0;
}

// pmcpu: incremental expanded-heap mirroring must leave guest memory
// byte-identical to the full per-word rewrite.
#include "runtime/cafe_abi.h"
#include "runtime/cafe_coreinit.h"
#include "test_support.h"

#include <cstdint>
#include <random>
#include <vector>

using namespace nwii::runtime;

namespace {
ExecutionImage make_image() {
    ExecutionImage image;
    image.stack_base = 0x4FF00000;
    image.stack_top = 0x50000000;
    return image;
}

std::vector<uint8_t> snapshot(ExecutionImage& image, uint32_t base,
                              uint32_t size) {
    std::vector<uint8_t> out(size);
    image.memory.read_bytes(base, out, 0);
    return out;
}

// Run the same pseudo-random alloc/free sequence and return the heap
// metadata bytes (heap header + every block header ever touched).
std::vector<uint8_t> run(bool incremental, uint32_t seed, bool delta = false) {
    CafeCoreinit::set_incremental_mirror(incremental);
    CafeCoreinit::set_delta_mirror(delta ? 1 : 0);
    auto image = make_image();
    CafeCoreinit coreinit(image);
    std::mt19937 rng(seed);
    std::vector<uint32_t> live;
    std::vector<uint32_t> seen;
    std::vector<uint8_t> trace;
    for (int step = 0; step < 600; ++step) {
        if (live.empty() || rng() % 3 != 0) {
            const uint32_t size = 0x10 + (rng() % 0x400);
            const int32_t align = (rng() % 2) ? 0x20 : -0x20;
            const uint32_t a =
                coreinit.allocate_expanded(abi::kMem2Heap, size, align, 0);
            if (a != 0) {
                live.push_back(a);
                seen.push_back(a);
            }
        } else {
            const size_t i = rng() % live.size();
            coreinit.free_expanded(abi::kMem2Heap, live[i], 0);
            live.erase(live.begin() + static_cast<long>(i));
        }
        if (step % 7 == 3 && !live.empty()) {
            // pmspeed3: resize (shrink / grow) exercises the other mirror paths.
            const uint32_t target = live[rng() % live.size()];
            coreinit.resize_expanded(abi::kMem2Heap, target,
                                     0x8 + (rng() % 0x500), 0);
        }
        if (step % 50 == 0) {
            // Guest scribbles over a freed address' old header region.
            if (!seen.empty()) {
                const uint32_t victim = seen[rng() % seen.size()];
                bool is_live = false;
                for (uint32_t l : live) is_live |= (l == victim);
                if (!is_live) {
                    image.memory.write32(victim - abi::kExpandedBlockSize,
                                         0xDEADBEEF, 0);
                    // victim - 0x14 may not be a block header any more; the
                    // scribble only matters if later mirrors rewrite it.
                }
            }
        }
        auto head = snapshot(image, abi::kMem2Heap, 0x80);
        trace.insert(trace.end(), head.begin(), head.end());
        for (uint32_t a : seen) {
            auto h = snapshot(image, a - abi::kExpandedBlockSize,
                              abi::kExpandedBlockSize);
            trace.insert(trace.end(), h.begin(), h.end());
        }
    }
    return trace;
}
} // namespace

int main() {
    for (uint32_t seed : {1u, 2u, 3u, 7u}) {
        const auto full = run(false, seed);
        const auto incr = run(true, seed);
        test::require(!full.empty() && full == incr,
                            "incremental heap mirror == full rewrite");
    }
    // pmspeed3: delta mirror (touched headers only) == full rewrite.
    for (uint32_t seed : {1u, 2u, 3u, 7u, 11u, 12u, 99u}) {
        const auto full = run(false, seed);
        const auto delta = run(true, seed, true);
        test::require(!full.empty() && full == delta,
                      "delta heap mirror == full rewrite");
    }
    CafeCoreinit::set_delta_mirror(-1);
    CafeCoreinit::set_incremental_mirror(true);
    return 0;
}

// tphd-perf NWIIU_APERTURE_FAST (gx2_aperture_fast.h): the plan / last-result
// de-tile gives the same linear bytes as the legacy per-pixel loop
// (gx2_runtime.cpp aperture_copy, to linear) for every tile mode, element
// size, swizzle and truncated image size, and a reused result is only served
// for byte-identical input of the same geometry. Synthetic data only.
#include "runtime/gx2_aperture_fast.h"
#include "runtime/latte_tiling.h"
#include "test_support.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace ap = nwii::runtime::aperture;
namespace latte = nwii::runtime::latte;

namespace {
// The legacy loop, verbatim semantics (aperture_copy to_linear = true).
void reference_detile(const ap::Geometry& g, const std::vector<uint8_t>& tiled,
                      std::vector<uint8_t>& linear) {
    const uint32_t bpe = g.bytes_per_element;
    for (uint32_t y = 0; y < g.height; ++y) {
        for (uint32_t x = 0; x < g.width; ++x) {
            const uint64_t t = latte::tiled_offset(x, y, g.pitch, g.mode, g.swizzle, bpe);
            const uint64_t l = (uint64_t{y} * g.pitch + x) * bpe;
            if (t + bpe > tiled.size() || l + bpe > linear.size()) continue;
            std::memcpy(linear.data() + l, tiled.data() + t, bpe);
        }
    }
}

std::vector<uint8_t> noise(size_t n, uint32_t seed) {
    std::vector<uint8_t> v(n);
    for (auto& b : v) {
        seed = seed * 1664525u + 1013904223u;
        b = static_cast<uint8_t>(seed >> 24);
    }
    return v;
}

size_t linear_size(const ap::Geometry& g) {
    const size_t raw = size_t{g.pitch} * g.height * g.bytes_per_element;
    return (raw + 0xFFFu) & ~size_t{0xFFF};
}

auto offset_fn(const ap::Geometry& g) {
    return [g](uint32_t x, uint32_t y) {
        return uint64_t{latte::tiled_offset(x, y, g.pitch, g.mode, g.swizzle, g.bytes_per_element)};
    };
}

void test_plan_matches_the_legacy_loop() {
    int cases = 0;
    for (const uint32_t mode : {1u, 2u, 4u}) {
        for (const uint32_t bpe : {1u, 2u, 4u, 8u, 16u}) {
            for (const uint32_t swizzle : {0x000u, 0x300u, 0x700u}) {
                for (const auto& [w, h, pitch] :
                     std::vector<std::array<uint32_t, 3>>{{64, 32, 64}, {40, 24, 64}, {96, 72, 128}}) {
                    for (const int truncate : {0, 1}) {
                        ap::Geometry g{0x10000000, 0, pitch, w, h, mode, swizzle, bpe};
                        // tiled image as large as the layout needs (2D tiles: 32-row groups)
                        const uint32_t rows = (h + 31u) & ~31u;
                        g.image_size = pitch * rows * bpe;
                        if (truncate) g.image_size = g.image_size * 3 / 5;  // some pixels fall outside
                        const auto tiled = noise(g.image_size, mode * 977u + bpe * 31u + swizzle + w);
                        std::vector<uint8_t> want(linear_size(g), 0), got(linear_size(g), 0);
                        reference_detile(g, tiled, want);
                        const auto plan = ap::build_plan(g, got.size(), offset_fn(g));
                        ap::detile(plan, tiled, got);
                        test::require(got == want, "plan detile == legacy loop (mode " +
                                                       std::to_string(mode) + " bpe " +
                                                       std::to_string(bpe) + ")");
                        ++cases;
                    }
                }
            }
        }
    }
    test::require(cases == 3 * 5 * 3 * 3 * 2, "all layouts covered");
}

void test_detiler_reuses_only_identical_input() {
    ap::Geometry g{0x20000000, 0, 128, 120, 64, 4, 0x300, 4};
    g.image_size = 128 * 64 * 4;
    ap::Detiler d;
    auto tiled = noise(g.image_size, 7);
    const auto run = [&](const ap::Geometry& geometry, const std::vector<uint8_t>& in) {
        std::vector<uint8_t> out(linear_size(geometry), 0), want(linear_size(geometry), 0);
        d.run(geometry, in, out, offset_fn(geometry));
        reference_detile(geometry, in, want);
        test::require(out == want, "detiler output == legacy loop");
    };
    run(g, tiled);
    test::require(d.stats().planned == 1 && d.stats().reused == 0 && d.stats().plans_built == 1,
                  "first call de-tiles through a new plan");
    run(g, tiled);
    test::require(d.stats().reused == 1, "unchanged input reuses the previous result");
    tiled[12345] ^= 0x40;  // one byte changed
    run(g, tiled);
    test::require(d.stats().reused == 1 && d.stats().planned == 2 && d.stats().plans_built == 1,
                  "changed input is de-tiled again with the cached plan");
    run(g, tiled);
    test::require(d.stats().reused == 2, "the new input is reused next time");
    ap::Geometry other = g;
    other.swizzle = 0x500;  // same bytes, other layout: must not reuse
    run(other, tiled);
    test::require(d.stats().reused == 2 && d.stats().plans_built == 2,
                  "same bytes under another geometry are de-tiled with a new plan");
    ap::Geometry moved = other;
    moved.image = 0x30000000;  // same layout at another address: same plan, no reuse
    run(moved, tiled);
    test::require(d.stats().reused == 2 && d.stats().plans_built == 2,
                  "another image address shares the plan but does not reuse the result");
    // randomized sequence: mostly unchanged frames, sometimes a few bytes
    uint32_t seed = 99;
    for (int frame = 0; frame < 200; ++frame) {
        seed = seed * 1664525u + 1013904223u;
        if ((seed >> 28) == 0) tiled[(seed >> 8) % tiled.size()] ^= static_cast<uint8_t>(seed);
        run(moved, tiled);
    }
    test::require(d.stats().reused > 150, "steady frames are served from the last result");
    const uint64_t built = d.stats().plans_built;
    d.forget();
    run(moved, tiled);
    test::require(d.stats().plans_built == built, "forget keeps the plans");
}

// Two surfaces peeked in turn (double-buffered depth copies, one swizzle
// each), each changing now and then: both results and both plans stay cached.
void test_detiler_alternating_surfaces() {
    ap::Geometry a{0x40000000, 0, 64, 64, 32, 4, 0x300, 4};
    a.image_size = 64 * 32 * 4;
    ap::Geometry b = a;
    b.image = 0x40100000;
    b.swizzle = 0x700;
    ap::Detiler d;
    auto ta = noise(a.image_size, 1), tb = noise(b.image_size, 2);
    const auto run = [&](const ap::Geometry& g, const std::vector<uint8_t>& in) {
        std::vector<uint8_t> out(linear_size(g), 0), want(linear_size(g), 0);
        d.run(g, in, out, offset_fn(g));
        reference_detile(g, in, want);
        test::require(out == want, "alternating: detiler output == legacy loop");
    };
    for (int frame = 0; frame < 40; ++frame) {
        if (frame % 10 == 5) ta[frame * 7] ^= 1;
        if (frame % 13 == 7) tb[frame * 11] ^= 2;
        run(frame % 2 ? b : a, frame % 2 ? tb : ta);
    }
    test::require(d.stats().plans_built == 2, "one plan per layout");
    test::require(d.stats().reused >= 30, "alternating surfaces reuse their own results");
    // more surfaces than entries: still exact (LRU replacement)
    for (uint32_t i = 0; i < 12; ++i) {
        ap::Geometry g = a;
        g.image = 0x50000000 + i * 0x100000;
        g.swizzle = (i % 6) << 8;
        run(g, noise(g.image_size, 100 + i));
    }
}

void test_gate_parsing() {
    test::require(!ap::fast_enabled(nullptr), "unset is off");
    test::require(!ap::fast_enabled(""), "empty is off");
    test::require(!ap::fast_enabled("0"), "0 is off");
    test::require(!ap::fast_enabled("11"), "11 is off");
    test::require(ap::fast_enabled("1"), "1 is on");
}
}  // namespace

int main() {
    test_plan_matches_the_legacy_loop();
    test_detiler_reuses_only_identical_input();
    test_detiler_alternating_surfaces();
    test_gate_parsing();
    return 0;
}

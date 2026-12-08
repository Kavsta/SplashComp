#pragma once

// tphd-perf NWIIU_APERTURE_FAST=1 (default off): GX2AllocateTilingApertureEx
// de-tiles one surface level into a linear guest window on every call.
// Twilight Princess HD maps its 1920x1080 depth texture every frame (a CPU
// depth peek) and the per-pixel address arithmetic cost ~9 ms per frame on
// the render thread. Two exact shortcuts, same bytes as the per-pixel loop
// (gx2_runtime.cpp aperture_copy, to-linear direction):
//  * a de-tile plan per geometry: the tiled byte offset of every linear
//    element, computed once with the same offset function (pixels whose
//    tiled or linear element would cross the buffer end stay skipped);
//  * the last result: when the tiled input bytes of the same geometry are
//    unchanged since the previous call, the previous linear bytes are reused.
// Pure logic (no guest memory, no GPU), unit tested in aperture_fast_test.

#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <vector>

namespace nwii::runtime::aperture {

struct Geometry {
    uint32_t image{}, image_size{}, pitch{}, width{}, height{}, mode{}, swizzle{},
        bytes_per_element{};
    bool operator==(const Geometry&) const = default;
};

inline constexpr uint32_t kSkip = std::numeric_limits<uint32_t>::max();

struct Plan {
    Geometry geometry{};
    size_t linear_size{};
    std::vector<uint32_t> tiled;  // [y * width + x] = tiled byte offset or kSkip
    bool valid() const { return !tiled.empty(); }
};

// offset(x, y) -> tiled byte offset of element (x, y) (surface_pixel_offset).
template <class Offset>
Plan build_plan(const Geometry& g, size_t linear_size, Offset&& offset) {
    Plan plan;
    plan.geometry = g;
    plan.linear_size = linear_size;
    const uint32_t bpe = g.bytes_per_element;
    plan.tiled.resize(size_t{g.width} * g.height, kSkip);
    for (uint32_t y = 0; y < g.height; ++y) {
        for (uint32_t x = 0; x < g.width; ++x) {
            const uint64_t t = offset(x, y);
            const uint64_t l = (uint64_t{y} * g.pitch + x) * bpe;
            if (t + bpe > g.image_size || l + bpe > linear_size ||
                t >= kSkip) {
                continue;
            }
            plan.tiled[size_t{y} * g.width + x] = static_cast<uint32_t>(t);
        }
    }
    return plan;
}

// The to-linear copy of aperture_copy through a plan. `tiled` must be
// image_size bytes (what the caller read), `linear` linear_size bytes.
inline void detile(const Plan& plan, std::span<const uint8_t> tiled,
                   std::span<uint8_t> linear) {
    const Geometry& g = plan.geometry;
    const uint32_t bpe = g.bytes_per_element;
    const uint32_t* offsets = plan.tiled.data();
    for (uint32_t y = 0; y < g.height; ++y) {
        uint8_t* row = linear.data() + size_t{y} * g.pitch * bpe;
        const uint32_t* o = offsets + size_t{y} * g.width;
        if (bpe == 4) {
            for (uint32_t x = 0; x < g.width; ++x) {
                if (o[x] != kSkip) std::memcpy(row + size_t{x} * 4, tiled.data() + o[x], 4);
            }
        } else {
            for (uint32_t x = 0; x < g.width; ++x) {
                if (o[x] != kSkip)
                    std::memcpy(row + size_t{x} * bpe, tiled.data() + o[x], bpe);
            }
        }
    }
}

// Parses NWIIU_APERTURE_FAST: exactly "1" enables it.
constexpr bool fast_enabled(const char* value) {
    return value != nullptr && value[0] == '1' && value[1] == '\0';
}

// Plans and last results for a few surfaces, per runtime. A title can peek
// two surfaces in turn (double-buffered depth copies), so up to kEntries
// plans (keyed by layout: the tiled offsets do not depend on the image
// address) and kEntries last results (keyed by the full geometry) are kept,
// least recently used replaced.
class Detiler {
public:
    static constexpr size_t kEntries = 4;
    struct Stats {
        uint64_t calls{}, reused{}, planned{}, plans_built{};
        Geometry last{};
    };
    // Fills `linear` (already sized linear_size and zeroed by the caller, like
    // the legacy path) with the de-tiled bytes of `tiled`.
    template <class Offset>
    void run(const Geometry& g, std::span<const uint8_t> tiled,
             std::span<uint8_t> linear, Offset&& offset) {
        ++stats_.calls;
        ++clock_;
        stats_.last = g;
        Last* slot = nullptr;
        for (auto& e : last_) {
            if (e.valid && e.geometry == g) slot = &e;
        }
        if (slot != nullptr && slot->tiled.size() == tiled.size() &&
            slot->linear.size() == linear.size() &&
            std::memcmp(slot->tiled.data(), tiled.data(), tiled.size()) == 0) {
            std::memcpy(linear.data(), slot->linear.data(), linear.size());
            slot->used = clock_;
            ++stats_.reused;
            return;
        }
        const Plan& plan = plan_for(g, linear.size(), offset);
        detile(plan, tiled, linear);
        ++stats_.planned;
        if (slot == nullptr) {
            slot = &last_[0];
            for (auto& e : last_) {
                if (!e.valid) { slot = &e; break; }
                if (e.used < slot->used) slot = &e;
            }
        }
        slot->geometry = g;
        slot->tiled.assign(tiled.begin(), tiled.end());
        slot->linear.assign(linear.begin(), linear.end());
        slot->used = clock_;
        slot->valid = true;
    }
    // Drops the stored results (memory only: every call compares bytes anyway).
    void forget() {
        for (auto& e : last_) {
            e.valid = false;
            e.tiled.clear();
            e.linear.clear();
        }
    }
    const Stats& stats() const { return stats_; }

private:
    struct Last {
        Geometry geometry{};
        std::vector<uint8_t> tiled, linear;
        uint64_t used{};
        bool valid{};
    };
    struct CachedPlan {
        Plan plan;
        uint64_t used{};
    };
    static bool same_layout(const Geometry& a, const Geometry& b) {
        Geometry x = a;
        x.image = b.image;  // offsets are relative to the image
        return x == b;
    }
    template <class Offset>
    const Plan& plan_for(const Geometry& g, size_t linear_size, Offset&& offset) {
        CachedPlan* victim = &plans_[0];
        for (auto& c : plans_) {
            if (c.plan.valid() && c.plan.linear_size == linear_size &&
                same_layout(c.plan.geometry, g)) {
                c.used = clock_;
                return c.plan;
            }
            if (!c.plan.valid()) {
                if (victim->plan.valid()) victim = &c;
            } else if (victim->plan.valid() && c.used < victim->used) {
                victim = &c;
            }
        }
        victim->plan = build_plan(g, linear_size, offset);
        victim->used = clock_;
        ++stats_.plans_built;
        return victim->plan;
    }
    std::array<CachedPlan, kEntries> plans_{};
    std::array<Last, kEntries> last_{};
    uint64_t clock_{};
    Stats stats_{};
};

}  // namespace nwii::runtime::aperture

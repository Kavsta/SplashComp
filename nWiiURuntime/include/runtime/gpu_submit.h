#pragma once

#include "runtime/gpu_stream.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <span>
#include <vector>

namespace nwii::runtime {

// Draw submission batching rules (pure logic, no GPU types).
//
// Before: every draw acquired its own command buffer, created and released
// one GPU buffer plus one transfer buffer per vertex stream and the index
// buffer, opened a copy pass and a render pass, and submitted. That is
// ~0.07-0.1 ms of host work per draw (35-48 ms for ~481 draws).
// After (NWIIU_GPU_BATCH=1): draws are recorded into a staging arena and a
// record list; one flush uploads the arena once, runs one render pass per run
// of draws with the same colour target and submits one command buffer.

// NWIIU_GPU_BATCH: 0/unset = immediate, 1 = legacy-only batching (pmsubmit),
// 2 = full recorded stream with pass coalescing (gpu_stream.h).
inline int gpu_batch_mode() {
    static const int mode = [] {
        const char* v = std::getenv("NWIIU_GPU_BATCH");
        return stream::parse_batch_mode(v);
    }();
    return mode;
}

inline bool gpu_batch_enabled() { return gpu_batch_mode() != 0; }

// NWIIU_GPU_TIMING=1 prints host-side submission cost per 500 draws.
inline bool gpu_timing_enabled() {
    static const bool enabled = [] {
        const char* v = std::getenv("NWIIU_GPU_TIMING");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return enabled;
}

// Bump allocator over one contiguous byte range (the per-flush staging
// area). Offsets are stable until reset(); storage grows by the owner.
class StageArena {
public:
    static constexpr size_t kAlign = 16;

    // Reserves `size` bytes aligned to kAlign and returns their offset.
    size_t alloc(size_t size) {
        const size_t offset = (used_ + (kAlign - 1)) & ~(kAlign - 1);
        used_ = offset + size;
        return offset;
    }
    size_t used() const { return used_; }
    void reset() { used_ = 0; }

private:
    size_t used_{0};
};

// Only immutable decoded vectors may use this cache. Ownership prevents a
// recycled vector address from aliasing a previous entry before the batch flush.
class VertexStageCache {
public:
    struct Stats { uint64_t requested{}, repeated{}, saved{}, hits{}, misses{}; } stats;
    template<class Stage>
    uint32_t stage(const std::shared_ptr<const std::vector<uint8_t>>& owner,
                   bool reuse, Stage&& copy) {
        if (!owner || owner->empty()) return copy();
        stats.requested += owner->size();
        if (const auto found = entries_.find(owner.get()); found != entries_.end()) {
            ++stats.hits; stats.repeated += owner->size();
            if (reuse) { stats.saved += owner->size(); return found->second.offset; }
        } else ++stats.misses;
        const auto offset = copy();
        if (entries_.size() < 256 && !entries_.contains(owner.get()))
            entries_.emplace(owner.get(), Entry{owner, offset});
        return offset;
    }
    void clear() { entries_.clear(); }
private:
    struct Entry { std::shared_ptr<const std::vector<uint8_t>> owner; uint32_t offset; };
    std::map<const std::vector<uint8_t>*, Entry> entries_;
};

// Capacity for a persistent upload buffer that must hold `need` bytes:
// power of two, at least `minimum`.
constexpr size_t ring_capacity(size_t need, size_t minimum) {
    size_t cap = minimum == 0 ? 1 : minimum;
    while (cap < need) {
        cap <<= 1;
    }
    return cap;
}

struct BatchLimits {
    size_t max_staged_bytes{24u << 20};
    size_t max_records{2048};
};

// Flush when the pending batch got too large to keep in one upload.
constexpr bool batch_full(size_t staged_bytes, size_t records,
                          const BatchLimits& limits = {}) {
    return staged_bytes >= limits.max_staged_bytes ||
           records >= limits.max_records;
}

// Two consecutive draws share a render pass when they write the same colour
// texture (handles compared by the caller as opaque ids).
template <typename Id>
constexpr bool same_render_pass(const Id& previous_target,
                                const Id& next_target) {
    return previous_target == next_target;
}

// Sampler/pipeline bind skipping: bind only when the id differs from what the
// open pass already has (a fresh pass starts with nothing bound).
template <typename Id>
constexpr bool needs_bind(bool pass_fresh, const Id& bound, const Id& wanted) {
    return pass_fresh || !(bound == wanted);
}

}  // namespace nwii::runtime

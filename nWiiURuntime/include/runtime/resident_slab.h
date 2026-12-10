#pragma once

// pm30 NWIIU_RESIDENT_SLAB: resident vertex data (NWIIU_RESIDENT_GEOMETRY)
// sub-allocated from a few large GPU buffers ("slabs") instead of one GPU
// buffer per decoded vertex vector. Pure logic, no GPU types: slabs are
// indices, the owner (splash_gpu.h) backs each live index with one buffer.
//
// Why: SDL's Metal backend tracks every buffer a command buffer binds in a
// list it scans linearly on each changed vertex-buffer bind (SDL 3.4
// TRACK_RESOURCE). With one buffer per vector the scene pass binds thousands
// of distinct buffers, so its flush costs O(N^2) scans (b2 fountain: 179 of the
// 290 render-thread samples of the flush that runs under gpu_copy_depth).
// With slabs the list holds a handful of buffers; the GPU reads the same
// bytes at an offset (the transient path already packs all streams of a batch
// into one buffer at 16-byte offsets).
//
// Rules: offsets aligned to `align`; first fit in slab index order (low slabs
// fill first, so high slabs empty out); freed blocks merge with their
// neighbours; items larger than `max_item` and allocations that would need a
// new slab beyond `max_total` return nullopt (the caller keeps a dedicated
// buffer, the old path); a slab that becomes empty is released (its index is
// reused later) once more than `spare` empty slabs are live.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <map>
#include <optional>
#include <vector>

namespace nwii::runtime::rslab {

struct Config {
    bool on{false};
    uint32_t slab_bytes{4u << 20};
    uint32_t align{256};
    uint32_t max_item{1u << 20};
    size_t max_total{96u << 20};
    uint32_t spare{1};
};

// NWIIU_RESIDENT_SLAB: unset, empty or "0" = off; "1" = on with the defaults
// above. Anything else = off (no silent partial parse).
inline Config parse(const char* value) {
    Config c;
    c.on = value != nullptr && value[0] == '1' && value[1] == '\0';
    return c;
}

constexpr uint64_t align_up(uint64_t v, uint32_t a) {
    return a <= 1 ? v : (v + a - 1) / a * a;
}

struct Region {
    static constexpr uint32_t kNone = 0xFFFFFFFFu;
    uint32_t slab{kNone};
    uint32_t offset{};
    uint32_t bytes{};  // reserved (aligned) size
    bool valid() const { return slab != kNone; }
};

struct Stats {
    uint64_t allocs{}, frees{}, slabs_created{}, slabs_released{};
    uint64_t too_large{}, over_cap{};
};

class Allocator {
public:
    explicit Allocator(Config config = {}) : cfg_(config) {
        if (cfg_.align == 0) cfg_.align = 1;
        cfg_.slab_bytes = static_cast<uint32_t>(cfg_.slab_bytes / cfg_.align * cfg_.align);
        if (cfg_.max_item > cfg_.slab_bytes) cfg_.max_item = cfg_.slab_bytes;
    }

    // Reserves `bytes` (> 0). nullopt = keep a dedicated buffer. When the
    // region lives in a slab that did not exist before, `*created` is set
    // and the caller must back `region.slab` before using it.
    std::optional<Region> alloc(size_t bytes, bool* created = nullptr) {
        if (created != nullptr) *created = false;
        const uint64_t need = align_up(bytes == 0 ? 1 : bytes, cfg_.align);
        if (bytes > cfg_.max_item || need > cfg_.slab_bytes) {
            ++stats.too_large;
            return std::nullopt;
        }
        const auto size = static_cast<uint32_t>(need);
        for (uint32_t i = 0; i < slabs_.size(); ++i) {
            auto& s = slabs_[i];
            if (!s.live || cfg_.slab_bytes - s.used < size) continue;
            if (const auto r = carve(i, size)) return r;
        }
        if (live_bytes() + cfg_.slab_bytes > cfg_.max_total) {
            ++stats.over_cap;
            return std::nullopt;
        }
        uint32_t index = 0;
        while (index < slabs_.size() && slabs_[index].live) ++index;
        if (index == slabs_.size()) slabs_.emplace_back();
        auto& s = slabs_[index];
        s.live = true;
        s.used = 0;
        s.free.clear();
        s.free.emplace(0u, cfg_.slab_bytes);
        ++stats.slabs_created;
        if (created != nullptr) *created = true;
        return carve(index, size);
    }

    // Returns a region; true = its slab is now empty and released (the caller
    // drops the slab's buffer; the index may be handed out again later).
    bool free(const Region& r) {
        if (!r.valid() || r.slab >= slabs_.size() || !slabs_[r.slab].live || r.bytes == 0) {
            return false;
        }
        auto& s = slabs_[r.slab];
        ++stats.frees;
        s.used -= r.bytes;
        auto next = s.free.lower_bound(r.offset);
        uint32_t start = r.offset, size = r.bytes;
        if (next != s.free.begin()) {
            auto prev = std::prev(next);
            if (prev->first + prev->second == start) {
                start = prev->first;
                size += prev->second;
                s.free.erase(prev);
            }
        }
        if (next != s.free.end() && start + size == next->first) {
            size += next->second;
            s.free.erase(next);
        }
        s.free.emplace(start, size);
        if (s.used != 0) return false;
        uint32_t empty = 0;
        for (const auto& o : slabs_) empty += o.live && o.used == 0;
        if (empty <= cfg_.spare) return false;
        s.live = false;
        s.free.clear();
        ++stats.slabs_released;
        return true;
    }

    const Config& config() const { return cfg_; }
    size_t live_slabs() const {
        size_t n = 0;
        for (const auto& s : slabs_) n += s.live;
        return n;
    }
    size_t live_bytes() const { return live_slabs() * size_t{cfg_.slab_bytes}; }
    size_t used_bytes() const {
        size_t n = 0;
        for (const auto& s : slabs_) n += s.live ? s.used : 0;
        return n;
    }
    size_t slot_count() const { return slabs_.size(); }
    bool live(uint32_t slab) const { return slab < slabs_.size() && slabs_[slab].live; }
    // Number of free blocks in a slab (0 for a dead index; tests / diagnostics).
    size_t free_blocks(uint32_t slab) const {
        return live(slab) ? slabs_[slab].free.size() : 0;
    }

    Stats stats;

private:
    struct Slab {
        bool live{false};
        uint32_t used{};
        std::map<uint32_t, uint32_t> free;  // offset -> size, disjoint, merged
    };

    std::optional<Region> carve(uint32_t index, uint32_t size) {
        auto& s = slabs_[index];
        for (auto it = s.free.begin(); it != s.free.end(); ++it) {
            if (it->second < size) continue;
            const uint32_t offset = it->first, rest = it->second - size;
            s.free.erase(it);
            if (rest != 0) s.free.emplace(offset + size, rest);
            s.used += size;
            ++stats.allocs;
            return Region{index, offset, size};
        }
        return std::nullopt;
    }

    Config cfg_;
    std::vector<Slab> slabs_;
};

// Bytes a GPU allocation of `bytes` really occupies when the driver rounds
// each buffer to whole pages (16 KB on Apple GPUs). Diagnostics only.
constexpr uint64_t page_rounded(uint64_t bytes, uint32_t page = 16384) {
    return align_up(bytes == 0 ? 1 : bytes, page);
}

}  // namespace nwii::runtime::rslab

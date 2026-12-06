#pragma once

// hitch2 NWIIU_DL_ARENA_FAST (default off): free-block bookkeeping of the
// display-list replay arena (pure, unit tested).
//
// The old store is a multimap capacity -> address that never merges neighbours
// when a block is returned. Once the bump cursor reaches the end of the arena
// the runtime stops the frame, copies every free block into a vector, sorts it
// by address, merges, and rebuilds the multimap (10-18 ms on the fountain route
// with ~40k lists, once per ~100 swaps, inside one GX2CallDisplayList). Here
// a returned block is merged with its neighbours at once, so the arena is
// always coalesced and nothing is left for a stop-the-frame pass. The blocks
// only decide where replay payload bytes are staged in a scratch window of
// guest memory; no guest code reads them, so placement is not guest-visible.
//
// take() = best fit: the smallest block with capacity >= required, lowest
// address among equals; the unused remainder stays free.

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace nwii::runtime::dlarena {

class FreeArena {
public:
    struct Block {
        uint32_t address{};
        uint32_t capacity{};
    };

    // Returns a block; merges with the free blocks that touch it.
    void add(uint32_t address, uint32_t capacity) {
        if (capacity == 0) return;
        auto next = by_addr_.lower_bound(address);
        if (next != by_addr_.begin()) {
            auto prev = std::prev(next);
            if (uint64_t{prev->first} + prev->second == address) {
                address = prev->first;
                capacity += prev->second;
                erase_by_cap(prev->second, prev->first);
                by_addr_.erase(prev);
            }
        }
        if (next != by_addr_.end() &&
            uint64_t{address} + capacity == next->first) {
            capacity += next->second;
            erase_by_cap(next->second, next->first);
            next = by_addr_.erase(next);
        }
        [[maybe_unused]] const auto in_addr = by_addr_.emplace_hint(next, address, capacity);
        assert(in_addr != by_addr_.end() && in_addr->first == address && "free block already present");
        by_cap_.emplace(capacity, address);
    }

    // Many blocks at once (idle-list retirement): sorted and merged among
    // themselves first, so each run costs one add().
    void add_bulk(std::vector<Block>& blocks) {
        std::sort(blocks.begin(), blocks.end(),
                  [](const Block& a, const Block& b) { return a.address < b.address; });
        size_t i = 0;
        while (i < blocks.size()) {
            Block run = blocks[i++];
            while (i < blocks.size() &&
                   uint64_t{run.address} + run.capacity == blocks[i].address) {
                run.capacity += blocks[i++].capacity;
            }
            add(run.address, run.capacity);
        }
    }

    // Best fit. Returns false when no block holds `required`.
    bool take(uint32_t required, uint32_t& address) {
        const auto best = by_cap_.lower_bound({required, 0});
        if (best == by_cap_.end()) return false;
        const uint32_t capacity = best->first;
        address = best->second;
        by_cap_.erase(best);
        by_addr_.erase(address);
        if (capacity > required) {
            const uint32_t rest_address = address + required;
            const uint32_t rest = capacity - required;
            by_addr_.emplace(rest_address, rest);
            by_cap_.emplace(rest, rest_address);
        }
        return true;
    }

    // A free block that ends exactly at `end` lowers the bump cursor to its
    // start (repeatedly). Returns the new end.
    uint32_t trim_tail(uint32_t end) {
        while (!by_addr_.empty()) {
            const auto last = std::prev(by_addr_.end());
            if (uint64_t{last->first} + last->second != end) break;
            end = last->first;
            erase_by_cap(last->second, last->first);
            by_addr_.erase(last);
        }
        return end;
    }

    size_t size() const { return by_addr_.size(); }
    bool empty() const { return by_addr_.empty(); }
    void clear() { by_addr_.clear(); by_cap_.clear(); }
    uint64_t bytes() const {
        uint64_t total = 0;
        for (const auto& [address, capacity] : by_addr_) total += capacity;
        return total;
    }
    uint32_t largest() const {
        return by_cap_.empty() ? 0 : std::prev(by_cap_.end())->first;
    }
    template <typename Fn>
    void for_each(Fn fn) const {
        for (const auto& [address, capacity] : by_addr_) fn(capacity, address);
    }
    // Test hook: both indexes agree and no two blocks touch.
    bool check() const {
        if (by_addr_.size() != by_cap_.size()) return false;
        uint64_t prev_end = 0;
        bool have = false;
        for (const auto& [address, capacity] : by_addr_) {
            if (capacity == 0) return false;
            if (have && prev_end >= address) return false;  // overlap or touching
            prev_end = uint64_t{address} + capacity;
            have = true;
            if (!by_cap_.contains({capacity, address})) return false;
        }
        return true;
    }

private:
    void erase_by_cap(uint32_t capacity, uint32_t address) {
        by_cap_.erase({capacity, address});
    }
    std::map<uint32_t, uint32_t> by_addr_;               // address -> capacity
    std::set<std::pair<uint32_t, uint32_t>> by_cap_;     // (capacity, address)
};

// Bound-descriptor test for a whole retirement scan: the bound pointers are
// collected once; a list block is bound when it overlaps any
// [pointer, pointer + extent). Same predicate as the per-list loops over the
// texture / colour-buffer tables, with one range check before the table.
class BoundRanges {
public:
    explicit BoundRanges(uint32_t extent) : extent_(extent) {}
    void add(uint32_t pointer) {
        if (pointer == 0) return;
        pointers_.push_back(pointer);
        lo_ = pointers_.size() == 1 ? pointer : std::min(lo_, pointer);
        hi_ = std::max<uint64_t>(hi_, uint64_t{pointer} + extent_);
    }
    bool bound(uint32_t address, uint32_t capacity) const {
        if (capacity == 0 || pointers_.empty()) return false;
        const uint64_t end = uint64_t{address} + capacity;
        if (end <= lo_ || address >= hi_) return false;
        for (const uint32_t pointer : pointers_)
            if (uint64_t{pointer} < end && uint64_t{address} < uint64_t{pointer} + extent_)
                return true;
        return false;
    }

private:
    uint32_t extent_;
    uint32_t lo_{};
    uint64_t hi_{};
    std::vector<uint32_t> pointers_;
};

}  // namespace nwii::runtime::dlarena

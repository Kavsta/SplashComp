#pragma once
// asynchronous rendering support (NWIIU_ASYNC_RENDER=1, default off).
//
// The guest thread records each GX2 render event as a self-contained command:
// a copy of Gx2State plus a snapshot of every guest page the renderer will
// read for that event (shader objects and programs, uniform blocks, vertex and
// index buffers, surface descriptors, texture images the renderer has not seen
// yet). The render thread (the SDL main thread) replays the command later and
// reads guest memory through RenderMemory, which serves snapshot pages and
// falls back to live memory only for pages the capture missed (counted and
// logged as ASYNC-MISS, so a capture gap is visible instead of silent).
// With no snapshot bound (sync mode) RenderMemory reads live memory, i.e. the
// renderer behaves exactly as before.

#include "runtime/memory.h"
#include "runtime/env_cache.h"
#include "runtime/render_thread.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <cstring>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace nwii::runtime {

struct RenderSnapshot {
    // Small descriptors otherwise copy an entire 4 KiB guest page per draw.
    // Keep the old granularity as the default until the control is validated.
    explicit RenderSnapshot(uint32_t shift = configured_shift()) : page_shift(shift) {
        if (shift != 8 && shift != 12)
            throw std::invalid_argument("unsupported render snapshot block size");
    }
    static uint32_t configured_shift() {
        static const uint32_t shift = [] {
            const char* value = NWII_CACHED_GETENV("NWIIU_SNAPSHOT_SMALL_BLOCKS");
            return value != nullptr && value[0] == '1' ? 8u : 12u;
        }();
        return shift;
    }
    std::vector<std::shared_ptr<const RenderSnapshot>> shared;
    uint32_t page_shift;
    uint32_t page_size() const { return 1u << page_shift; }
    std::vector<uint32_t> pages; // sorted capture-block numbers (copied)
    std::vector<uint8_t> bytes;  // pages.size() * page_size()
    std::vector<uint32_t> pending;
    std::vector<std::pair<uint32_t, uint32_t>> ranges; // inclusive block intervals

    void add(uint32_t address, uint64_t size) {
        if (size == 0) {
            return;
        }
        // A bogus size must not turn one draw into a 4 GiB copy.
        size = std::min<uint64_t>(size, 64ull << 20);
        const uint64_t end =
            std::min<uint64_t>(uint64_t{address} + size, 0x100000000ull);
        if (page_shift == 8) {
            // Draws collect many descriptors and bindings before finalization.
            // Allocate their small interval list once instead of growing it
            // through several allocations and copies on every draw.
            if (ranges.capacity() == 0) ranges.reserve(32);
            ranges.emplace_back(address >> page_shift,
                                static_cast<uint32_t>((end - 1) >> page_shift));
        } else {
            for (uint64_t block = address >> page_shift;
                 block <= (end - 1) >> page_shift; ++block)
                pending.push_back(static_cast<uint32_t>(block));
        }
    }

    void finalize(const GuestMemory& memory) {
        const uint32_t kPage = page_size();
        // Sort requested intervals, rather than every block in every request.
        // Shader programs, descriptors and uniforms often overlap; expanding
        // only the merged union keeps the captured blocks exactly the same.
        if (page_shift == 8) {
            std::sort(ranges.begin(), ranges.end());
            size_t merged = 0;
            for (const auto range : ranges) {
                if (merged != 0 && range.first <= ranges[merged - 1].second + 1) {
                    ranges[merged - 1].second =
                        std::max(ranges[merged - 1].second, range.second);
                } else {
                    ranges[merged++] = range;
                }
            }
            size_t blocks = 0;
            for (size_t i = 0; i < merged; ++i)
                blocks += size_t{ranges[i].second} - ranges[i].first + 1;
            pending.clear();
            pending.reserve(blocks);
            for (size_t i = 0; i < merged; ++i)
                for (uint32_t block = ranges[i].first; block <= ranges[i].second; ++block)
                    pending.push_back(block);
            ranges.clear();
            ranges.shrink_to_fit();
        } else {
            std::sort(pending.begin(), pending.end());
            pending.erase(std::unique(pending.begin(), pending.end()), pending.end());
        }
        // Compact successful captures in the request list itself. Moving that
        // list into pages avoids a second per-draw allocation and metadata copy.
        bytes.resize(pending.size() * kPage);
        size_t used = 0;
        for (size_t begin = 0; begin < pending.size();) {
            size_t end = begin + 1;
            while (end < pending.size() &&
                   pending[end] == pending[end - 1] + 1 &&
                   end - begin < (1u << 20) / kPage) {
                ++end;
            }
            // Adjacent capture blocks occupy adjacent bytes in both guest
            // memory and the snapshot. Validate/copy the run once instead of
            // repeating the guest-memory lookup for every 256-byte block.
            if (end - begin > 1) {
                try {
                    memory.read_bytes(pending[begin] << page_shift,
                        std::span<uint8_t>(bytes.data() + used * kPage,
                                           (end - begin) * kPage), 0);
                    if (used != begin)
                        std::memmove(pending.data() + used, pending.data() + begin,
                                     (end - begin) * sizeof(uint32_t));
                    used += end - begin;
                    begin = end;
                    continue;
                } catch (const GuestFault&) {
                    // A run can cross a mapping boundary. Preserve the old
                    // per-block fallback, including partially mapped blocks.
                }
            }
            for (size_t index = begin; index < end; ++index) {
                const uint32_t page = pending[index];
                try {
                    memory.read_bytes(page << page_shift,
                                      std::span<uint8_t>(bytes.data() +
                                                             used * kPage,
                                                         kPage),
                                      0);
                } catch (...) {
                    // Partly mapped page (e.g. the end of a data segment): copy
                    // the mapped 64-byte pieces; a page with none is left out and
                    // the replay reads it live (same fault as the sync path).
                    bool any = false;
                    uint8_t* base = bytes.data() + used * kPage;
                    std::fill_n(base, kPage, uint8_t{0});
                    for (uint32_t off = 0; off < kPage; off += 64) {
                        try {
                            memory.read_bytes((page << page_shift) + off,
                                              std::span<uint8_t>(base + off, 64),
                                              0);
                            any = true;
                        } catch (...) {
                        }
                    }
                    if (!any) {
                        continue;
                    }
                }
                pending[used++] = page;
            }
            begin = end;
        }
        bytes.resize(used * kPage);
        pending.resize(used);
        pages.swap(pending);
        pending.clear();
        pending.shrink_to_fit();
    }

    size_t size_bytes() const { return bytes.size(); }

    const uint8_t* flat_span(uint32_t address, uint64_t size) const {
        if (const auto* data = local_span(address, size)) return data;
        if (shared.empty()) return nullptr;
        if (size == 0 || size > 0x100000000ull - address) return nullptr;
        const auto local = std::lower_bound(pages.begin(), pages.end(), address >> page_shift);
        if (local != pages.end() && *local <= (uint64_t{address} + size - 1) >> page_shift)
            return nullptr; // mixed local/shared range must resolve block by block
        for (const auto& capture : shared)
            if (const auto* data = capture->local_span(address, size)) return data;
        return nullptr;
    }

    const uint8_t* local_span(uint32_t address, uint64_t size) const {
        if (size == 0 || size > 0x100000000ull - address) return nullptr;
        const uint32_t kPage = page_size();
        const uint32_t first_page = address >> page_shift;
        const uint32_t last_page = (uint64_t{address} + size - 1) >> page_shift;
        const auto first = std::lower_bound(pages.begin(), pages.end(), first_page);
        if (first == pages.end() || *first != first_page) return nullptr;
        const size_t index = static_cast<size_t>(first - pages.begin());
        const size_t count = size_t{last_page} - first_page + 1;
        // Sorted, unique pages with this count and these endpoints contain no
        // holes. Their copied bytes are adjacent even in sparse guest memory.
        if (count > pages.size() - index || pages[index + count - 1] != last_page)
            return nullptr;
        const size_t offset = index * kPage + (address & (kPage - 1));
        if (offset > bytes.size() || size > bytes.size() - offset) return nullptr;
        return bytes.data() + offset;
    }
};

// Diagnostic attribution of actual copied blocks, including cross-class overlap.
// Requests use the same clamp/granularity as RenderSnapshot::add. Only local
// finalized pages count as copied bytes; missing pages and shared storage do not.
struct SnapshotTraffic {
    enum Kind { descriptors, shaders, uniforms, vertices, indices, textures, samplers, kinds };
    struct Range { uint32_t first, last; Kind kind; };
    struct Totals {
        std::array<uint64_t, kinds> exclusive{}, requested{};
        uint64_t copied{}, overlap{}, unknown{};
    };
    std::vector<Range> ranges;
    std::array<uint64_t, kinds> requested{};
    void add(Kind kind, uint32_t address, uint64_t size, uint32_t shift) {
        size = std::min<uint64_t>(size, 64ull << 20);
        const uint64_t end = std::min<uint64_t>(uint64_t{address} + size, 1ull << 32);
        if (end <= address) return;
        requested[kind] += end - address;
        ranges.push_back({address >> shift, static_cast<uint32_t>((end - 1) >> shift), kind});
    }
    void account(const RenderSnapshot& snapshot, Totals& total) const {
        const uint64_t block = snapshot.page_size();
        for (size_t i = 0; i < kinds; ++i) total.requested[i] += requested[i];
        for (const uint32_t page : snapshot.pages) {
            uint32_t mask = 0;
            for (const auto& r : ranges)
                if (r.first <= page && page <= r.last) mask |= 1u << r.kind;
            total.copied += block;
            if (mask == 0) total.unknown += block;
            else if ((mask & (mask - 1)) != 0) total.overlap += block;
            else for (size_t i = 0; i < kinds; ++i)
                if (mask == (1u << i)) total.exclusive[i] += block;
        }
    }
};

// Guest-thread cache. Exact byte comparison detects changes at reused addresses.
// Queued commands own immutable captures independently of cache eviction.
class SharedBufferCaptures {
public:
    explicit SharedBufferCaptures(size_t entries = 128, size_t bytes = 16u << 20,
                                  size_t range = 1u << 20)
        : max_entries_(entries), max_bytes_(bytes), max_range_(range) {}
    struct Stats { uint64_t hits{}, misses{}, compared{}, copied{}, fallback{}; };
    const Stats& stats() const { return stats_; }
    bool add(const GuestMemory& memory, RenderSnapshot& output,
             uint32_t address, uint64_t size) {
        if (size == 0) return true;
        if (size > 0x100000000ull - address) { ++stats_.fallback; return false; }
        const uint64_t block = output.page_size();
        const uint64_t begin = uint64_t{address} & ~(block - 1);
        const uint64_t end = (uint64_t{address} + size + block - 1) & ~(block - 1);
        if (end > (uint64_t{1} << 32) || end <= begin || end - begin > max_range_ || end - begin > max_bytes_ || max_entries_ == 0) {
            ++stats_.fallback;
            return false;
        }
        try {
            memory.validate_range(static_cast<uint32_t>(begin), end - begin,
                                  0, MemoryAccess::read);
            const auto key = std::make_pair(static_cast<uint32_t>(begin), end - begin);
            const auto found = entries_.find(key);
            if (found != entries_.end()) {
                size_t offset = 0;
                bool equal = true;
                const auto& bytes = found->second->bytes;
                const bool visited = memory.visit_bytes(key.first, key.second, 0,
                    [&](const uint8_t* data, size_t count) {
                        if (equal) stats_.compared += count;
                        equal = equal && std::memcmp(bytes.data() + offset, data, count) == 0;
                        offset += count;
                    });
                if (visited && equal && offset == bytes.size()) {
                    ++stats_.hits;
                    output.shared.push_back(found->second);
                    return true;
                }
            }
            auto capture = std::make_shared<RenderSnapshot>(output.page_shift);
            capture->add(key.first, key.second);
            capture->finalize(memory);
            ++stats_.misses;
            stats_.copied += capture->size_bytes();
            const auto previous = entries_.find(key);
            const size_t old_bytes = previous == entries_.end() ? 0 : previous->second->size_bytes();
            if ((previous == entries_.end() && entries_.size() >= max_entries_) ||
                retained_bytes_ - old_bytes + capture->size_bytes() > max_bytes_) {
                entries_.clear();
                retained_bytes_ = 0;
            }
            const auto old = entries_.find(key);
            if (old != entries_.end()) retained_bytes_ -= old->second->size_bytes();
            retained_bytes_ += capture->size_bytes();
            entries_[key] = capture;
            output.shared.push_back(std::move(capture));
            return true;
        } catch (const GuestFault&) {
            ++stats_.fallback;
            return false;
        }
    }
private:
    size_t max_entries_, max_bytes_, max_range_;
    Stats stats_;
    std::map<std::pair<uint32_t, uint64_t>, std::shared_ptr<const RenderSnapshot>> entries_;
    size_t retained_bytes_{};
};

using SharedShaderCaptures = SharedBufferCaptures;

// Read view used by the renderer for all guest memory access.
class RenderMemory {
public:
    explicit RenderMemory(const GuestMemory& live) : live_(live) {}

    void bind(const RenderSnapshot* snapshot) {
        snapshot_ = snapshot;
        last_page_ = 0xFFFFFFFFu;
        last_data_ = nullptr;
        if (lookup_cache_enabled_) lookup_pages_.fill(0xFFFFFFFFu);
    }
    uint64_t misses() const { return misses_; }
    // csrender stage 2c (NWIIU_RENDER_THREAD_SNAP): by-value copies of the
    // current live command's draw inputs. Reads wholly inside a copied range
    // are served from it; everything else stays live. Only used without a
    // snapshot (live render-thread mode); nullptr = none.
    void overlay(const rthread::SnapView* view) {
        overlay_ = view != nullptr && !view->empty() ? view : nullptr;
    }

    // csrender stage 2d VERIFY: every read made while an overlay is set is
    // reported (bytes as returned, served by the copies or not); nullptr = off.
    void check(rthread::ReadCheck* c) { check_ = c; }

    uint8_t read8(uint32_t address, uint32_t pc) const {
        if (overlay_ != nullptr) {
            const uint8_t* p = overlay_->find(address, 1);
            if (check_ != nullptr) [[unlikely]] {
                const uint8_t v = p != nullptr ? p[0] : base_read8(address, pc);
                check_->read(address, 1, &v, p != nullptr);
                return v;
            }
            if (p != nullptr) return p[0];
        }
        return base_read8(address, pc);
    }
    uint8_t base_read8(uint32_t address, uint32_t pc) const {
        if (const uint8_t* page = lookup(address)) {
            return page[address & block_mask()];
        }
        return live_.read8(address, pc);
    }
    uint16_t read16(uint32_t address, uint32_t pc) const {
        if (overlay_ != nullptr) {
            const uint8_t* p = overlay_->find(address, 2);
            if (check_ != nullptr) [[unlikely]] {
                const uint16_t v = p != nullptr ? static_cast<uint16_t>((p[0] << 8) | p[1])
                                                : base_read16(address, pc);
                const uint8_t b[2] = {static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)};
                check_->read(address, 2, b, p != nullptr);
                return v;
            }
            if (p != nullptr) return static_cast<uint16_t>((p[0] << 8) | p[1]);
        }
        return base_read16(address, pc);
    }
    uint16_t base_read16(uint32_t address, uint32_t pc) const {
        if (snapshot_ != nullptr && (address & block_mask()) < block_mask()) {
            if (const uint8_t* page = lookup(address)) {
                const uint8_t* p = page + (address & block_mask());
                return static_cast<uint16_t>((p[0] << 8) | p[1]);
            }
        }
        if (snapshot_ != nullptr && (address & block_mask()) == block_mask()) {
            return static_cast<uint16_t>((read8(address, pc) << 8) |
                                         read8(address + 1, pc));
        }
        return live_.read16(address, pc);
    }
    uint32_t read32(uint32_t address, uint32_t pc) const {
        if (overlay_ != nullptr) {
            const uint8_t* p = overlay_->find(address, 4);
            if (check_ != nullptr) [[unlikely]] {
                const uint32_t v = p != nullptr ? (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) |
                                                      (uint32_t{p[2]} << 8) | uint32_t{p[3]}
                                                : base_read32(address, pc);
                const uint8_t b[4] = {static_cast<uint8_t>(v >> 24), static_cast<uint8_t>(v >> 16),
                                      static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)};
                check_->read(address, 4, b, p != nullptr);
                return v;
            }
            if (p != nullptr)
                return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) |
                       (uint32_t{p[2]} << 8) | uint32_t{p[3]};
        }
        return base_read32(address, pc);
    }
    uint32_t base_read32(uint32_t address, uint32_t pc) const {
        if (snapshot_ != nullptr && (address & block_mask()) <= block_mask() - 3) {
            if (const uint8_t* page = lookup(address)) {
                const uint8_t* p = page + (address & block_mask());
                return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) |
                       (uint32_t{p[2]} << 8) | uint32_t{p[3]};
            }
        }
        if (snapshot_ != nullptr && (address & block_mask()) > block_mask() - 3) {
            return (uint32_t{read8(address, pc)} << 24) |
                   (uint32_t{read8(address + 1, pc)} << 16) |
                   (uint32_t{read8(address + 2, pc)} << 8) |
                   uint32_t{read8(address + 3, pc)};
        }
        return live_.read32(address, pc);
    }
    // A captured contiguous span is immutable for this command's lifetime.
    // Signatures can hash it directly without copying the draw data again.
    const uint8_t* flat_span(uint32_t address, uint64_t size) const {
        if (overlay_ != nullptr) {
            const uint8_t* p = overlay_->find(address, size);
            if (check_ != nullptr) [[unlikely]] {
                const uint8_t* q = p != nullptr ? p : base_flat_span(address, size);
                if (q != nullptr) check_->read(address, size, q, p != nullptr);
                return q;
            }
            if (p != nullptr) return p;
        }
        return base_flat_span(address, size);
    }
    const uint8_t* base_flat_span(uint32_t address, uint64_t size) const {
        return snapshot_ == nullptr ? live_.flat_span(address, size)
                                    : snapshot_->flat_span(address, size);
    }
    template <class Fn>
    bool visit_bytes(uint32_t address, uint64_t size, uint32_t pc,
                     Fn&& fn) const {
        if (overlay_ != nullptr) {
            if (const uint8_t* p = overlay_->find(address, size)) {
                if (check_ != nullptr) [[unlikely]] check_->read(address, size, p, true);
                fn(p, static_cast<size_t>(size));
                return true;
            }
            if (check_ != nullptr && snapshot_ == nullptr) [[unlikely]] {
                uint32_t at = address;
                return live_.visit_bytes(address, size, pc,
                    [&](const uint8_t* data, size_t count) {
                        check_->read(at, count, data, false);
                        at += static_cast<uint32_t>(count);
                        fn(data, count);
                    });
            }
        }
        if (snapshot_ == nullptr) {
            return live_.visit_bytes(address, size, pc, static_cast<Fn&&>(fn));
        }
        if (const auto* data = snapshot_->flat_span(address, size)) {
            fn(data, static_cast<size_t>(size));
            return true;
        }
        return false;
    }
    uint64_t raw_load64(uint32_t address) const {
        return live_.raw_load64(address);
    }
    void validate_range(uint32_t address, uint32_t size, uint32_t pc,
                        MemoryAccess access) const {
        live_.validate_range(address, size, pc, access);
    }
    bool live_only() const { return snapshot_ == nullptr; }
    void read_bytes(uint32_t address, std::span<uint8_t> output,
                    uint32_t pc) const {
        if (overlay_ != nullptr && !output.empty()) {
            if (const uint8_t* p = overlay_->find(address, output.size())) {
                std::copy_n(p, output.size(), output.data());
                if (check_ != nullptr) [[unlikely]]
                    check_->read(address, output.size(), output.data(), true);
                return;
            }
            if (check_ != nullptr && snapshot_ == nullptr) [[unlikely]] {
                live_.read_bytes(address, output, pc);
                check_->read(address, output.size(), output.data(), false);
                return;
            }
        }
        if (snapshot_ == nullptr) {
            live_.read_bytes(address, output, pc);
            return;
        }
        // Captured adjacent blocks also occupy adjacent snapshot storage.
        // Copy a complete span once instead of looking up each block again.
        if (const uint8_t* data = snapshot_->flat_span(address, output.size())) {
            std::copy_n(data, output.size(), output.data());
            return;
        }
        size_t done = 0;
        while (done < output.size()) {
            const uint32_t at = address + static_cast<uint32_t>(done);
            const size_t chunk = std::min<size_t>(
                output.size() - done, snapshot_->page_size() - (at & block_mask()));
            if (const uint8_t* page = lookup(at)) {
                std::copy_n(page + (at & block_mask()), chunk,
                            output.data() + done);
            } else {
                live_.read_bytes(at, output.subspan(done, chunk), pc);
            }
            done += chunk;
        }
    }

private:
    uint32_t block_mask() const { return snapshot_->page_size() - 1; }
    const uint8_t* lookup(uint32_t address) const {
        if (snapshot_ == nullptr) {
            return nullptr;
        }
        const uint32_t page = address >> snapshot_->page_shift;
        if (page == last_page_) {
            return last_data_;
        }
        // Descriptor/fingerprint reads alternate between a few captured
        // blocks. Keep those immutable blocks until the next command bind.
        const size_t slot = (page ^ (page >> 4)) & (lookup_pages_.size() - 1);
        if (lookup_cache_enabled_ && lookup_pages_[slot] == page) {
            last_page_ = page;
            last_data_ = lookup_data_[slot];
            return last_data_;
        }
        const auto& pages = snapshot_->pages;
        const auto it = std::lower_bound(pages.begin(), pages.end(), page);
        if (it == pages.end() || *it != page) {
            for (const auto& capture : snapshot_->shared) {
                if (const auto* data = capture->local_span(
                        page << snapshot_->page_shift, snapshot_->page_size())) {
                    last_page_ = page;
                    last_data_ = data;
                    return data;
                }
            }
            ++misses_;
            if (logged_misses_ < missed_blocks_.size() &&
                std::find(missed_blocks_.begin(),
                          missed_blocks_.begin() + logged_misses_, page) ==
                    missed_blocks_.begin() + logged_misses_) {
                missed_blocks_[logged_misses_++] = page;
                std::fprintf(stderr, "ASYNC-MISS addr=%08X\n", address);
            }
            return nullptr;
        }
        last_page_ = page;
        last_data_ = snapshot_->bytes.data() +
                     static_cast<size_t>(it - pages.begin()) *
                         snapshot_->page_size();
        if (lookup_cache_enabled_) {
            lookup_pages_[slot] = page;
            lookup_data_[slot] = last_data_;
        }
        return last_data_;
    }

    const GuestMemory& live_;
    const RenderSnapshot* snapshot_{};
    const rthread::SnapView* overlay_{};
    rthread::ReadCheck* check_{};
    mutable uint32_t last_page_{0xFFFFFFFFu};
    mutable const uint8_t* last_data_{};
    const bool lookup_cache_enabled_{
        NWII_CACHED_GETENV("NWIIU_SNAPSHOT_LOOKUP_CACHE") != nullptr};
    mutable std::array<uint32_t, 16> lookup_pages_{};
    mutable std::array<const uint8_t*, 16> lookup_data_{};
    mutable uint64_t misses_{};
    mutable uint32_t logged_misses_{};
    mutable std::array<uint32_t, 32> missed_blocks_{};
};

} // namespace nwii::runtime

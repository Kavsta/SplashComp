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

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <span>
#include <vector>

namespace nwii::runtime {

struct RenderSnapshot {
    static constexpr uint32_t kPage = 0x1000;
    std::vector<uint32_t> pages; // sorted guest page numbers (copied)
    std::vector<uint8_t> bytes;  // pages.size() * kPage
    std::vector<uint32_t> pending;

    void add(uint32_t address, uint64_t size) {
        if (size == 0) {
            return;
        }
        // A bogus size must not turn one draw into a 4 GiB copy.
        size = std::min<uint64_t>(size, 64ull << 20);
        const uint64_t end =
            std::min<uint64_t>(uint64_t{address} + size, 0x100000000ull);
        for (uint64_t page = address >> 12; page <= (end - 1) >> 12; ++page) {
            pending.push_back(static_cast<uint32_t>(page));
        }
    }

    void finalize(const GuestMemory& memory) {
        std::sort(pending.begin(), pending.end());
        pending.erase(std::unique(pending.begin(), pending.end()),
                      pending.end());
        pages.clear();
        pages.reserve(pending.size());
        bytes.resize(pending.size() * kPage);
        size_t used = 0;
        for (const uint32_t page : pending) {
            try {
                memory.read_bytes(page << 12,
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
                        memory.read_bytes((page << 12) + off,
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
            pages.push_back(page);
            ++used;
        }
        bytes.resize(used * kPage);
        pending.clear();
        pending.shrink_to_fit();
    }

    size_t size_bytes() const { return bytes.size(); }
};

// Read view used by the renderer for all guest memory access.
class RenderMemory {
public:
    explicit RenderMemory(const GuestMemory& live) : live_(live) {}

    void bind(const RenderSnapshot* snapshot) {
        snapshot_ = snapshot;
        last_page_ = 0xFFFFFFFFu;
        last_data_ = nullptr;
    }
    uint64_t misses() const { return misses_; }

    uint8_t read8(uint32_t address, uint32_t pc) const {
        if (const uint8_t* page = lookup(address)) {
            return page[address & 0xFFFu];
        }
        return live_.read8(address, pc);
    }
    uint16_t read16(uint32_t address, uint32_t pc) const {
        if (snapshot_ != nullptr && (address & 0xFFFu) <= 0xFFEu) {
            if (const uint8_t* page = lookup(address)) {
                const uint8_t* p = page + (address & 0xFFFu);
                return static_cast<uint16_t>((p[0] << 8) | p[1]);
            }
        }
        if (snapshot_ != nullptr && (address & 0xFFFu) > 0xFFEu) {
            return static_cast<uint16_t>((read8(address, pc) << 8) |
                                         read8(address + 1, pc));
        }
        return live_.read16(address, pc);
    }
    uint32_t read32(uint32_t address, uint32_t pc) const {
        if (snapshot_ != nullptr && (address & 0xFFFu) <= 0xFFCu) {
            if (const uint8_t* page = lookup(address)) {
                const uint8_t* p = page + (address & 0xFFFu);
                return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) |
                       (uint32_t{p[2]} << 8) | uint32_t{p[3]};
            }
        }
        if (snapshot_ != nullptr && (address & 0xFFFu) > 0xFFCu) {
            return (uint32_t{read8(address, pc)} << 24) |
                   (uint32_t{read8(address + 1, pc)} << 16) |
                   (uint32_t{read8(address + 2, pc)} << 8) |
                   uint32_t{read8(address + 3, pc)};
        }
        return live_.read32(address, pc);
    }
    // pmspeed3: zero-copy views for signatures; live memory only (a bound
    // snapshot serves pages from its own copies, callers then copy).
    const uint8_t* flat_span(uint32_t address, uint64_t size) const {
        return snapshot_ == nullptr ? live_.flat_span(address, size) : nullptr;
    }
    template <class Fn>
    bool visit_bytes(uint32_t address, uint64_t size, uint32_t pc,
                     Fn&& fn) const {
        return snapshot_ == nullptr &&
               live_.visit_bytes(address, size, pc, static_cast<Fn&&>(fn));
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
        if (snapshot_ == nullptr) {
            live_.read_bytes(address, output, pc);
            return;
        }
        size_t done = 0;
        while (done < output.size()) {
            const uint32_t at = address + static_cast<uint32_t>(done);
            const size_t chunk = std::min<size_t>(
                output.size() - done, 0x1000u - (at & 0xFFFu));
            if (const uint8_t* page = lookup(at)) {
                std::copy_n(page + (at & 0xFFFu), chunk,
                            output.data() + done);
            } else {
                live_.read_bytes(at, output.subspan(done, chunk), pc);
            }
            done += chunk;
        }
    }

private:
    const uint8_t* lookup(uint32_t address) const {
        if (snapshot_ == nullptr) {
            return nullptr;
        }
        const uint32_t page = address >> 12;
        if (page == last_page_) {
            return last_data_;
        }
        const auto& pages = snapshot_->pages;
        const auto it = std::lower_bound(pages.begin(), pages.end(), page);
        if (it == pages.end() || *it != page) {
            ++misses_;
            if (logged_misses_ < 32) {
                ++logged_misses_;
                std::fprintf(stderr, "ASYNC-MISS addr=%08X\n", address);
            }
            return nullptr;
        }
        last_page_ = page;
        last_data_ = snapshot_->bytes.data() +
                     static_cast<size_t>(it - pages.begin()) *
                         RenderSnapshot::kPage;
        return last_data_;
    }

    const GuestMemory& live_;
    const RenderSnapshot* snapshot_{};
    mutable uint32_t last_page_{0xFFFFFFFFu};
    mutable const uint8_t* last_data_{};
    mutable uint64_t misses_{};
    mutable uint32_t logged_misses_{};
};

} // namespace nwii::runtime

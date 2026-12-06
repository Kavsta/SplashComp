#pragma once

#include "runtime/env_cache.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>
#include <unordered_map>

namespace nwii::runtime {
enum class MemoryAccess { read, write, execute };

struct MemoryPermissions {
    bool readable{};
    bool writable{};
    bool executable{};
};

class GuestFault final : public std::runtime_error {
public:
    GuestFault(std::string reason, uint32_t address, uint32_t width,
               uint32_t pc, MemoryAccess access);
    uint32_t address;
    uint32_t width;
    uint32_t pc;
    MemoryAccess access;
};

#if defined(_MSC_VER)
#define NWII_BSWAP16(v) _byteswap_ushort(v)
#define NWII_BSWAP32(v) _byteswap_ulong(v)
#define NWII_BSWAP64(v) _byteswap_uint64(v)
#else
#define NWII_BSWAP16(v) __builtin_bswap16(v)
#define NWII_BSWAP32(v) __builtin_bswap32(v)
#define NWII_BSWAP64(v) __builtin_bswap64(v)
#endif

struct GuestMemoryCallbacks {
    void* context{};
    uint8_t (*read8)(void*, uint32_t){};
    uint16_t (*read16)(void*, uint32_t){};
    uint32_t (*read32)(void*, uint32_t){};
    uint64_t (*read64)(void*, uint32_t){};
    void (*write8)(void*, uint32_t, uint8_t){};
    void (*write16)(void*, uint32_t, uint16_t){};
    void (*write32)(void*, uint32_t, uint32_t){};
    void (*write64)(void*, uint32_t, uint64_t){};
    void (*read_bytes)(void*, uint32_t, uint8_t*, uint32_t){};
    void (*write_bytes)(void*, uint32_t, const uint8_t*, uint32_t){};
    // Flat big-endian mapping of the guest space. Only adopted when it covers
    // the whole 32-bit range, which makes a per-access bounds check provably
    // dead for uint32_t addresses.
    const uint8_t* flat_base{};
    uint64_t flat_size{};
};

// pmgmem NWIIU_GMEM_FAST: legacy = paged store (default); arena = one
// contiguous 4 GiB mapping as backing store, accessors unchanged; fast =
// arena + inline checked fast path (per-page attribute byte).
enum class GmemMode { legacy, arena, fast };

class GuestMemory {
public:
    GuestMemory();
    explicit GuestMemory(GmemMode mode);
    explicit GuestMemory(GuestMemoryCallbacks callbacks);
    static GmemMode mode_from_env();
    GmemMode mode() const { return mode_; }
    bool has_arena() const { return arena_active(); }
    void map(uint32_t address, uint32_t size, MemoryPermissions permissions,
             std::span<const uint8_t> initial = {});
    uint64_t mapped_bytes() const;
    uint64_t resident_bytes() const;
    // Hot paths are inline: the module is built without LTO, so an
    // out-of-line call here would defeat the point of the flat mapping.
    uint8_t read8(uint32_t address, uint32_t pc) const {
        if (flat_base_ != nullptr)
            return flat_base_[address];
        if (fast_attr_[address >> 12] & kFastRead)
            return (fast_attr_ + kAttrBytes)[address];
        return read8_slow(address, pc);
    }
    uint16_t read16(uint32_t address, uint32_t pc) const {
        if (flat_base_ != nullptr) {
            uint16_t raw;
            std::memcpy(&raw, flat_base_ + address, sizeof raw);
            return NWII_BSWAP16(raw);
        }
        if ((fast_attr_[address >> 12] & kFastRead) &&
            (address & (kPageSize - 1)) <= kPageSize - 2) {
            uint16_t raw;
            std::memcpy(&raw, fast_attr_ + kAttrBytes + address, sizeof raw);
            return NWII_BSWAP16(raw);
        }
        return read16_slow(address, pc);
    }
    uint32_t read32(uint32_t address, uint32_t pc) const {
        if (flat_base_ != nullptr) {
            uint32_t raw;
            std::memcpy(&raw, flat_base_ + address, sizeof raw);
            return NWII_BSWAP32(raw);
        }
        if ((fast_attr_[address >> 12] & kFastRead) &&
            (address & (kPageSize - 1)) <= kPageSize - 4) {
            uint32_t raw;
            std::memcpy(&raw, fast_attr_ + kAttrBytes + address, sizeof raw);
            return NWII_BSWAP32(raw);
        }
        return read32_slow(address, pc);
    }
    uint64_t read64(uint32_t address, uint32_t pc) const {
        if (flat_base_ != nullptr) {
            uint64_t raw;
            std::memcpy(&raw, flat_base_ + address, sizeof raw);
            return NWII_BSWAP64(raw);
        }
        if ((fast_attr_[address >> 12] & kFastRead) &&
            (address & (kPageSize - 1)) <= kPageSize - 8) {
            uint64_t raw;
            std::memcpy(&raw, fast_attr_ + kAttrBytes + address, sizeof raw);
            return NWII_BSWAP64(raw);
        }
        return read64_slow(address, pc);
    }
    void write8(uint32_t address, uint8_t value, uint32_t pc) {
        if (flat_base_ != nullptr) {
            mutable_flat()[address] = value;
            return;
        }
        if (fast_attr_[address >> 12] & kFastWrite) {
            (fast_attr_ + kAttrBytes)[address] = value;
            return;
        }
        write8_slow(address, value, pc);
    }
    void write16(uint32_t address, uint16_t value, uint32_t pc) {
        if (flat_base_ != nullptr) {
            const uint16_t raw = NWII_BSWAP16(value);
            std::memcpy(mutable_flat() + address, &raw, sizeof raw);
            return;
        }
        if ((fast_attr_[address >> 12] & kFastWrite) &&
            (address & (kPageSize - 1)) <= kPageSize - 2) {
            const uint16_t raw = NWII_BSWAP16(value);
            std::memcpy(fast_attr_ + kAttrBytes + address, &raw, sizeof raw);
            return;
        }
        write16_slow(address, value, pc);
    }
    void write32(uint32_t address, uint32_t value, uint32_t pc) {
        if (flat_base_ != nullptr) {
            const uint32_t raw = NWII_BSWAP32(value);
            std::memcpy(mutable_flat() + address, &raw, sizeof raw);
            return;
        }
        if ((fast_attr_[address >> 12] & kFastWrite) &&
            (address & (kPageSize - 1)) <= kPageSize - 4) {
            const uint32_t raw = NWII_BSWAP32(value);
            std::memcpy(fast_attr_ + kAttrBytes + address, &raw, sizeof raw);
            return;
        }
        write32_slow(address, value, pc);
    }
    void write64(uint32_t address, uint64_t value, uint32_t pc) {
        if (flat_base_ != nullptr) {
            const uint64_t raw = NWII_BSWAP64(value);
            std::memcpy(mutable_flat() + address, &raw, sizeof raw);
            return;
        }
        if ((fast_attr_[address >> 12] & kFastWrite) &&
            (address & (kPageSize - 1)) <= kPageSize - 8) {
            const uint64_t raw = NWII_BSWAP64(value);
            std::memcpy(fast_attr_ + kAttrBytes + address, &raw, sizeof raw);
            return;
        }
        write64_slow(address, value, pc);
    }
    // pmgmem: pointer to `size` contiguous guest bytes (raw big-endian) after
    // a full validate_range with `access`, or null when the memory has no
    // arena. Read spans of never-written pages see zeros, like read_bytes.
    // A write span must be followed by mark_written(address, size).
    uint8_t* checked_span(uint32_t address, uint32_t size, uint32_t pc,
                          MemoryAccess access) {
        if (!arena_active()) {
            return nullptr;
        }
        validate_range(address, size, pc, access);
        return fast_attr_ + kAttrBytes + address;
    }
    // Marks the pages of a span written through checked_span as resident.
    void mark_written(uint32_t address, uint32_t size);
    // pmspeed3: direct view of `size` guest bytes (raw big-endian bytes) when
    // the flat mapping is active, else null. Same bytes read_bytes copies,
    // without the copy; the caller must not write through it.
    const uint8_t* flat_span(uint32_t address, uint64_t size) const {
        if (flat_base_ == nullptr || uint64_t{address} + size > (uint64_t{1} << 32))
            return nullptr;
        return flat_base_ + address;
    }
    // pmspeed3: calls fn(const uint8_t* p, size_t n) on the raw big-endian
    // bytes of [address, address+size) in address order without copying: one
    // chunk for a flat mapping, one per 4 KiB page otherwise (unmapped pages
    // read as zeros, like read_bytes). Returns false (fn never called) when
    // the memory is callback-backed; faults like read_bytes.
    template <class Fn>
    bool visit_bytes(uint32_t address, uint64_t size, uint32_t pc,
                     Fn&& fn) const {
        if (uint64_t{address} + size > (uint64_t{1} << 32)) {
            return false;
        }
        if (flat_base_ != nullptr) {
            fn(flat_base_ + address, static_cast<size_t>(size));
            return true;
        }
        if (external()) {
            return false;
        }
        validate_range(address, static_cast<uint32_t>(size), pc,
                       MemoryAccess::read);
        if (arena_active()) {
            if (size != 0) {
                fn(fast_attr_ + kAttrBytes + address,
                   static_cast<size_t>(size));
            }
            return true;
        }
        static const uint8_t zeros[kPageSize] = {};
        for (uint64_t done = 0; done < size;) {
            const uint32_t at = address + static_cast<uint32_t>(done);
            const size_t n = static_cast<size_t>(std::min<uint64_t>(
                size - done, kPageSize - (at & (kPageSize - 1))));
            const uint8_t* p = page(at);
            fn(p != nullptr ? p : zeros, n);
            done += n;
        }
        return true;
    }
    // pmspeed3: raw 8 bytes (host-order load of the guest bytes) at address,
    // unchecked; unmapped reads as zeros. For sampled signatures after one
    // validate_range of the whole image.
    uint64_t raw_load64(uint32_t address) const {
        uint8_t bytes[8];
        if (flat_base_ != nullptr) {
            std::memcpy(bytes, flat_base_ + address, 8);
        } else if (arena_active() && address <= 0xFFFFFFF8u) {
            std::memcpy(bytes, fast_attr_ + kAttrBytes + address, 8);
        } else {
            for (uint32_t i = 0; i < 8; ++i) {
                const uint8_t* p = page(address + i);
                bytes[i] = p != nullptr ? *p : 0;
            }
        }
        uint64_t v;
        std::memcpy(&v, bytes, 8);
        return v;
    }
    void read_bytes(uint32_t address, std::span<uint8_t> output,
                    uint32_t pc) const;
    void write_bytes(uint32_t address, std::span<const uint8_t> input,
                     uint32_t pc);
    void fill(uint32_t address, uint32_t size,
              std::span<const uint8_t> pattern, uint32_t pc);
    // pmspike2 NWIIU_MEMCPY_FAST: guest-to-guest memmove (overlap-safe) for the
    // memcpy / memmove / OSBlockMove imports. Validates the source (read) then
    // the destination (write) like the bounce-buffer path, marks the pages
    // written and copies in place. Returns false without touching anything when
    // the memory has no arena or a memory trace env is set (callers then use
    // read_bytes / write_bytes, which honour the traces).
    bool move_bytes(uint32_t destination, uint32_t source, uint32_t count,
                    uint32_t pc);
    // hitches (2026-12-06): the bytes a write8 loop over `input` would store,
    // in one validated memcpy (arena memory only). Returns false without
    // touching anything when the memory has no arena, is flat or
    // callback-backed, a memory trace env is set, or any byte of the range
    // would fault; the caller then runs its byte loop, which writes the
    // same prefix and faults at the same byte as before.
    bool write_bytes_bulk(uint32_t address, std::span<const uint8_t> input,
                          uint32_t pc);
    void validate(uint32_t address, uint32_t width, uint32_t pc,
                  MemoryAccess access) const {
        if (width != 0 && access != MemoryAccess::execute &&
            (fast_attr_[address >> 12] &
             (access == MemoryAccess::read ? kFastRead : kFastWrite)) &&
            (address & (kPageSize - 1)) + uint64_t{width} <= kPageSize) {
            return;
        }
        validate_slow(address, width, pc, access);
    }
    void validate_range(uint32_t address, uint32_t size, uint32_t pc,
                        MemoryAccess access) const {
        if (size != 0 && access != MemoryAccess::execute &&
            (fast_attr_[address >> 12] &
             (access == MemoryAccess::read ? kFastRead : kFastWrite)) &&
            (address & (kPageSize - 1)) + uint64_t{size} <= kPageSize) {
            return;
        }
        validate_range_slow(address, size, pc, access);
    }
    uint32_t fetch32(uint32_t address) const;
    void patch16(uint32_t address, uint16_t value);
    void patch32(uint32_t address, uint32_t value);
    // Atomic stwcx.: stores `desired` only if the aligned word still holds
    // `expected` (both guest/big-endian values). Lock-free on the host page,
    // so it is correct when guest threads run on several host threads.
    bool compare_exchange32(uint32_t address, uint32_t expected,
                            uint32_t desired, uint32_t pc);

private:
    static constexpr uint32_t kPageSize = 0x1000;

    static constexpr uint32_t kAttrBytes = uint32_t{1} << 20;
    static constexpr uint8_t kFastRead = 1;
    static constexpr uint8_t kFastWrite = 2;
    static constexpr uint8_t kTouched = 4;

    bool arena_active() const { return arena_ != nullptr; }
    void touch_page(uint32_t page_index);
    void validate_slow(uint32_t address, uint32_t width, uint32_t pc,
                       MemoryAccess access) const;
    void validate_range_slow(uint32_t address, uint32_t size, uint32_t pc,
                             MemoryAccess access) const;
    void init_store(GmemMode mode);
    // pmgmem: moved here from the inline stores (Color Splash sync-bug trace,
    // env NWIIU_CS_SYNC_TRACE). Called first in every write*_slow.
    static void trace_sync_write(uint32_t address, uint32_t width,
                                 uint64_t value, uint32_t pc);

    struct Mapping {
        uint32_t address;
        uint32_t size;
        MemoryPermissions permissions;
    };
    using Page = std::array<uint8_t, kPageSize>;

    void check(uint32_t address, uint32_t width, uint32_t pc,
               MemoryAccess access, bool check_permissions = true) const;
    void check_mapping(uint32_t address, uint32_t width, uint32_t pc,
                       MemoryAccess access, bool check_permissions) const;
    const uint8_t* page(uint32_t address) const;
    uint8_t* page(uint32_t address);

    bool external() const { return callbacks_.read8 != nullptr; }

    // flat_base_ is only set from a host mapping the guest may write through.
    uint8_t* mutable_flat() { return const_cast<uint8_t*>(flat_base_); }

    uint8_t read8_slow(uint32_t address, uint32_t pc) const;
    uint16_t read16_slow(uint32_t address, uint32_t pc) const;
    uint32_t read32_slow(uint32_t address, uint32_t pc) const;
    uint64_t read64_slow(uint32_t address, uint32_t pc) const;
    void write8_slow(uint32_t address, uint8_t value, uint32_t pc);
    void write16_slow(uint32_t address, uint16_t value, uint32_t pc);
    void write32_slow(uint32_t address, uint32_t value, uint32_t pc);
    void write64_slow(uint32_t address, uint64_t value, uint32_t pc);

    // pmgmem fast path: attribute byte per 4 KiB page followed directly by the
    // 4 GiB guest arena (one mapping) when the arena is active; otherwise the
    // shared all-zero table so the inline test always fails.
    uint8_t* fast_attr_{};
    uint8_t* arena_{};  // base of the mapping (attribute table), or null
    GmemMode mode_{GmemMode::legacy};
    bool fast_bits_{};
    bool trace_on_{};  // a memory trace env was set at construction
    GuestMemoryCallbacks callbacks_{};
    const uint8_t* flat_base_{};
    std::vector<Mapping> mappings_;
    // Lazily materialised 4 KiB pages, indexed by page number. A flat table
    // of atomic pointers (8 MiB) replaces the old hash map: lookups are one
    // load, and pages can be created concurrently from several host threads
    // (install by CAS) without a lock on the read path.
    std::unique_ptr<std::atomic<uint8_t*>[]> page_table_;
    // one permission byte per 4 KiB page (bit0 R, bit1 W, bit2 X;
    // 0x80 = page only partly covered by a mapping, use the slow check).
    // Atomic because map() may publish a page while another host thread checks
    // permissions for a guest access.
    std::unique_ptr<std::atomic<uint8_t>[]> page_perm_{
        new std::atomic<uint8_t>[uint64_t{1} << 20]()};
    std::atomic<uint64_t> resident_pages_{};
    // Serialises map() with slow-path range checks and mapped_bytes(). Full
    // pages use the atomic permission cache above without taking this lock.
    mutable std::mutex map_mutex_;
public:
    ~GuestMemory();
    GuestMemory(const GuestMemory&) = delete;
    GuestMemory& operator=(const GuestMemory&) = delete;
    GuestMemory(GuestMemory&& other) noexcept;
    GuestMemory& operator=(GuestMemory&& other) noexcept;
};
}

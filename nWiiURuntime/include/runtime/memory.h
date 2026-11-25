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

class GuestMemory {
public:
    GuestMemory() = default;
    explicit GuestMemory(GuestMemoryCallbacks callbacks);
    void map(uint32_t address, uint32_t size, MemoryPermissions permissions,
             std::span<const uint8_t> initial = {});
    uint64_t mapped_bytes() const;
    uint64_t resident_bytes() const;
    // Hot paths are inline: the module is built without LTO, so an
    // out-of-line call here would defeat the point of the flat mapping.
    uint8_t read8(uint32_t address, uint32_t pc) const {
        if (flat_base_ != nullptr)
            return flat_base_[address];
        return read8_slow(address, pc);
    }
    uint16_t read16(uint32_t address, uint32_t pc) const {
        if (flat_base_ != nullptr) {
            uint16_t raw;
            std::memcpy(&raw, flat_base_ + address, sizeof raw);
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
        return read32_slow(address, pc);
    }
    uint64_t read64(uint32_t address, uint32_t pc) const {
        if (flat_base_ != nullptr) {
            uint64_t raw;
            std::memcpy(&raw, flat_base_ + address, sizeof raw);
            return NWII_BSWAP64(raw);
        }
        return read64_slow(address, pc);
    }
    void write8(uint32_t address, uint8_t value, uint32_t pc) {
        trace_sync_write(address, 1, value, pc);
        if (flat_base_ != nullptr) {
            mutable_flat()[address] = value;
            return;
        }
        write8_slow(address, value, pc);
    }
    void write16(uint32_t address, uint16_t value, uint32_t pc) {
        trace_sync_write(address, 2, value, pc);
        if (flat_base_ != nullptr) {
            const uint16_t raw = NWII_BSWAP16(value);
            std::memcpy(mutable_flat() + address, &raw, sizeof raw);
            return;
        }
        write16_slow(address, value, pc);
    }
    void write32(uint32_t address, uint32_t value, uint32_t pc) {
        trace_sync_write(address, 4, value, pc);
        if (flat_base_ != nullptr) {
            const uint32_t raw = NWII_BSWAP32(value);
            std::memcpy(mutable_flat() + address, &raw, sizeof raw);
            return;
        }
        write32_slow(address, value, pc);
    }
    void write64(uint32_t address, uint64_t value, uint32_t pc) {
        trace_sync_write(address, 8, value, pc);
        if (flat_base_ != nullptr) {
            const uint64_t raw = NWII_BSWAP64(value);
            std::memcpy(mutable_flat() + address, &raw, sizeof raw);
            return;
        }
        write64_slow(address, value, pc);
    }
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
    void validate(uint32_t address, uint32_t width, uint32_t pc,
                  MemoryAccess access) const;
    void validate_range(uint32_t address, uint32_t size, uint32_t pc,
                        MemoryAccess access) const;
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

    static void trace_sync_write(uint32_t address, uint32_t width,
                                 uint64_t value, uint32_t pc) {
        static const bool enabled =
            NWII_CACHED_GETENV("NWIIU_CS_SYNC_TRACE") != nullptr;
        if (!enabled) {
            return;
        }
        static uint32_t count = 0;
        const bool watched =
            (address >= 0x4DEA63E8u && address < 0x4DEA6490u) ||
            (address >= 0x1054CA80u && address < 0x1054CA90u) ||
            (address >= 0x2C5A234Cu && address < 0x2C5A2360u) ||
            (address >= 0x2C5A23C0u && address < 0x2C5A23D0u);
        if (enabled && watched && count++ < 512) {
            std::fprintf(stderr,
                         "CS_SYNC_WRITE pc=%08X address=%08X width=%u "
                         "value=%016llX\n",
                         pc, address, width,
                         static_cast<unsigned long long>(value));
        }
    }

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

    GuestMemoryCallbacks callbacks_{};
    const uint8_t* flat_base_{};
    std::vector<Mapping> mappings_;
    // Lazily materialised 4 KiB pages, indexed by page number. A flat table
    // of atomic pointers (8 MiB) replaces the old hash map: lookups are one
    // load, and pages can be created concurrently from several host threads
    // (install by CAS) without a lock on the read path.
    std::unique_ptr<std::atomic<uint8_t*>[]> page_table_{
        new std::atomic<uint8_t*>[uint64_t{1} << 20]()};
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

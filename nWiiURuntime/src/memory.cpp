#include "runtime/memory.h"
#include "runtime/env_cache.h"

#include <algorithm>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <utility>

#include <sys/mman.h>

namespace nwii::runtime {
namespace {
void fill_pattern(uint8_t* destination, size_t size,
                  std::span<const uint8_t> pattern, size_t phase = 0) {
    if (pattern.size() == 1) {
        std::memset(destination, pattern.front(), size);
        return;
    }
    const auto dst = reinterpret_cast<uintptr_t>(destination);
    const auto src = reinterpret_cast<uintptr_t>(pattern.data());
    if (dst < src + pattern.size() && src < dst + size) {
        // Preserve sequential reads if the caller's pattern aliases the fill.
        for (size_t i = 0; i < size; ++i) {
            destination[i] = pattern[(phase + i) % pattern.size()];
        }
        return;
    }
    // Color clears repeat a small pixel across megabytes. Seed one period,
    // then copy completed periods instead of dividing once for every byte.
    const size_t seed = std::min(size, pattern.size());
    const size_t first = std::min(seed, pattern.size() - phase);
    std::memcpy(destination, pattern.data() + phase, first);
    if (seed > first) {
        std::memcpy(destination + first, pattern.data(), seed - first);
    }
    for (size_t written = seed; written < size;) {
        const size_t count = std::min(written, size - written);
        std::memcpy(destination + written, destination, count);
        written += count;
    }
}
bool permits(MemoryPermissions permissions, MemoryAccess access) {
    switch (access) {
    case MemoryAccess::read:
        return permissions.readable;
    case MemoryAccess::write:
        return permissions.writable;
    case MemoryAccess::execute:
        return permissions.executable;
    }
    return false;
}
bool overlaps_matrix_trace(uint32_t address, uint64_t size) {
    const uint64_t end = static_cast<uint64_t>(address) + size;
    return (address < 0x3B77A5C0u && end > 0x3B77A590u) ||
           (address < 0x17F80434u && end > 0x17F80404u) ||
           (address < 0x17F80708u && end > 0x17F806D8u);
}
// the write-trace hooks below only matter with their env vars set;
// one cached test keeps them off the hot slow path.
bool mem_trace_enabled() {
    static const bool enabled =
        NWII_CACHED_GETENV("NWIIU_COLOR_TABLE_TRACE") != nullptr ||
        NWII_CACHED_GETENV("NWIIU_FS_TRACE") != nullptr ||
        NWII_CACHED_GETENV("NWIIU_POOL_TRACE") != nullptr ||
        NWII_CACHED_GETENV("NWIIU_MATRIX_TRACE") != nullptr;
    return enabled;
}
void trace_color_table_write(uint32_t address, uint64_t size, uint32_t pc) {
    static const bool enabled =
        NWII_CACHED_GETENV("NWIIU_COLOR_TABLE_TRACE") != nullptr;
    static uint32_t count = 0;
    static uint32_t low_count = 0;
    constexpr uint64_t kWatchStart = 0x4DEACB80u;
    constexpr uint64_t kWatchEnd = 0x4DEACBDCu;
    const uint64_t end = static_cast<uint64_t>(address) + size;
    if (enabled && pc != 0xC0004488u && address < kWatchEnd &&
        end > kWatchStart && count++ < 512) {
        std::fprintf(stderr,
                     "COLOR_OBJECT_WRITE pc=%08X address=%08X size=%llu\n",
                     pc, address, static_cast<unsigned long long>(size));
    }
    if (enabled && address < 0x200u && end > 0 && low_count++ < 512) {
        std::fprintf(stderr,
                     "COLOR_LOW_WRITE pc=%08X address=%08X size=%llu\n",
                     pc, address, static_cast<unsigned long long>(size));
    }
}
void trace_common_bfres_write(uint32_t address, uint32_t width,
                              uint64_t value, uint32_t pc) {
    static uint32_t count = 0;
    constexpr uint64_t kWatchStart = 0x3AA9A430u;
    constexpr uint64_t kWatchEnd = 0x3AA9A460u;
    const uint64_t end = static_cast<uint64_t>(address) + width;
    if (NWII_CACHED_GETENV("NWIIU_FS_TRACE") != nullptr && address < kWatchEnd &&
        end > kWatchStart && count++ < 128) {
        std::fprintf(stderr,
                     "COMMON_BFRES_WRITE pc=%08X address=%08X width=%u value=%016llX\n",
                     pc, address, width,
                     static_cast<unsigned long long>(value));
    }
}
}

GuestFault::GuestFault(std::string reason, uint32_t address, uint32_t width,
                       uint32_t pc, MemoryAccess access)
    : std::runtime_error(std::move(reason)), address(address), width(width),
      pc(pc), access(access) {}

namespace {
// Shared never-written, all-zero attribute table for memories without an arena.
const uint8_t* zero_attr_table() {
    static const std::vector<uint8_t> table(uint64_t{1} << 20, 0);
    return table.data();
}
bool trace_env_set() {
    // Read at construction (not cached) so a test can toggle it per memory.
    return std::getenv("NWIIU_CS_SYNC_TRACE") != nullptr ||
           std::getenv("NWIIU_COLOR_TABLE_TRACE") != nullptr ||
           std::getenv("NWIIU_FS_TRACE") != nullptr ||
           std::getenv("NWIIU_POOL_TRACE") != nullptr ||
           std::getenv("NWIIU_MATRIX_TRACE") != nullptr;
}
constexpr uint64_t kArenaBytes = (uint64_t{1} << 32) + (uint64_t{1} << 20);
}  // namespace

GmemMode GuestMemory::mode_from_env() {
    const char* v = std::getenv("NWIIU_GMEM_FAST");
    if (v == nullptr || v[0] == '\0' || std::strcmp(v, "0") == 0) {
        return GmemMode::legacy;
    }
    if (std::strcmp(v, "arena") == 0) {
        return GmemMode::arena;
    }
    return GmemMode::fast;
}

void GuestMemory::init_store(GmemMode mode) {
    mode_ = mode;
    trace_on_ = trace_env_set();
    fast_attr_ = const_cast<uint8_t*>(zero_attr_table());
    if (mode != GmemMode::legacy) {
        void* base = ::mmap(nullptr, kArenaBytes, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
        if (base != MAP_FAILED) {
            arena_ = static_cast<uint8_t*>(base);
            fast_attr_ = arena_;
            fast_bits_ = mode == GmemMode::fast && !trace_env_set();
        }
    }
    if (arena_ == nullptr) {
        mode_ = GmemMode::legacy;
        page_table_.reset(new std::atomic<uint8_t*>[uint64_t{1} << 20]());
    }
}

GuestMemory::GuestMemory() {
    init_store(mode_from_env());
    page_perm_.reset(new std::atomic<uint8_t>[uint64_t{1} << 20]());
}

GuestMemory::GuestMemory(GmemMode mode) {
    init_store(mode);
    page_perm_.reset(new std::atomic<uint8_t>[uint64_t{1} << 20]());
}

GuestMemory::GuestMemory(GuestMemoryCallbacks callbacks)
    : callbacks_(callbacks) {
    fast_attr_ = const_cast<uint8_t*>(zero_attr_table());
    page_table_.reset(new std::atomic<uint8_t*>[uint64_t{1} << 20]());
    page_perm_.reset(new std::atomic<uint8_t>[uint64_t{1} << 20]());
    if (callbacks.read8 == nullptr || callbacks.read16 == nullptr ||
        callbacks.read32 == nullptr || callbacks.read64 == nullptr ||
        callbacks.write8 == nullptr || callbacks.write16 == nullptr ||
        callbacks.write32 == nullptr || callbacks.write64 == nullptr ||
        callbacks.read_bytes == nullptr || callbacks.write_bytes == nullptr) {
        throw std::invalid_argument("incomplete guest memory callbacks");
    }
    // Only adopt a mapping that spans the whole 32-bit guest space; a partial
    // one would need a per-access bounds check and defeat the fast path.
    // pmgmem: with the Color Splash sync trace on, the flat mapping is not
    // adopted so every store reaches write*_slow (which carries the trace).
    if (callbacks.flat_base != nullptr &&
        callbacks.flat_size >= (uint64_t{1} << 32) &&
        std::getenv("NWIIU_CS_SYNC_TRACE") == nullptr) {
        flat_base_ = callbacks.flat_base;
    }
}

void GuestMemory::map(uint32_t address, uint32_t size,
                      MemoryPermissions permissions,
                      std::span<const uint8_t> initial) {
    if (external()) {
        throw std::logic_error("cannot map callback-backed guest memory");
    }
    if (size == 0) {
        throw std::runtime_error("zero-sized memory map");
    }
    const uint64_t end = static_cast<uint64_t>(address) + size;
    if (end > uint64_t{1} << std::numeric_limits<uint32_t>::digits) {
        throw std::runtime_error("memory map wraps address space");
    }
    if (initial.size() > size) {
        throw std::runtime_error("initial data exceeds memory map");
    }
    const std::lock_guard map_lock(map_mutex_);
    // check_mapping() holds this mutex when it reads the vector. Full pages
    // use the atomic permission cache below and do not need the vector.
    if (mappings_.capacity() < 1024) {
        mappings_.reserve(1024);
    }
    const auto next = std::lower_bound(
        mappings_.begin(), mappings_.end(), address,
        [](const Mapping& mapping, uint32_t value) {
            return mapping.address < value;
        });
    const auto describe = [&](const Mapping& other) {
        char text[128];
        std::snprintf(text, sizeof(text),
                      "overlapping memory map: new 0x%08X+0x%X vs 0x%08X+0x%X",
                      address, size, other.address, other.size);
        return std::string(text);
    };
    if (next != mappings_.end() && end > next->address) {
        throw std::runtime_error(describe(*next));
    }
    if (next != mappings_.begin()) {
        const auto& previous = *(next - 1);
        const uint64_t previous_end =
            static_cast<uint64_t>(previous.address) + previous.size;
        if (previous_end > address) {
            throw std::runtime_error(describe(previous));
        }
    }

    mappings_.insert(next, Mapping{address, size, permissions});
    if (page_perm_ != nullptr) {
        const uint8_t bits = (permissions.readable ? 1u : 0u) |
                             (permissions.writable ? 2u : 0u) |
                             (permissions.executable ? 4u : 0u);
        for (uint64_t pg = address >> 12; pg <= (end - 1) >> 12; ++pg) {
            const bool full = (pg << 12) >= address &&
                              ((pg + 1) << 12) <= end;
            page_perm_[pg].store(full ? bits : uint8_t{0x80},
                                 std::memory_order_relaxed);
            if (!full && arena_active()) {
                __atomic_fetch_and(&arena_[pg],
                                   static_cast<uint8_t>(~(kFastRead | kFastWrite)),
                                   __ATOMIC_RELAXED);
            }
        }
    }
    for (std::size_t copied = 0; copied < initial.size();) {
        const uint32_t current = address + static_cast<uint32_t>(copied);
        const auto count = std::min<std::size_t>(
            initial.size() - copied, kPageSize - (current & (kPageSize - 1)));
        std::copy_n(initial.data() + copied, count, page(current));
        copied += count;
    }
}

uint64_t GuestMemory::mapped_bytes() const {
    const std::lock_guard map_lock(map_mutex_);
    uint64_t total{};
    for (const auto& mapping : mappings_) {
        total += mapping.size;
    }
    return total;
}

uint64_t GuestMemory::resident_bytes() const {
    return resident_pages_.load(std::memory_order_relaxed) * kPageSize;
}

void GuestMemory::check(uint32_t address, uint32_t width, uint32_t pc,
                        MemoryAccess access, bool check_permissions) const {
    if (external()) {
        return;
    }
    if (check_permissions && page_perm_ != nullptr) {
        const uint8_t perm =
            page_perm_[address >> 12].load(std::memory_order_relaxed);
        const uint8_t need = access == MemoryAccess::read    ? 1u
                             : access == MemoryAccess::write ? 2u
                                                             : 4u;
        if ((perm & 0x80u) == 0 && (perm & need) != 0 &&
            ((static_cast<uint64_t>(address) + width - 1) >> 12) ==
                (address >> 12)) {
            return;
        }
    }
    const std::lock_guard map_lock(map_mutex_);
    check_mapping(address, width, pc, access, check_permissions);
}

void GuestMemory::check_mapping(uint32_t address, uint32_t width, uint32_t pc,
                                MemoryAccess access,
                                bool check_permissions) const {
    const uint64_t end = static_cast<uint64_t>(address) + width;
    static thread_local const GuestMemory* cached_memory{};
    static thread_local size_t cached_index{};
    if (cached_memory == this && cached_index < mappings_.size()) {
        const auto& cached = mappings_[cached_index];
        const uint64_t cached_end =
            static_cast<uint64_t>(cached.address) + cached.size;
        if (address >= cached.address && end <= cached_end) {
            if (check_permissions && !permits(cached.permissions, access)) {
                throw GuestFault("guest memory permission fault", address,
                                 width, pc, access);
            }
            return;
        }
    }

    auto next = std::lower_bound(
        mappings_.begin(), mappings_.end(), address,
        [](const Mapping& mapping, uint32_t value) {
            return mapping.address < value;
        });
    if (next == mappings_.end() || next->address != address) {
        if (next == mappings_.begin()) {
            throw GuestFault("unmapped guest memory access", address, width, pc,
                             access);
        }
        --next;
    }

    const uint64_t mapping_end =
        static_cast<uint64_t>(next->address) + next->size;
    if (address < next->address || end > mapping_end) {
        throw GuestFault("out-of-bounds guest memory access", address, width,
                         pc, access);
    }
    cached_memory = this;
    cached_index = static_cast<size_t>(next - mappings_.begin());
    if (check_permissions && !permits(next->permissions, access)) {
        throw GuestFault("guest memory permission fault", address, width, pc,
                         access);
    }
}

void GuestMemory::validate_slow(uint32_t address, uint32_t width, uint32_t pc,
                                MemoryAccess access) const {
    check(address, width, pc, access);
}

void GuestMemory::validate_range_slow(uint32_t address, uint32_t size,
                                      uint32_t pc, MemoryAccess access) const {
    if (external()) {
        return;
    }
    if (size == 0) {
        return;
    }

    const uint64_t end = static_cast<uint64_t>(address) + size;
    if (end > uint64_t{1} << std::numeric_limits<uint32_t>::digits) {
        throw GuestFault("out-of-bounds guest memory access", address, size, pc,
                         access);
    }

    auto mapping = std::upper_bound(
        mappings_.begin(), mappings_.end(), address,
        [](uint32_t value, const Mapping& candidate) {
            return value < candidate.address;
        });
    if (mapping == mappings_.begin()) {
        throw GuestFault("unmapped guest memory access", address, size, pc,
                         access);
    }
    --mapping;

    uint64_t current = address;
    while (current < end) {
        const uint64_t mapping_end =
            static_cast<uint64_t>(mapping->address) + mapping->size;
        if (current < mapping->address || current >= mapping_end) {
            throw GuestFault("out-of-bounds guest memory access", address,
                             size, pc, access);
        }
        if (!permits(mapping->permissions, access)) {
            throw GuestFault("guest memory permission fault", address, size,
                             pc, access);
        }

        current = std::min(end, mapping_end);
        if (current == end) {
            return;
        }
        ++mapping;
        if (mapping == mappings_.end() || mapping->address != current) {
            throw GuestFault("out-of-bounds guest memory access", address,
                             size, pc, access);
        }
    }
}

const uint8_t* GuestMemory::page(uint32_t address) const {
    if (arena_ != nullptr) {
        if ((arena_[address >> 12] & kTouched) == 0) {
            return nullptr;
        }
        return arena_ + kAttrBytes + address;
    }
    const uint8_t* base =
        page_table_[address >> 12].load(std::memory_order_acquire);
    if (base == nullptr) {
        return nullptr;
    }
    return base + (address & (kPageSize - 1));
}

void GuestMemory::touch_page(uint32_t page_index) {
    uint8_t bits = kTouched;
    if (fast_bits_) {
        const uint8_t perm = page_perm_[page_index].load(std::memory_order_relaxed);
        if ((perm & 0x80u) == 0) {
            bits |= ((perm & 1u) ? kFastRead : 0) | ((perm & 2u) ? kFastWrite : 0);
        }
    }
    const uint8_t old = __atomic_fetch_or(&arena_[page_index], bits,
                                          __ATOMIC_RELEASE);
    if ((old & kTouched) == 0) {
        resident_pages_.fetch_add(1, std::memory_order_relaxed);
    }
}

void GuestMemory::mark_written(uint32_t address, uint32_t size) {
    if (arena_ == nullptr || size == 0) {
        return;
    }
    const uint64_t last = (uint64_t{address} + size - 1) >> 12;
    for (uint64_t pg = address >> 12; pg <= last; ++pg) {
        touch_page(static_cast<uint32_t>(pg));
    }
}

uint8_t* GuestMemory::page(uint32_t address) {
    if (arena_ != nullptr) {
        if ((arena_[address >> 12] & kTouched) == 0) {
            touch_page(address >> 12);
        }
        return arena_ + kAttrBytes + address;
    }
    auto& slot = page_table_[address >> 12];
    uint8_t* base = slot.load(std::memory_order_acquire);
    if (base == nullptr) {
        auto* fresh = new (std::align_val_t{64}) uint8_t[kPageSize]();
        if (slot.compare_exchange_strong(base, fresh,
                                         std::memory_order_acq_rel,
                                         std::memory_order_acquire)) {
            base = fresh;
            resident_pages_.fetch_add(1, std::memory_order_relaxed);
        } else {
            ::operator delete[](fresh, std::align_val_t{64});
        }
    }
    return base + (address & (kPageSize - 1));
}

GuestMemory::~GuestMemory() {
    if (arena_ != nullptr) {
        ::munmap(arena_, kArenaBytes);
        arena_ = nullptr;
        return;
    }
    if (page_table_ == nullptr) {
        return;
    }
    for (uint64_t index = 0; index < (uint64_t{1} << 20); ++index) {
        if (uint8_t* base = page_table_[index].load(std::memory_order_relaxed)) {
            ::operator delete[](base, std::align_val_t{64});
        }
    }
}

GuestMemory::GuestMemory(GuestMemory&& other) noexcept
    : fast_attr_(other.fast_attr_), arena_(other.arena_), mode_(other.mode_),
      fast_bits_(other.fast_bits_), callbacks_(other.callbacks_),
      flat_base_(other.flat_base_),
      mappings_(std::move(other.mappings_)),
      page_table_(std::move(other.page_table_)),
      page_perm_(std::move(other.page_perm_)),
      resident_pages_(other.resident_pages_.load()) {
    trace_on_ = other.trace_on_;
    other.resident_pages_ = 0;
    other.arena_ = nullptr;
    other.fast_attr_ = const_cast<uint8_t*>(zero_attr_table());
    other.fast_bits_ = false;
}

GuestMemory& GuestMemory::operator=(GuestMemory&& other) noexcept {
    if (this != &other) {
        this->~GuestMemory();
        ::new (static_cast<void*>(this)) GuestMemory(std::move(other));
    }
    return *this;
}

bool GuestMemory::compare_exchange32(uint32_t address, uint32_t expected,
                                     uint32_t desired, uint32_t pc) {
    if (external()) {
        if (callbacks_.read32(callbacks_.context, address) != expected) {
            return false;
        }
        callbacks_.write32(callbacks_.context, address, desired);
        return true;
    }
    uint8_t* bytes;
    if (flat_base_ != nullptr) {
        bytes = mutable_flat() + address;
    } else {
        check(address, 4, pc, MemoryAccess::write);
        bytes = page(address);
    }
    // Aligned by the caller (stwcx. faults on misalignment), so the word
    // never straddles a page and the host atomic is naturally aligned.
    auto* word = reinterpret_cast<uint32_t*>(bytes);
    uint32_t want = NWII_BSWAP32(expected);
    return __atomic_compare_exchange_n(word, &want, NWII_BSWAP32(desired),
                                       false, __ATOMIC_SEQ_CST,
                                       __ATOMIC_SEQ_CST);
}

void GuestMemory::trace_sync_write(uint32_t address, uint32_t width,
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
    if (watched && count++ < 512) {
        std::fprintf(stderr,
                     "CS_SYNC_WRITE pc=%08X address=%08X width=%u "
                     "value=%016llX\n",
                     pc, address, width,
                     static_cast<unsigned long long>(value));
    }
}

uint8_t GuestMemory::read8_slow(uint32_t address, uint32_t pc) const {
    if (external()) {
        return callbacks_.read8(callbacks_.context, address);
    }
    check(address, 1, pc, MemoryAccess::read);
    const auto* bytes = page(address);
    return bytes == nullptr ? 0 : bytes[0];
}

uint16_t GuestMemory::read16_slow(uint32_t address, uint32_t pc) const {
    if (external()) {
        return callbacks_.read16(callbacks_.context, address);
    }
    check(address, 2, pc, MemoryAccess::read);
    if ((address & (kPageSize - 1)) + 2 <= kPageSize) {
        const auto* bytes = page(address);
        return bytes == nullptr
                   ? 0
                   : static_cast<uint16_t>(bytes[0]) << 8 | bytes[1];
    }

    uint16_t value{};
    for (uint32_t index = 0; index < 2; ++index) {
        const auto* byte = page(address + index);
        value = static_cast<uint16_t>(value << 8 |
                                      (byte == nullptr ? 0 : byte[0]));
    }
    return value;
}

uint32_t GuestMemory::read32_slow(uint32_t address, uint32_t pc) const {
    if (external()) {
        return callbacks_.read32(callbacks_.context, address);
    }
    check(address, 4, pc, MemoryAccess::read);
    if ((address & (kPageSize - 1)) + 4 <= kPageSize) {
        const auto* bytes = page(address);
        return bytes == nullptr
                   ? 0
                   : static_cast<uint32_t>(bytes[0]) << 24 |
                         static_cast<uint32_t>(bytes[1]) << 16 |
                         static_cast<uint32_t>(bytes[2]) << 8 | bytes[3];
    }

    uint32_t value{};
    for (uint32_t index = 0; index < 4; ++index) {
        const auto* byte = page(address + index);
        value = value << 8 | (byte == nullptr ? 0 : byte[0]);
    }
    return value;
}

uint64_t GuestMemory::read64_slow(uint32_t address, uint32_t pc) const {
    if (external()) {
        return callbacks_.read64(callbacks_.context, address);
    }
    check(address, 8, pc, MemoryAccess::read);
    if ((address & (kPageSize - 1)) + 8 <= kPageSize) {
        const auto* bytes = page(address);
        if (bytes == nullptr) {
            return 0;
        }
        uint64_t value{};
        for (uint32_t index = 0; index < 8; ++index) {
            value = value << 8 | bytes[index];
        }
        return value;
    }

    uint64_t value{};
    for (uint32_t index = 0; index < 8; ++index) {
        const auto* byte = page(address + index);
        value = value << 8 | (byte == nullptr ? 0 : byte[0]);
    }
    return value;
}

void GuestMemory::write8_slow(uint32_t address, uint8_t value, uint32_t pc) {
    trace_sync_write(address, 1, value, pc);
    if (external()) {
        callbacks_.write8(callbacks_.context, address, value);
        return;
    }
    check(address, 1, pc, MemoryAccess::write);
    if (mem_trace_enabled()) {
        trace_color_table_write(address, 1, pc);
        trace_common_bfres_write(address, 1, value, pc);
    }
    if (NWII_CACHED_GETENV("NWIIU_FS_TRACE") != nullptr &&
        address >= 0x372CC000u && address < 0x372CC080u) {
        static uint32_t object_write_trace_count = 0;
        if (object_write_trace_count++ < 256) {
            std::fprintf(stderr,
                         "RESOURCE_OBJECT_WRITE8 pc=%08X address=%08X "
                         "value=%02X\n",
                         pc, address, value);
        }
    }
    if ((address == 0x39DE6FE0u || address == 0x39DE7000u) &&
        NWII_CACHED_GETENV("NWIIU_POOL_TRACE") != nullptr) {
        std::fprintf(stderr, "POOLBYTE pc=%08X address=%08X value=%02X\n",
                     pc, address, value);
    }
    page(address)[0] = value;
}

void GuestMemory::write16_slow(uint32_t address, uint16_t value, uint32_t pc) {
    trace_sync_write(address, 2, value, pc);
    if (external()) {
        callbacks_.write16(callbacks_.context, address, value);
        return;
    }
    check(address, 2, pc, MemoryAccess::write);
    if (mem_trace_enabled()) {
        trace_color_table_write(address, 2, pc);
        trace_common_bfres_write(address, 2, value, pc);
    }
    if (NWII_CACHED_GETENV("NWIIU_POOL_TRACE") != nullptr &&
        ((address <= 0x39DE6FE0u && 0x39DE6FE0u - address < 2) ||
         (address <= 0x39DE7000u && 0x39DE7000u - address < 2))) {
        std::fprintf(stderr, "POOL16 pc=%08X address=%08X value=%04X\n",
                     pc, address, value);
    }
    if ((address & (kPageSize - 1)) + 2 <= kPageSize) {
        auto* bytes = page(address);
        bytes[0] = static_cast<uint8_t>(value >> 8);
        bytes[1] = static_cast<uint8_t>(value);
        return;
    }

    for (uint32_t index = 0; index < 2; ++index) {
        page(address + index)[0] =
            static_cast<uint8_t>(value >> (8 - index * 8));
    }
}

void GuestMemory::write32_slow(uint32_t address, uint32_t value, uint32_t pc) {
    trace_sync_write(address, 4, value, pc);
    if (external()) {
        callbacks_.write32(callbacks_.context, address, value);
        return;
    }
    check(address, 4, pc, MemoryAccess::write);
    if (mem_trace_enabled()) {
        trace_color_table_write(address, 4, pc);
        trace_common_bfres_write(address, 4, value, pc);
    }
    if (NWII_CACHED_GETENV("NWIIU_COLOR_TABLE_TRACE") != nullptr &&
        address >= 0x4DEACB80u && address < 0x4DEACBDCu) {
        std::fprintf(stderr,
                     "COLOR_OBJECT_WRITE32 pc=%08X address=%08X value=%08X\n",
                     pc, address, value);
    }
    if (NWII_CACHED_GETENV("NWIIU_POOL_TRACE") != nullptr &&
        (address == 0x39DE6FE0u || address == 0x39DE7000u) &&
        value > 0x100000u) {
        std::fprintf(stderr, "POOL32 pc=%08X address=%08X value=%08X\n",
                     pc, address, value);
    }
    if (NWII_CACHED_GETENV("NWIIU_MATRIX_TRACE") != nullptr &&
        overlaps_matrix_trace(address, 4)) {
        std::fprintf(stderr, "MATRIX32 pc=%08X address=%08X value=%08X\n",
                     pc, address, value);
    }
    if ((address & (kPageSize - 1)) + 4 <= kPageSize) {
        auto* bytes = page(address);
        bytes[0] = static_cast<uint8_t>(value >> 24);
        bytes[1] = static_cast<uint8_t>(value >> 16);
        bytes[2] = static_cast<uint8_t>(value >> 8);
        bytes[3] = static_cast<uint8_t>(value);
        return;
    }

    for (uint32_t index = 0; index < 4; ++index) {
        page(address + index)[0] =
            static_cast<uint8_t>(value >> (24 - index * 8));
    }
}

void GuestMemory::write64_slow(uint32_t address, uint64_t value, uint32_t pc) {
    trace_sync_write(address, 8, value, pc);
    if (external()) {
        callbacks_.write64(callbacks_.context, address, value);
        return;
    }
    check(address, 8, pc, MemoryAccess::write);
    if (mem_trace_enabled()) {
        trace_color_table_write(address, 8, pc);
        trace_common_bfres_write(address, 8, value, pc);
    }
    if (NWII_CACHED_GETENV("NWIIU_POOL_TRACE") != nullptr &&
        ((address <= 0x39DE6FE0u && 0x39DE6FE0u - address < 8) ||
         (address <= 0x39DE7000u && 0x39DE7000u - address < 8))) {
        std::fprintf(stderr, "POOL64 pc=%08X address=%08X value=%016llX\n",
                     pc, address, static_cast<unsigned long long>(value));
    }
    if (NWII_CACHED_GETENV("NWIIU_MATRIX_TRACE") != nullptr &&
        overlaps_matrix_trace(address, 8)) {
        std::fprintf(stderr, "MATRIX64 pc=%08X address=%08X value=%016llX\n",
                     pc, address, static_cast<unsigned long long>(value));
    }
    if ((address & (kPageSize - 1)) + 8 <= kPageSize) {
        auto* bytes = page(address);
        for (uint32_t index = 0; index < 8; ++index) {
            bytes[index] = static_cast<uint8_t>(value >> (56 - index * 8));
        }
        return;
    }

    for (uint32_t index = 0; index < 8; ++index) {
        page(address + index)[0] =
            static_cast<uint8_t>(value >> (56 - index * 8));
    }
}

void GuestMemory::read_bytes(uint32_t address, std::span<uint8_t> output,
                             uint32_t pc) const {
    if (flat_base_ != nullptr) {
        std::memcpy(output.data(), flat_base_ + address, output.size());
        return;
    }
    if (external()) {
        callbacks_.read_bytes(callbacks_.context, address, output.data(),
                              static_cast<uint32_t>(output.size()));
        return;
    }
    validate_range(address, static_cast<uint32_t>(output.size()), pc,
                   MemoryAccess::read);
    if (arena_ != nullptr) {
        if (!output.empty()) {
            std::memcpy(output.data(), arena_ + kAttrBytes + address,
                        output.size());
        }
        return;
    }
    for (std::size_t copied = 0; copied < output.size();) {
        const uint32_t current = address + static_cast<uint32_t>(copied);
        const auto count = std::min<std::size_t>(
            output.size() - copied, kPageSize - (current & (kPageSize - 1)));
        const auto* source = page(current);
        if (source == nullptr) {
            std::fill_n(output.data() + copied, count, uint8_t{});
        } else {
            std::memcpy(output.data() + copied, source, count);
        }
        copied += count;
    }
}

void GuestMemory::write_bytes(uint32_t address,
                              std::span<const uint8_t> input, uint32_t pc) {
    if (flat_base_ != nullptr) {
        std::memcpy(mutable_flat() + address, input.data(), input.size());
        return;
    }
    if (external()) {
        callbacks_.write_bytes(callbacks_.context, address, input.data(),
                               static_cast<uint32_t>(input.size()));
        return;
    }
    validate_range(address, static_cast<uint32_t>(input.size()), pc,
                   MemoryAccess::write);
    trace_color_table_write(address, input.size(), pc);
    if (NWII_CACHED_GETENV("NWIIU_POOL_TRACE") != nullptr &&
        ((address <= 0x39DE6FE0u &&
          0x39DE6FE0u - address < input.size()) ||
         (address <= 0x39DE7000u &&
          0x39DE7000u - address < input.size()))) {
        std::fprintf(stderr, "POOLBYTES pc=%08X address=%08X size=%zu\n",
                     pc, address, input.size());
    }
    if (NWII_CACHED_GETENV("NWIIU_MATRIX_TRACE") != nullptr &&
        overlaps_matrix_trace(address, input.size())) {
        std::fprintf(stderr, "MATRIXBYTES pc=%08X address=%08X size=%zu\n",
                     pc, address, input.size());
    }
    if (arena_ != nullptr) {
        if (!input.empty()) {
            mark_written(address, static_cast<uint32_t>(input.size()));
            std::memcpy(arena_ + kAttrBytes + address, input.data(),
                        input.size());
        }
        return;
    }
    for (std::size_t copied = 0; copied < input.size();) {
        const uint32_t current = address + static_cast<uint32_t>(copied);
        const auto count = std::min<std::size_t>(
            input.size() - copied, kPageSize - (current & (kPageSize - 1)));
        std::memcpy(page(current), input.data() + copied, count);
        copied += count;
    }
}

bool GuestMemory::move_bytes(uint32_t destination, uint32_t source,
                             uint32_t count, uint32_t pc) {
    if (arena_ == nullptr || flat_base_ != nullptr || external() || trace_on_) {
        return false;
    }
    validate_range(source, count, pc, MemoryAccess::read);
    validate_range(destination, count, pc, MemoryAccess::write);
    if (count != 0) {
        mark_written(destination, count);
        std::memmove(arena_ + kAttrBytes + destination,
                     arena_ + kAttrBytes + source, count);
    }
    return true;
}

bool GuestMemory::write_bytes_bulk(uint32_t address,
                                   std::span<const uint8_t> input, uint32_t pc) {
    if (arena_ == nullptr || flat_base_ != nullptr || external() || trace_on_ ||
        uint64_t{address} + input.size() > (uint64_t{1} << 32)) {
        return false;
    }
    if (input.empty()) {
        return true;
    }
    try {
        validate_range(address, static_cast<uint32_t>(input.size()), pc,
                       MemoryAccess::write);
    } catch (const GuestFault&) {
        return false;  // the byte loop reproduces the partial write + fault
    }
    mark_written(address, static_cast<uint32_t>(input.size()));
    std::memcpy(arena_ + kAttrBytes + address, input.data(), input.size());
    return true;
}

void GuestMemory::fill(uint32_t address, uint32_t size,
                       std::span<const uint8_t> pattern, uint32_t pc) {
    if (external()) {
        if (size != 0 && pattern.empty()) {
            throw std::invalid_argument("guest memory fill pattern is empty");
        }
        for (uint32_t index = 0; index < size; ++index) {
            callbacks_.write8(callbacks_.context, address + index,
                              pattern[index % pattern.size()]);
        }
        return;
    }
    if (size == 0) {
        return;
    }
    if (pattern.empty()) {
        throw std::invalid_argument("guest memory fill pattern is empty");
    }
    validate_range(address, size, pc, MemoryAccess::write);
    trace_color_table_write(address, size, pc);
    if (NWII_CACHED_GETENV("NWIIU_POOL_TRACE") != nullptr &&
        ((address <= 0x39DE6FE0u && 0x39DE6FE0u - address < size) ||
         (address <= 0x39DE7000u && 0x39DE7000u - address < size))) {
        std::fprintf(stderr, "POOLFILL pc=%08X address=%08X size=%u\n",
                     pc, address, size);
    }
    if (NWII_CACHED_GETENV("NWIIU_MATRIX_TRACE") != nullptr &&
        overlaps_matrix_trace(address, size)) {
        std::fprintf(stderr, "MATRIXFILL pc=%08X address=%08X size=%u\n",
                     pc, address, size);
    }
    if (arena_ != nullptr) {
        mark_written(address, size);
        uint8_t* destination = arena_ + kAttrBytes + address;
        fill_pattern(destination, size, pattern);
        return;
    }
    for (uint32_t written = 0; written < size;) {
        const uint32_t current = address + written;
        const uint32_t page_count =
            std::min(size - written, kPageSize - (current & (kPageSize - 1)));
        auto* destination = page(current);
        fill_pattern(destination, page_count, pattern, written % pattern.size());
        written += page_count;
    }
}

uint32_t GuestMemory::fetch32(uint32_t address) const {
    if (address % 4 != 0) {
        throw GuestFault("unaligned instruction fetch", address, 4, address,
                         MemoryAccess::execute);
    }
    if (external()) {
        return callbacks_.read32(callbacks_.context, address);
    }
    check(address, 4, address, MemoryAccess::execute);
    const auto* bytes = page(address);
    if (bytes == nullptr) {
        return 0;
    }
    return static_cast<uint32_t>(bytes[0]) << 24 |
           static_cast<uint32_t>(bytes[1]) << 16 |
           static_cast<uint32_t>(bytes[2]) << 8 | bytes[3];
}

void GuestMemory::patch16(uint32_t address, uint16_t value) {
    if (external()) {
        callbacks_.write16(callbacks_.context, address, value);
        return;
    }
    check(address, 2, 0, MemoryAccess::write, false);
    if ((address & (kPageSize - 1)) + 2 <= kPageSize) {
        auto* bytes = page(address);
        bytes[0] = static_cast<uint8_t>(value >> 8);
        bytes[1] = static_cast<uint8_t>(value);
        return;
    }

    for (uint32_t index = 0; index < 2; ++index) {
        page(address + index)[0] =
            static_cast<uint8_t>(value >> (8 - index * 8));
    }
}

void GuestMemory::patch32(uint32_t address, uint32_t value) {
    if (external()) {
        callbacks_.write32(callbacks_.context, address, value);
        return;
    }
    check(address, 4, 0, MemoryAccess::write, false);
    if ((address & (kPageSize - 1)) + 4 <= kPageSize) {
        auto* bytes = page(address);
        bytes[0] = static_cast<uint8_t>(value >> 24);
        bytes[1] = static_cast<uint8_t>(value >> 16);
        bytes[2] = static_cast<uint8_t>(value >> 8);
        bytes[3] = static_cast<uint8_t>(value);
        return;
    }

    for (uint32_t index = 0; index < 4; ++index) {
        page(address + index)[0] =
            static_cast<uint8_t>(value >> (24 - index * 8));
    }
}
}

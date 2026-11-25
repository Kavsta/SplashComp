// pmharden: zero-copy / bulk guest-memory readers (visit_bytes, flat_span,
// raw_load64, read_bytes) on paged, flat and callback-backed memory. Synthetic
// bytes only.
#include "runtime/memory.h"
#include "test_support.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {
using nwii::runtime::GuestFault;
using nwii::runtime::GuestMemory;
using nwii::runtime::GuestMemoryCallbacks;

GuestMemoryCallbacks stub_callbacks(void* ctx) {
    GuestMemoryCallbacks cb{};
    cb.context = ctx;
    cb.read8 = [](void*, uint32_t) -> uint8_t { return 0; };
    cb.read16 = [](void*, uint32_t) -> uint16_t { return 0; };
    cb.read32 = [](void*, uint32_t) -> uint32_t { return 0; };
    cb.read64 = [](void*, uint32_t) -> uint64_t { return 0; };
    cb.write8 = [](void*, uint32_t, uint8_t) {};
    cb.write16 = [](void*, uint32_t, uint16_t) {};
    cb.write32 = [](void*, uint32_t, uint32_t) {};
    cb.write64 = [](void*, uint32_t, uint64_t) {};
    cb.read_bytes = [](void*, uint32_t, uint8_t*, uint32_t) {};
    cb.write_bytes = [](void*, uint32_t, const uint8_t*, uint32_t) {};
    return cb;
}

std::vector<uint8_t> collect(const GuestMemory& m, uint32_t at, uint64_t n,
                             bool* ok = nullptr, size_t* chunks = nullptr) {
    std::vector<uint8_t> out;
    size_t c = 0;
    const bool r = m.visit_bytes(at, n, 0, [&](const uint8_t* p, size_t len) {
        out.insert(out.end(), p, p + len);
        ++c;
    });
    if (ok) *ok = r;
    if (chunks) *chunks = c;
    return out;
}

void fill(GuestMemory& m, uint32_t at, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i)
        m.write8(at + i, static_cast<uint8_t>(i * 7 + 3), 0);
}

void test_paged_visit_matches_read_bytes() {
    GuestMemory m;
    m.map(0x10000, 0x4000, {true, true, false});
    fill(m, 0x10000, 0x4000);
    for (auto [at, n] : {std::pair<uint32_t, uint64_t>{0x10000, 0x4000},
                         {0x10ff0, 0x30},      // straddles one page boundary
                         {0x10fff, 1},         // last byte of a page
                         {0x11000, 0x1000},    // exactly one page
                         {0x10800, 0x2800},    // crosses three boundaries
                         {0x10123, 5}}) {      // inside one page
        bool ok = false;
        size_t chunks = 0;
        const auto got = collect(m, at, n, &ok, &chunks);
        std::vector<uint8_t> ref(n);
        m.read_bytes(at, ref, 0);
        test::require(ok, "visit_bytes succeeds on paged memory");
        test::require(got == ref, "visit_bytes bytes == read_bytes bytes");
        const uint64_t first = std::min<uint64_t>(n, 0x1000 - (at & 0xfff));
        const uint64_t expect_chunks = 1 + (n - first + 0xfff) / 0x1000;
        test::require(chunks == expect_chunks, "one chunk per page, in address order");
    }
}

void test_zero_length_and_wrap() {
    GuestMemory m;
    m.map(0x10000, 0x1000, {true, true, false});
    bool ok = false;
    size_t chunks = 0;
    collect(m, 0x10000, 0, &ok, &chunks);
    test::require(ok && chunks == 0, "empty range visits nothing and succeeds");
    // a range running past the 4 GiB end is refused without calling fn
    collect(m, 0xFFFFF000u, 0x2000, &ok, &chunks);
    test::require(!ok && chunks == 0, "address-space wrap refused, fn never called");
    collect(m, 0xFFFFFFFFu, 2, &ok, &chunks);
    test::require(!ok && chunks == 0, "two bytes at the last address refused");
}

void test_unmapped_faults_like_read_bytes() {
    GuestMemory m;
    m.map(0x10000, 0x1000, {true, true, false});
    size_t calls = 0;
    bool threw = false;
    try {
        m.visit_bytes(0x10800, 0x1000, 0x1234, [&](const uint8_t*, size_t) { ++calls; });
    } catch (const GuestFault& f) {
        threw = true;
        test::require(f.pc == 0x1234, "fault carries the caller pc");
    }
    test::require(threw && calls == 0, "range running into unmapped memory faults before any callback");
    threw = false;
    try {
        std::vector<uint8_t> tmp(0x1000);
        m.read_bytes(0x10800, tmp, 0);
    } catch (const GuestFault&) {
        threw = true;
    }
    test::require(threw, "read_bytes faults on the same range");
}

void test_untouched_mapped_pages_read_as_zero() {
    GuestMemory m;
    m.map(0x20000, 0x3000, {true, true, false});
    m.write8(0x21000, 0xAA, 0);  // only the middle page is ever written
    const auto got = collect(m, 0x20000, 0x3000);
    test::require(got.size() == 0x3000, "full length visited");
    size_t nonzero = 0;
    for (size_t i = 0; i < got.size(); ++i) nonzero += got[i] != 0;
    test::require(nonzero == 1 && got[0x1000] == 0xAA, "unwritten pages visit as zeros");
}

void test_raw_load64_and_flat_span() {
    GuestMemory m;
    m.map(0x30000, 0x2000, {true, true, false});
    fill(m, 0x30000, 0x2000);
    for (uint32_t at : {0x30000u, 0x30001u, 0x30ffcu, 0x30ffdu, 0x31ff8u}) {
        uint64_t v = m.raw_load64(at);
        uint8_t b[8];
        std::memcpy(b, &v, 8);
        for (uint32_t i = 0; i < 8; ++i)
            test::require(b[i] == m.read8(at + i, 0), "raw_load64 = 8 raw guest bytes (page crossing included)");
    }
    test::require(m.flat_span(0x30000, 16) == nullptr, "no flat view on paged memory");
}

void test_flat_mapping_views() {
    std::array<uint8_t, 64> storage{};
    for (size_t i = 0; i < storage.size(); ++i) storage[i] = static_cast<uint8_t>(0x40 + i);
    GuestMemoryCallbacks cb = stub_callbacks(nullptr);
    cb.flat_base = storage.data();
    cb.flat_size = uint64_t{1} << 32;
    GuestMemory m(cb);
    bool ok = false;
    size_t chunks = 0;
    const auto got = collect(m, 8, 16, &ok, &chunks);
    test::require(ok && chunks == 1 && got.size() == 16 && got[0] == 0x48, "flat mapping visits one chunk");
    test::require(m.flat_span(8, 16) == storage.data() + 8, "flat_span points into the mapping");
    test::require(m.flat_span(0xFFFFFFF0u, 0x20) == nullptr, "flat_span refuses a wrapping range");
    uint64_t v = m.raw_load64(4);
    test::require(std::memcmp(&v, storage.data() + 4, 8) == 0, "raw_load64 on flat memory");
}

void test_callback_backed_memory_declines() {
    struct Ctx { std::array<uint8_t, 32> b{}; } ctx;
    GuestMemoryCallbacks cb = stub_callbacks(&ctx);
    GuestMemory m(cb);
    bool ok = true;
    size_t chunks = 0;
    collect(m, 0, 8, &ok, &chunks);
    test::require(!ok && chunks == 0, "callback-backed memory returns false without calling fn (caller falls back)");
}
}  // namespace

int main() {
    test_paged_visit_matches_read_bytes();
    test_zero_length_and_wrap();
    test_unmapped_faults_like_read_bytes();
    test_untouched_mapped_pages_read_as_zero();
    test_raw_load64_and_flat_span();
    test_flat_mapping_views();
    test_callback_backed_memory_declines();
    return 0;
}

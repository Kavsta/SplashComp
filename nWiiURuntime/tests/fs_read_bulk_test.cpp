// hitches (2026-12-06) NWIIU_FS_READ_BULK (runtime/fs_read_bulk.h,
// GuestMemory::write_bytes_bulk) on synthetic data: the bulk copy leaves the
// same guest bytes and resident pages as the write8 loop, a range that would
// fault takes the byte loop (same prefix written, same fault), memory without
// an arena or with a trace env falls back, and the chunked stream reader
// returns the same bytes and short-read count with 4 KiB and 1 MiB chunks.
#include "runtime/fs_read_bulk.h"
#include "runtime/memory.h"
#include "test_support.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {
using nwii::runtime::GmemMode;
using nwii::runtime::GuestFault;
using nwii::runtime::GuestMemory;
namespace fsbulk = nwii::runtime::fsbulk;

constexpr uint32_t kBase = 0x30000000;
constexpr uint32_t kSize = 0x00600000;  // 6 MiB writable

std::vector<uint8_t> random_bytes(size_t n, uint32_t seed) {
    std::mt19937 rng(seed);
    std::vector<uint8_t> v(n);
    for (auto& b : v) b = static_cast<uint8_t>(rng());
    return v;
}
std::vector<uint8_t> guest(GuestMemory& m, uint32_t at, uint32_t n) {
    std::vector<uint8_t> out(n);
    m.read_bytes(at, out, 0);
    return out;
}
// Copy, catching a fault; returns the fault address (if any).
std::optional<uint32_t> copy(GuestMemory& m, uint32_t dest, const std::vector<uint8_t>& data,
                             bool bulk) {
    try {
        fsbulk::copy_to_guest(m, dest, data.data(), data.size(), 0x02001234, bulk);
    } catch (const GuestFault& f) {
        return f.address;
    }
    return std::nullopt;
}

void test_same_bytes() {
    const auto data = random_bytes(3u << 20 | 123, 7);  // 3 MiB + an odd tail
    for (GmemMode mode : {GmemMode::legacy, GmemMode::arena, GmemMode::fast}) {
        GuestMemory loop(mode), bulk(mode);
        for (GuestMemory* m : {&loop, &bulk}) m->map(kBase, kSize, {true, true, false});
        const uint32_t dest = kBase + 0x1F3;  // unaligned, crosses pages
        test::require(!copy(loop, dest, data, false) && !copy(bulk, dest, data, true), "no fault");
        test::require(guest(loop, kBase, kSize) == guest(bulk, kBase, kSize),
                      "bulk = byte loop, whole region");
        test::require(loop.resident_bytes() == bulk.resident_bytes(), "same pages made resident");
    }
    GuestMemory arena(GmemMode::fast);
    arena.map(kBase, kSize, {true, true, false});
    test::require(arena.write_bytes_bulk(kBase, data, 0), "arena memory takes the bulk path");
    GuestMemory legacy(GmemMode::legacy);
    legacy.map(kBase, kSize, {true, true, false});
    test::require(!legacy.write_bytes_bulk(kBase, data, 0) && guest(legacy, kBase, 16) ==
                      std::vector<uint8_t>(16, 0),
                  "no arena: refused, nothing written");
}

void test_fault_keeps_partial_write() {
    // writable 64 KiB, then a read-only page: the copy runs into it
    const auto data = random_bytes(0x12000, 9);
    std::vector<std::optional<uint32_t>> faults;
    std::vector<std::vector<uint8_t>> images;
    for (bool bulk : {false, true}) {
        GuestMemory m(GmemMode::fast);
        m.map(kBase, 0x10000, {true, true, false});
        m.map(kBase + 0x10000, 0x10000, {true, false, false});
        faults.push_back(copy(m, kBase + 0x100, data, bulk));
        test::require(!m.write_bytes_bulk(kBase + 0x100, data, 0), "faulting range refused");
        images.push_back(guest(m, kBase, 0x20000));
    }
    test::require(faults[0] && faults[1] && *faults[0] == *faults[1] && *faults[0] == kBase + 0x10000,
                  "same fault address");
    test::require(images[0] == images[1], "same prefix written before the fault");
}

void test_trace_env_falls_back() {
    setenv("NWIIU_FS_TRACE", "1", 1);
    GuestMemory traced(GmemMode::fast);
    unsetenv("NWIIU_FS_TRACE");
    traced.map(kBase, kSize, {true, true, false});
    const auto data = random_bytes(5000, 3);
    test::require(!traced.write_bytes_bulk(kBase, data, 0), "trace env: refused");
    test::require(!copy(traced, kBase, data, true) && guest(traced, kBase, 5000) == data,
                  "byte loop still writes the bytes");
}

void test_stream_chunks() {
    const auto data = random_bytes(2'500'000, 5);
    const std::string text(data.begin(), data.end());
    for (uint64_t want : {uint64_t{0}, uint64_t{1}, uint64_t{4096}, uint64_t{1'000'000},
                          uint64_t{2'500'000}, uint64_t{3'000'000}}) {
        std::vector<std::vector<uint8_t>> got;
        std::vector<uint64_t> counts;
        for (size_t chunk : {fsbulk::kLegacyChunk, fsbulk::kBulkChunk}) {
            std::istringstream in(text);
            in.seekg(17);
            std::vector<uint8_t> out(static_cast<size_t>(want), 0xEE);
            const uint64_t n = fsbulk::read_stream(in, want, chunk,
                                                   [&](const uint8_t* p, size_t len, uint64_t off) {
                                                       std::copy(p, p + len, out.begin() + off);
                                                   });
            got.push_back(out);
            counts.push_back(n);
        }
        const uint64_t expect = std::min<uint64_t>(want, data.size() - 17);
        test::require(counts[0] == expect && counts[1] == expect, "same transfer count (short read at EOF)");
        test::require(got[0] == got[1], "same bytes");
        test::require(std::equal(got[1].begin(), got[1].begin() + static_cast<long>(expect),
                                 data.begin() + 17),
                      "bytes from the position");
    }
}

void test_env() {
    test::require(fsbulk::parse("1") && !fsbulk::parse("0") && !fsbulk::parse(nullptr) &&
                      !fsbulk::parse("") && !fsbulk::parse("11"),
                  "only 1 = on");
    fsbulk::override_mode() = 1;
    test::require(fsbulk::on(), "override on");
    fsbulk::override_mode() = 0;
    test::require(!fsbulk::on(), "override off");
    fsbulk::override_mode() = -1;
}
}  // namespace

int main() {
    test_same_bytes();
    test_fault_keeps_partial_write();
    test_trace_env_falls_back();
    test_stream_chunks();
    test_env();
    return 0;
}

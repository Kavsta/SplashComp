#pragma once

// hitches (2026-12-06) NWIIU_FS_READ_BULK=1 (default off): FSReadFile and
// FSReadFileWithPos copy a read into guest memory with one validated memcpy
// per 1 MiB chunk (GuestMemory::write_bytes_bulk) instead of a checked write8
// per byte from 4 KiB stream reads. The game reads whole resource archives in
// one call (up to ~12.8 MB on the Color Splash routes), and the byte loop costs
// ~2.5 ns per byte on the cooperative guest host thread: a 23-41 ms frame at
// the post-load resource read (swap ~1264 on the prisma and warp routes).
// Same bytes, same destination, same transfer count and short-read rule;
// memory without an arena, a memory trace env, or a range that would fault
// takes the byte loop (same partial write and fault as before).

#include "runtime/memory.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <istream>
#include <span>
#include <vector>

namespace nwii::runtime::fsbulk {

inline constexpr size_t kLegacyChunk = 4096;
inline constexpr size_t kBulkChunk = size_t{1} << 20;

inline bool parse(const char* v) { return v != nullptr && v[0] == '1' && v[1] == '\0'; }
// Tests: -1 = environment, 0/1 = forced.
inline int& override_mode() {
    static int v = -1;
    return v;
}
inline bool on() {
    if (override_mode() >= 0) return override_mode() == 1;
    static const bool v = parse(std::getenv("NWIIU_FS_READ_BULK"));
    return v;
}

// Chunks copied by the bulk path so far (tests / diagnostics).
inline std::atomic<uint64_t>& bulk_chunks() {
    static std::atomic<uint64_t> v{0};
    return v;
}

// `n` bytes of `data` to guest `dest`: bulk when allowed and the whole range
// is writable, else the byte loop.
inline void copy_to_guest(GuestMemory& memory, uint32_t dest, const uint8_t* data, size_t n,
                          uint32_t pc, bool bulk) {
    if (bulk && memory.write_bytes_bulk(dest, std::span<const uint8_t>(data, n), pc)) {
        bulk_chunks().fetch_add(1, std::memory_order_relaxed);
        return;
    }
    for (size_t i = 0; i < n; ++i) {
        memory.write8(dest + static_cast<uint32_t>(i), data[i], pc);
    }
}

// Reads up to `total` bytes from the stream's current position in chunks of
// `chunk`, handing each to sink(data, bytes, offset); stops after a short read
// (end of file), like the 4 KiB loop it replaces. Returns the bytes read.
template <class Sink>
uint64_t read_stream(std::istream& in, uint64_t total, size_t chunk, Sink&& sink) {
    std::vector<char> buffer(static_cast<size_t>(std::min<uint64_t>(chunk, total)));
    uint64_t transferred = 0;
    while (transferred < total) {
        const auto amount = static_cast<std::streamsize>(
            std::min<uint64_t>(buffer.size(), total - transferred));
        in.read(buffer.data(), amount);
        const auto read = in.gcount();
        sink(reinterpret_cast<const uint8_t*>(buffer.data()), static_cast<size_t>(read),
             transferred);
        transferred += static_cast<uint64_t>(read);
        if (read != amount) break;
    }
    return transferred;
}

}  // namespace nwii::runtime::fsbulk

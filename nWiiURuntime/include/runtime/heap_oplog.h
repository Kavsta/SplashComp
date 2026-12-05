#pragma once

// heapscan NWIIU_HEAP_OPLOG=<path> (diagnostic, default off): binary log of every
// expanded-heap operation (create / destroy / alloc / free / resize) with its
// arguments, result, host wall ns and the free / used list sizes, so a run's
// heap traffic can be sized and replayed offline against the allocator. The
// current swap number comes from the renderer's fps tick (oplog::set_swap).
// Never in a speed measurement.

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>

namespace nwii::runtime::oplog {

enum class Op : uint8_t { create = 1, destroy = 2, alloc = 3, free = 4, resize = 5 };

#pragma pack(push, 1)
struct Record {
    uint32_t swap;
    uint8_t op;
    uint8_t pad[3];
    uint32_t handle;
    uint32_t a;       // create: base, alloc: size, free/resize: address
    uint32_t b;       // create: size, alloc: alignment, resize: new size
    uint32_t c;       // create: flags
    uint32_t result;  // create: handle, alloc: address, resize: size
    uint32_t ns;      // host wall ns of the operation (log write excluded)
    uint32_t free_n;  // free blocks after the operation
    uint32_t used_n;  // allocated blocks after the operation
    uint32_t steps;   // alloc: free blocks examined
};
#pragma pack(pop)
static_assert(sizeof(Record) == 44);

inline std::atomic<uint32_t>& swap_counter() {
    static std::atomic<uint32_t> v{0};
    return v;
}
inline void set_swap(uint32_t swap) {
    swap_counter().store(swap, std::memory_order_relaxed);
}

struct Log {
    std::FILE* file{};
    std::mutex mutex;
};
inline Log* log() {
    static Log* l = [] () -> Log* {
        const char* path = std::getenv("NWIIU_HEAP_OPLOG");
        if (path == nullptr || path[0] == '\0') return nullptr;
        auto* out = new Log;
        out->file = std::fopen(path, "wb");
        if (out->file == nullptr) {
            std::fprintf(stderr, "HEAP-OPLOG cannot open %s\n", path);
            delete out;
            return nullptr;
        }
        std::setvbuf(out->file, nullptr, _IOFBF, 1 << 20);
        std::fprintf(stderr, "HEAP-OPLOG on file=%s\n", path);
        return out;
    }();
    return l;
}
inline bool on() { return log() != nullptr; }
inline void write(Record r) {
    Log* l = log();
    if (l == nullptr) return;
    r.swap = swap_counter().load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(l->mutex);
    std::fwrite(&r, sizeof r, 1, l->file);
}
inline void flush() {
    if (Log* l = log()) {
        std::lock_guard<std::mutex> lock(l->mutex);
        std::fflush(l->file);
    }
}

}  // namespace nwii::runtime::oplog

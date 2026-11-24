#pragma once

// Flight recorder (NWIIU_FLIGHTREC). Port of the Kyty flight recorder design:
// every recording thread owns a ring of fixed 48-byte binary records
// (timestamp, swap, event id, 4 x u64); one writer per ring, no locks, no
// formatting, no I/O on the hot path. Rings are written to a file only when
// asked (exit, trigger swap, first GPU fallback, SIGINFO, crash/abort/term).
// A dump holds addresses, ids, sizes and hashes only, never game bytes.
//
//   NWIIU_FLIGHTREC=0|1|2        unset/0 = off; 1 = light (low-rate events);
//                                2 = verbose (+ every draw and GX2 call)
//   NWIIU_FLIGHTREC_DIR=<dir>    output folder (default ./flightrec)
//   NWIIU_FLIGHTREC_N=<records>  per-thread ring size, rounded up to a power
//                                of two (default 16384 light / 65536 verbose)
//   NWIIU_FLIGHTREC_TRIGGER=<swap>[,<swap>..]  dump when a swap is reached
//   NWIIU_FLIGHTREC_MAXDUMPS=<n> default 8
// Decoder: tools/flightrec_decode.py.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nwii::runtime::flightrec {

// Event ids (tools/flightrec_decode.py mirrors them; append only).
enum Ev : uint16_t {
    EvNone = 0,
    EvSwap,        // a0 swap index, a1 draw count so far
    EvDraw,        // verbose: a0 vs, a1 ps, a2 fs, a3 mode<<48|count&0xFFFF<<32|colour0 image address
    EvGx2Call,     // verbose: a0 name hash, a1..a3 = r3..r5
    EvImportCall,  // light: a0 name hash, a1..a3 = r3..r5 (h264 etc.)
    EvDlRecord,    // a0 display list address, a1 used bytes, a2 capacity
    EvDlReplayBegin,  // a0 display list address, a1 size
    EvDlReplayEnd,    // a0 display list address, a1 commands replayed
    EvTexture,     // a0 image address, a1 w<<32|h, a2 format, a3 kind (1 upload, 2 refresh; verbose: render target sampled 3 bound, 4 GPU copy, 5 CPU download)
    EvFallback,    // a0 reason hash, a1 draw count
    EvTrigger,     // a0 dump number
    EvNote,        // free form
    EvMovie,       // a0 serial, a1 kind (1 publish, 2 direct present, 3 substituted upload, 4 session fallback, 5 frame not in store), a2 swap
    EvCount
};

struct Record {
    uint64_t t;      // nanoseconds, steady clock
    uint32_t swap;   // swaps seen so far
    uint16_t ev;
    uint8_t tid;     // ring index
    uint8_t flags;
    uint64_t a[4];
};
static_assert(sizeof(Record) == 48);

struct Ring {
    Record* rec{};
    uint64_t mask{};
    std::atomic<uint64_t> head{0};
    uint64_t os_tid{};
    uint32_t index{};
    uint32_t shared{};
    char name[32]{};
};

// ---- file format (little endian) ------------------------------------
struct FileHeader {
    char magic[8];  // "NWFLREC1"
    uint32_t version;
    uint32_t record_size;
    uint32_t rings;
    int32_t sig;
    int32_t pid;
    uint32_t swap;
    uint32_t dump;
    uint32_t level;
    uint64_t t_dump;
    char why[32];
};
struct RingHeader {
    uint32_t index;
    uint32_t shared;
    uint64_t os_tid;
    uint64_t capacity;
    uint64_t head;   // records ever written
    uint64_t count;  // records in the file
    char name[32];
};

// Self-contained recorder (the process-wide one is behind rec()/Rec()).
class Recorder {
public:
    // records_per_ring is rounded up to a power of two. Ring 0 is the shared
    // ring (atomic slot claim, usable from signal handlers).
    Recorder(uint64_t records_per_ring, uint32_t max_rings, uint32_t level);
    ~Recorder();
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;

    // A new single-writer ring, or nullptr when the cap is reached.
    Ring* new_ring(const char* name) noexcept;
    void record(Ring* ring, uint16_t ev, uint64_t a0, uint64_t a1, uint64_t a2,
                uint64_t a3, uint8_t flags = 0) noexcept;
    void record_shared(uint16_t ev, uint64_t a0 = 0, uint64_t a1 = 0,
                       uint64_t a2 = 0, uint64_t a3 = 0) noexcept;
    void set_swap(uint32_t swap) noexcept {
        swap_.store(swap, std::memory_order_relaxed);
    }
    uint32_t swap() const noexcept {
        return swap_.load(std::memory_order_relaxed);
    }
    uint32_t level() const noexcept { return level_; }
    uint64_t capacity() const noexcept { return capacity_; }
    // Async-signal-safe (open/write only). Returns false on I/O failure.
    bool dump(const char* path, const char* why, int sig) const noexcept;

private:
    Ring* rings_{};
    std::atomic<uint32_t> ring_count_{1};
    uint32_t max_rings_{};
    uint64_t capacity_{};
    uint32_t level_{};
    std::atomic<uint32_t> swap_{0};
    std::atomic<uint32_t> dumps_{0};

public:
    uint32_t take_dump_number() noexcept {
        return dumps_.fetch_add(1, std::memory_order_relaxed);
    }
};

// Swap triggers: fires once per listed swap, the first time it is reached.
class SwapTriggers {
public:
    void parse(const char* text);
    // True when `swap` reaches a listed value that has not fired yet.
    bool take(uint32_t swap);
    size_t size() const { return values_.size(); }

private:
    std::vector<uint32_t> values_;
    std::vector<bool> fired_;
};

// ---- reader (tests, tools) ------------------------------------------
struct RingData {
    RingHeader header{};
    std::vector<Record> records;  // oldest first
};
struct DumpFile {
    FileHeader header{};
    std::vector<RingData> rings;
};
bool read_dump(const std::string& path, DumpFile& out);

// 64-bit FNV-1a of a C string (names are recorded as hashes only).
uint64_t hash_str(const char* text) noexcept;

// ---- process-wide recorder ------------------------------------------
namespace detail {
inline std::atomic<int> g_level{-1};
bool init() noexcept;
Ring* thread_ring() noexcept;
void record(Ring* ring, uint16_t ev, uint64_t a0, uint64_t a1, uint64_t a2,
            uint64_t a3, uint8_t flags) noexcept;
}  // namespace detail

// 0 = off, 1 = light, 2 = verbose. Reads the environment once.
[[nodiscard]] inline int level() noexcept {
    const int value = detail::g_level.load(std::memory_order_relaxed);
    if (value >= 0) [[likely]] {
        return value;
    }
    detail::init();
    return detail::g_level.load(std::memory_order_relaxed);
}
[[nodiscard]] inline bool on() noexcept { return level() != 0; }
[[nodiscard]] inline bool verbose() noexcept { return level() >= 2; }

// Records on this thread's ring (no-op when off).
inline void rec(uint16_t ev, uint64_t a0 = 0, uint64_t a1 = 0, uint64_t a2 = 0,
                uint64_t a3 = 0, uint8_t flags = 0) noexcept {
    if (!on()) [[likely]] {
        return;
    }
    detail::record(nullptr, ev, a0, a1, a2, a3, flags);
}
// As rec(), verbose mode only.
inline void rec_verbose(uint16_t ev, uint64_t a0 = 0, uint64_t a1 = 0,
                        uint64_t a2 = 0, uint64_t a3 = 0) noexcept {
    if (!verbose()) [[likely]] {
        return;
    }
    detail::record(nullptr, ev, a0, a1, a2, a3, 0);
}

// A swap happened: advances the swap counter, records EvSwap, fires swap
// triggers.
void note_swap(uint64_t draws) noexcept;
// A GPU draw fell back to the slow path; the first one dumps.
void note_fallback(const char* reason, uint64_t draws) noexcept;
// Writes a dump now (rate limited by NWIIU_FLIGHTREC_MAXDUMPS).
void trigger(const char* why) noexcept;

}  // namespace nwii::runtime::flightrec

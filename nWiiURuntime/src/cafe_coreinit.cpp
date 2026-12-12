#include "runtime/cafe_coreinit.h"
#include "runtime/env_cache.h"
#include "runtime/frame_cost.h"
#include "runtime/heap_oplog.h"

#include "runtime/cafe_runtime.h"
#include "runtime/cafe_swkbd.h"
#include "runtime/machine.h"

#include <algorithm>
#include <atomic>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <fstream>
#include <stdexcept>
#include <iterator>
#include <set>
#include <string>

namespace nwii::runtime {
namespace {
constexpr uint32_t kErreulaHandle = 0x45525245;
constexpr uint32_t kSwkbdHandle = 0x53574B42;
constexpr uint32_t kErreulaStub = 0xC1000000;
constexpr uint32_t kOSExitThreadStub = 0xC1000004;
constexpr uint32_t kYaz0Decompress = 0x0275F480;

// pmspike2 NWIIU_MEMCPY_FAST=1: memcpy / memmove / OSBlockMove copy guest to
// guest in place (GuestMemory::move_bytes) instead of a zero-filled 4 KiB
// bounce buffer (memcpy / memmove) or per-byte read8/write8 (OSBlockMove).
// Same bytes (memmove semantics, which the old paths had for every overlap
// they handled), same faults; memories without an arena keep the old path.
bool memcpy_fast_on() {
    static const bool on = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_MEMCPY_FAST");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return on;
}

// Opt-in queue provenance, including the original LR before an HLE reschedule.
// Use 1 for all queues, movie for queues used by Mp4 threads, or a hex address.
void trace_message_queue(GuestMemory& memory, Machine& machine,
                         const CPUContext& cpu, const char* event,
                         uint32_t queue, uint32_t message, uint32_t flags,
                         uint32_t used, uint32_t size, bool has_message) {
    static const char* setting = NWII_CACHED_GETENV("NWIIU_MESSAGE_QUEUE_TRACE");
    if (setting == nullptr) return;
    static const bool movie_only = std::string(setting) == "movie";
    static const uint32_t filter = std::string(setting) == "1"
        ? 0 : static_cast<uint32_t>(std::strtoul(setting, nullptr, 16));
    if (filter != 0 && filter != queue) return;
    const uint32_t thread = machine.current_thread_address();
    std::string name;
    try {
        const uint32_t pointer = memory.read32(thread + abi::kOsThreadNameOffset, cpu.pc);
        if (pointer != 0) {
            for (uint32_t i = 0; i < 64; ++i) {
                const char c = static_cast<char>(memory.read8(pointer + i, cpu.pc));
                if (c == 0) break;
                name.push_back(c);
            }
        }
    } catch (const GuestFault&) {
        name = "unreadable";
    }
    if (name == "Mp4 Core Thread" || name == "Mp4 Audio Thread")
        machine.watch_movie_thread();
    // Queue handlers run under the scheduler/HLE gate, including host-thread mode.
    static std::set<uint32_t> movie_queues;
    if (movie_only) {
        if (name.starts_with("Mp4")) movie_queues.insert(queue);
        if (!movie_queues.contains(queue)) return;
    }
    static std::atomic<uint32_t> count{};
    const uint32_t index = count.fetch_add(1, std::memory_order_relaxed);
    if (index >= 100000) {
        if (index == 100000) std::fprintf(stderr, "MESSAGE-QUEUE trace limit reached\n");
        return;
    }
    std::array<uint32_t, 4> callers{};
    try {
        uint32_t stack = cpu.gpr[1];
        for (uint32_t i = 0; i < callers.size() && stack != 0; ++i) {
            // Cafe PPC linkage stores the caller's LR at old-SP + 4.
            const uint32_t previous = memory.read32(stack, cpu.pc);
            if (previous <= stack) break;
            callers[i] = memory.read32(previous + 4, cpu.pc);
            stack = previous;
        }
    } catch (const GuestFault&) {
        // Some leaf/borrowed contexts do not have a walkable guest stack.
    }
    std::array<uint32_t, 4> words{};
    if (has_message) {
        for (uint32_t i = 0; i < words.size(); ++i)
            words[i] = memory.read32(message + i * 4, cpu.pc);
    }
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    std::fprintf(stderr,
                 "MESSAGE-QUEUE event=%s wall_ms=%llu ticks=%llu queue=%08X "
                 "thread=%08X name=\"%s\" priority=%d pc=%08X lr=%08X "
                 "flags=%u used=%u size=%u message=%08X words=%08X,%08X,%08X,%08X "
                 "callers=%08X,%08X,%08X,%08X\n",
                 event, static_cast<unsigned long long>(now),
                 static_cast<unsigned long long>(machine.coreinit().ticks()),
                 queue, thread, name.c_str(), machine.current_thread_priority(),
                 cpu.pc, cpu.lr, flags, used, size, message,
                 words[0], words[1], words[2], words[3],
                 callers[0], callers[1], callers[2], callers[3]);
}

template <size_t Size>
bool guest_string_equals(GuestMemory& memory, uint32_t address,
                         const char (&expected)[Size], uint32_t pc) {
    for (size_t index = 0; index < Size; ++index) {
        if (memory.read8(address + static_cast<uint32_t>(index), pc) !=
            static_cast<uint8_t>(expected[index])) {
            return false;
        }
    }
    return true;
}
} // namespace

CafeCoreinit::CafeCoreinit(
    ExecutionImage& image,
    std::optional<std::filesystem::path> shared_font)
    : image_(image), memory_(image.memory),
      frame_heaps_{{abi::kMem1Heap,
                    {abi::kMem1Heap, abi::kMem1Start, abi::kMem1End,
                     abi::kMem1Start, abi::kMem1End, 0}},
                   {abi::kFgHeap,
                    {abi::kFgHeap, abi::kFgStart, abi::kFgEnd,
                     abi::kFgStart, abi::kFgEnd, 0}}},
      expanded_heaps_{{abi::kMem2Heap,
                       {abi::kMem2Heap,
                        abi::kMem2Start,
                        abi::kMem2End,
                        {{abi::kMem2Start,
                          abi::kMem2End - abi::kMem2Start}},
                        {},
                        0,
                        false}}} {
    if (const char* abi_gate = std::getenv("NWIIU_WAIT_TIMEOUT_ABI");
        abi_gate != nullptr && abi_gate[0] != '\0') {
        pair_abi_ = std::string(abi_gate) != "0";
    }
    constexpr std::array ranges{
        std::pair{abi::kCafeSystemStart, abi::kCafeSystemEnd},
        std::pair{abi::kMem2Heap, abi::kMem2End},
        std::pair{abi::kFgHeap, abi::kFgEnd},
        std::pair{abi::kMem1Heap, abi::kMem1End},
    };
    try {
        for (const auto& [start, end] : ranges) {
            memory_.map(start, end - start, {true, true, false});
        }
  } catch (const std::runtime_error&) {
    throw;
}
    for (const auto& [handle, heap] : frame_heaps_) {
        abi::write_u32(memory_, handle, abi::kHeapTagOffset,
                       abi::kFrameHeapTag, 0);
        abi::write_u32(memory_, handle, abi::kHeapDataStartOffset, heap.start,
                       0);
        abi::write_u32(memory_, handle, abi::kHeapDataEndOffset, heap.end, 0);
        abi::write_u32(memory_, handle, abi::kHeapFlagsOffset, heap.flags, 0);
        mirror_frame(heap);
    }
    for (const auto& [handle, heap] : expanded_heaps_) {
        abi::write_u32(memory_, handle, abi::kHeapTagOffset,
                       abi::kExpandedHeapTag, 0);
        abi::write_u32(memory_, handle, abi::kHeapDataStartOffset, heap.start,
                       0);
        abi::write_u32(memory_, handle, abi::kHeapDataEndOffset, heap.end, 0);
        abi::write_u32(memory_, handle, abi::kHeapFlagsOffset, heap.flags, 0);
    }
    init_mutex(abi::kGhsMutex, 0);
    abi::write_u32(memory_, abi::kOsSystemInfo, 0, abi::kBusClockSpeed, 0);
    abi::write_u32(memory_, abi::kOsSystemInfo, 4, abi::kCoreClockSpeed, 0);
    abi::write_u64(memory_, abi::kOsSystemInfo, 8, 0, 0);
    abi::write_u32(memory_, abi::kOsSystemInfo, 0x10, 512 * 1024, 0);
    abi::write_u32(memory_, abi::kOsSystemInfo, 0x14, 2 * 1024 * 1024, 0);
    abi::write_u32(memory_, abi::kOsSystemInfo, 0x18, 512 * 1024, 0);
    abi::write_u32(memory_, abi::kOsSystemInfo, 0x1C, 5, 0);
    // coreinit data imports other than _iob (Cemu coreinit_GHS.cpp
    // PrepareGHSRuntime, coreinit.cpp): environ = NULL, __gh_FOPEN_MAX = 100
    // (u16, big endian), C++ exception hook pointers = NULL.
    for (const auto& [address, import] : image_.imports) {
        if (import.module != "coreinit") {
            continue;
        }
        if (import.symbol == "environ" ||
            import.symbol == "__cpp_exception_init_ptr" ||
            import.symbol == "__cpp_exception_cleanup_ptr") {
            memory_.patch32(address, 0);
        } else if (import.symbol == "__gh_FOPEN_MAX") {
            memory_.patch32(address, abi::kGhsIobCount << 16);
        }
    }
    for (const auto& [address, import] : image_.imports) {
        if (import.module == "coreinit" && import.symbol == "_iob") {
          // _iob needs three 16-byte entries of data-import space. Map only
// the words the image's own .dimport_coreinit section does not
// already cover, so a section that ends mid-array does not collide
// with itself: Wind Waker HD (0x90 bytes, _iob at +0x70) ends on an
// entry boundary, Twilight Princess HD (0x48 bytes, _iob at +0x40)
// ends in the middle of entry 0. Import sections are word aligned.
const uint32_t iob_bytes = 3 * abi::kGhsIobEntrySize;
uint32_t run_start = 0, run_bytes = 0;
for (uint32_t offset = 0; offset <= iob_bytes; offset += 4) {
    bool mapped = true;
    if (offset < iob_bytes) {
        try {
            memory_.validate_range(address + offset, 4, 0,
                                   MemoryAccess::write);
        } catch (const GuestFault&) {
            mapped = false;
        }
    }
    if (!mapped) {
        if (run_bytes == 0) run_start = address + offset;
        run_bytes += 4;
    } else if (run_bytes != 0) {
        memory_.map(run_start, run_bytes, {true, true, false});
        run_bytes = 0;
    }
}
memory_.patch32(address, abi::kGhsIob);
        }
    }
    if (shared_font) {
        std::ifstream input(*shared_font, std::ios::binary);
        if (!input) {
            throw std::invalid_argument("cannot open shared font: " +
                                        shared_font->string());
        }
        shared_font_.assign(std::istreambuf_iterator<char>{input},
                            std::istreambuf_iterator<char>{});
        if (shared_font_.empty() ||
            shared_font_.size() > std::numeric_limits<uint32_t>::max()) {
            throw std::invalid_argument("invalid shared font: " +
                                        shared_font->string());
        }
    }
}

bool CafeCoreinit::alarm_fire_enabled() {
    static const bool enabled = [] {
        const char* value = NWII_CACHED_GETENV("NWIIU_ALARM_FIRE");
        return value != nullptr && value[0] != '\0' && value[0] != '0';
    }();
    return enabled;
}

void CafeCoreinit::arm_alarm(uint32_t alarm, uint64_t next, uint64_t period,
                             uint32_t callback) {
    if (!alarm_fire_enabled()) {
        return;
    }
    if (callback == 0) {
        armed_alarms_.erase(alarm);
        return;
    }
    armed_alarms_.insert_or_assign(alarm, ArmedAlarm{next, period, callback});
}

std::vector<CafeCoreinit::DueAlarm> CafeCoreinit::take_due_alarms(
    uint64_t now) {
    std::vector<DueAlarm> due;
    for (auto it = armed_alarms_.begin(); it != armed_alarms_.end();) {
        auto& [alarm, armed] = *it;
        if (armed.next > now) {
            ++it;
            continue;
        }
        due.push_back({armed.callback, alarm});
        if (armed.period == 0) {
            abi::write_u32(memory_, alarm, abi::kAlarmStateOffset, 0, 0);
            it = armed_alarms_.erase(it);
            continue;
        }
        // One callback per check; a periodic alarm that fell behind (a long
        // host stall) skips the missed periods instead of firing a burst.
        armed.next += armed.period;
        if (armed.next <= now) {
            armed.next = now + armed.period;
        }
        abi::write_u64(memory_, alarm, abi::kAlarmNextFireOffset, armed.next, 0);
        ++it;
    }
    return due;
}

std::optional<uint64_t> CafeCoreinit::next_alarm_tick() const {
    std::optional<uint64_t> next;
    for (const auto& [alarm, armed] : armed_alarms_) {
        if (!next || armed.next < *next) {
            next = armed.next;
        }
    }
    return next;
}

void CafeCoreinit::attach_machine(Machine& machine) { machine_ = &machine; }

[[noreturn]] void CafeCoreinit::fault(const char* reason, uint32_t address,
                                      uint32_t width, uint32_t pc,
                                      MemoryAccess access) const {
    throw GuestFault(reason, address, width, pc, access);
}

bool& CafeCoreinit::interrupt_state(uint32_t pc) {
    if (machine_ == nullptr || machine_->current_core_id() >= 3) {
        fault("interrupt state requires Cafe core", pc, 4, pc);
    }
    return interrupts_enabled_[machine_->current_core_id()];
}

uint32_t CafeCoreinit::alignment_magnitude(int32_t alignment, uint32_t pc,
                                           uint32_t address) {
    // The retail loader passes zero for ordinary four-byte heap allocations.
    // Treat that as the natural alignment instead of rejecting an otherwise
    // valid allocation request.
    if (alignment == 0) {
        return 4;
    }
    if (alignment == std::numeric_limits<int32_t>::min()) {
        if (NWII_CACHED_GETENV("NWIIU_POOL_TRACE") != nullptr) {
            std::fprintf(stderr,
                         "BAD_HEAP_ALIGNMENT pc=%08X heap=%08X value=%d\n",
                         pc, address, alignment);
        }
        throw GuestFault("invalid heap alignment", address, 4, pc,
                         MemoryAccess::read);
    }
    const uint32_t magnitude = static_cast<uint32_t>(
        alignment < 0 ? -alignment : alignment);
    if ((magnitude & (magnitude - 1)) != 0) {
        if (NWII_CACHED_GETENV("NWIIU_POOL_TRACE") != nullptr) {
            std::fprintf(stderr,
                         "BAD_HEAP_ALIGNMENT pc=%08X heap=%08X value=%d\n",
                         pc, address, alignment);
        }
        throw GuestFault("invalid heap alignment", address, 4, pc,
                         MemoryAccess::read);
    }
    return magnitude;
}

uint32_t CafeCoreinit::align_up(uint32_t value, uint32_t alignment,
                                uint32_t pc, uint32_t address) {
    const uint32_t mask = alignment - 1;
    if (value > std::numeric_limits<uint32_t>::max() - mask) {
        throw GuestFault("heap alignment overflow", address, 4, pc,
                         MemoryAccess::read);
    }
    return (value + mask) & ~mask;
}

uint32_t CafeCoreinit::align_down(uint32_t value, uint32_t alignment) {
    return value & ~(alignment - 1);
}

void CafeCoreinit::validate_range(uint32_t address, uint32_t size, uint32_t pc,
                                  MemoryAccess access) const {
    memory_.validate(address, size, pc, access);
}

uint32_t CafeCoreinit::base_heap(uint32_t type, uint32_t pc) const {
    switch (type) {
    case 0:
        return abi::kMem1Heap;
    case 1:
        return abi::kMem2Heap;
    case 8:
        return abi::kFgHeap;
    default:
        fault("invalid base heap", type, 4, pc);
    }
}

CafeCoreinit::FrameHeap& CafeCoreinit::frame_heap(uint32_t handle,
                                                  uint32_t pc) {
    return const_cast<FrameHeap&>(
        static_cast<const CafeCoreinit&>(*this).frame_heap(handle, pc));
}

const CafeCoreinit::FrameHeap& CafeCoreinit::frame_heap(uint32_t handle,
                                                        uint32_t pc) const {
    const auto found = frame_heaps_.find(handle);
    if (found == frame_heaps_.end() ||
        abi::read_u32(memory_, handle, abi::kHeapTagOffset, pc) !=
            abi::kFrameHeapTag) {
        fault("invalid frame heap", handle, abi::kFrameHeapSize, pc);
    }
    return found->second;
}

CafeCoreinit::ExpandedHeap& CafeCoreinit::expanded_heap(uint32_t handle,
                                                        uint32_t pc) {
    return const_cast<ExpandedHeap&>(
        static_cast<const CafeCoreinit&>(*this).expanded_heap(handle, pc));
}

const CafeCoreinit::ExpandedHeap& CafeCoreinit::expanded_heap(
    uint32_t handle, uint32_t pc) const {
    const auto found = expanded_heaps_.find(handle);
    if (found == expanded_heaps_.end() ||
        abi::read_u32(memory_, handle, abi::kHeapTagOffset, pc) !=
            abi::kExpandedHeapTag) {
        fault("invalid expanded heap", handle, abi::kExpandedHeapSize, pc);
    }
    return found->second;
}

void CafeCoreinit::mirror_frame(const FrameHeap& heap) {
    abi::write_u32(memory_, heap.handle, abi::kFrameHeapHeadOffset, heap.head,
                   0);
    abi::write_u32(memory_, heap.handle, abi::kFrameHeapTailOffset, heap.tail,
                   0);
}

namespace {
// -1 = follow NWIIU_HEAP_MIRROR_FULL, 0 = full rewrite, 1 = incremental.
std::atomic<int> g_incremental_mirror{-1};
bool incremental_mirror_enabled() {
    const int forced = g_incremental_mirror.load(std::memory_order_relaxed);
    if (forced >= 0) {
        return forced != 0;
    }
    static const bool full = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_HEAP_MIRROR_FULL");
        return v != nullptr && v[0] == '1';
    }();
    return !full;
}
} // namespace

void CafeCoreinit::set_incremental_mirror(bool on) {
    g_incremental_mirror.store(on ? 1 : 0, std::memory_order_relaxed);
}

// Writes one 0x12-byte block header (big endian) with a single bulk write
// instead of five per-word slow writes; skipped when the shadow shows the
// guest already holds exactly this header.
void CafeCoreinit::mirror_block(const ExpandedHeap& heap, uint32_t block,
                                const ExpandedHeap::MirrorRec& rec,
                                uint32_t pc) {
    const bool incremental = incremental_mirror_enabled();
    if (incremental) {
        auto found = heap.mirror_shadow.find(block);
        if (found != heap.mirror_shadow.end()) {
            const bool same = found->second == rec;
            found->second.generation = heap.mirror_generation;
            if (same) {
                return;
            }
        }
        heap.mirror_shadow[block] = rec;
        heap.mirror_shadow[block].generation = heap.mirror_generation;
    }
    uint8_t bytes[abi::kExpandedBlockTagOffset + 2];
    auto put32 = [&](uint32_t offset, uint32_t v) {
        bytes[offset] = static_cast<uint8_t>(v >> 24);
        bytes[offset + 1] = static_cast<uint8_t>(v >> 16);
        bytes[offset + 2] = static_cast<uint8_t>(v >> 8);
        bytes[offset + 3] = static_cast<uint8_t>(v);
    };
    put32(abi::kExpandedBlockAttribsOffset, rec.attribs);
    put32(abi::kExpandedBlockDataSizeOffset, rec.data_size);
    put32(abi::kExpandedBlockPrevOffset, rec.prev);
    put32(abi::kExpandedBlockNextOffset, rec.next);
    bytes[abi::kExpandedBlockTagOffset] = static_cast<uint8_t>(rec.tag >> 8);
    bytes[abi::kExpandedBlockTagOffset + 1] = static_cast<uint8_t>(rec.tag);
    memory_.write_bytes(block, bytes, pc);
}


namespace {
std::atomic<int> g_delta_mirror{-1};
bool delta_mirror_enabled() {
    const int forced = g_delta_mirror.load(std::memory_order_relaxed);
    if (forced >= 0) {
        return forced != 0;
    }
    static const bool on = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_HEAP_MIRROR_DELTA");
        return v != nullptr && v[0] == '1';
    }();
    return on;
}
// Marks the free blocks at indices [lo, hi] (clamped) as possibly changed.
template <typename Heap>
void mark_free_window(const Heap& heap, size_t lo, size_t hi) {
    if (!delta_mirror_enabled() || heap.free.empty()) {
        return;
    }
    hi = std::min(hi, heap.free.size() - 1);
    for (size_t i = lo; i <= hi; ++i) {
        heap.mirror_dirty.push_back(heap.free[i].address);
    }
}
template <typename Heap>
void mark_free_around(const Heap& heap, size_t index) {
    mark_free_window(heap, index > 0 ? index - 1 : 0, index + 1);
}
template <typename Heap, typename It>
void mark_alloc_around(const Heap& heap, It it) {
    if (!delta_mirror_enabled()) {
        return;
    }
    heap.mirror_dirty.push_back(it->first - abi::kExpandedBlockSize);
    if (it != heap.allocated.begin()) {
        heap.mirror_dirty.push_back(std::prev(it)->first -
                                    abi::kExpandedBlockSize);
    }
    auto next = std::next(it);
    if (next != heap.allocated.end()) {
        heap.mirror_dirty.push_back(next->first - abi::kExpandedBlockSize);
    }
}
} // namespace

void CafeCoreinit::set_delta_mirror(int mode) {
    g_delta_mirror.store(mode, std::memory_order_relaxed);
}

namespace {
std::atomic<int> g_heap_fast{-1};
bool heap_fast_enabled() {
    const int forced = g_heap_fast.load(std::memory_order_relaxed);
    if (forced >= 0) {
        return forced != 0;
    }
    static const bool on = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_HEAP_FAST");
        return v != nullptr && v[0] == '1';
    }();
    return on;
}
} // namespace

void CafeCoreinit::set_heap_fast(int mode) {
    g_heap_fast.store(mode, std::memory_order_relaxed);
}

void CafeCoreinit::mirror_expanded(const ExpandedHeap& heap, uint32_t pc) {
    if (!heap.mirror_blocks) {
        return;
    }
    if (heap.fast) {
        mirror_expanded_fast(heap, pc);
        return;
    }
    if (delta_mirror_enabled() && heap.mirror_primed) {
        // Only the touched headers (and their list neighbours) changed.
        const uint32_t free_head =
            heap.free.empty() ? 0 : heap.free.front().address;
        const uint32_t free_tail =
            heap.free.empty() ? 0 : heap.free.back().address;
        abi::write_u32(memory_, heap.handle, abi::kExpandedHeapFreeListOffset,
                       free_head, pc);
        abi::write_u32(memory_, heap.handle,
                       abi::kExpandedHeapFreeListOffset + 4, free_tail, pc);
        const uint32_t used_head =
            heap.allocated.empty()
                ? 0
                : heap.allocated.begin()->first - abi::kExpandedBlockSize;
        const uint32_t used_tail =
            heap.allocated.empty()
                ? 0
                : heap.allocated.rbegin()->first - abi::kExpandedBlockSize;
        abi::write_u32(memory_, heap.handle, abi::kExpandedHeapUsedListOffset,
                       used_head, pc);
        abi::write_u32(memory_, heap.handle,
                       abi::kExpandedHeapUsedListOffset + 4, used_tail, pc);
        auto& dirty = heap.mirror_dirty;
        std::sort(dirty.begin(), dirty.end());
        dirty.erase(std::unique(dirty.begin(), dirty.end()), dirty.end());
        for (const uint32_t address : dirty) {
            const auto fpos = std::lower_bound(
                heap.free.begin(), heap.free.end(), address,
                [](const FreeBlock& b, uint32_t v) { return b.address < v; });
            if (fpos != heap.free.end() && fpos->address == address) {
                const size_t index =
                    static_cast<size_t>(fpos - heap.free.begin());
                ExpandedHeap::MirrorRec rec{
                    0,
                    fpos->size - abi::kExpandedBlockSize,
                    index == 0 ? 0 : heap.free[index - 1].address,
                    index + 1 == heap.free.size() ? 0
                                                  : heap.free[index + 1].address,
                    abi::kExpandedFreeTag,
                    0};
                mirror_block(heap, address, rec, pc);
                continue;
            }
            const auto allocation =
                heap.allocated.find(address + abi::kExpandedBlockSize);
            if (allocation != heap.allocated.end()) {
                const auto next = std::next(allocation);
                ExpandedHeap::MirrorRec rec{
                    allocation->second.from_end ? uint32_t{1} << 31 : 0,
                    allocation->second.size,
                    allocation == heap.allocated.begin()
                        ? 0
                        : std::prev(allocation)->first -
                              abi::kExpandedBlockSize,
                    next == heap.allocated.end()
                        ? 0
                        : next->first - abi::kExpandedBlockSize,
                    abi::kExpandedUsedTag,
                    0};
                mirror_block(heap, address, rec, pc);
                continue;
            }
            // No longer a block: the guest may reuse the memory, so a later
            // identical header must be rewritten.
            heap.mirror_shadow.erase(address);
        }
        dirty.clear();
        return;
    }
    heap.mirror_dirty.clear();
    heap.mirror_primed = true;
    const bool incremental = incremental_mirror_enabled();
    ++heap.mirror_generation;
    const uint32_t free_head =
        heap.free.empty() ? 0 : heap.free.front().address;
    const uint32_t free_tail =
        heap.free.empty() ? 0 : heap.free.back().address;
    abi::write_u32(memory_, heap.handle, abi::kExpandedHeapFreeListOffset,
                   free_head, pc);
    abi::write_u32(memory_, heap.handle,
                   abi::kExpandedHeapFreeListOffset + 4, free_tail, pc);

    for (size_t index = 0; index < heap.free.size(); ++index) {
        const auto& block = heap.free[index];
        ExpandedHeap::MirrorRec rec{
            0,
            block.size - abi::kExpandedBlockSize,
            index == 0 ? 0 : heap.free[index - 1].address,
            index + 1 == heap.free.size() ? 0 : heap.free[index + 1].address,
            abi::kExpandedFreeTag,
            0};
        mirror_block(heap, block.address, rec, pc);
    }

    const uint32_t used_head =
        heap.allocated.empty()
            ? 0
            : heap.allocated.begin()->first - abi::kExpandedBlockSize;
    const uint32_t used_tail =
        heap.allocated.empty()
            ? 0
            : heap.allocated.rbegin()->first - abi::kExpandedBlockSize;
    abi::write_u32(memory_, heap.handle, abi::kExpandedHeapUsedListOffset,
                   used_head, pc);
    abi::write_u32(memory_, heap.handle,
                   abi::kExpandedHeapUsedListOffset + 4, used_tail, pc);

    uint32_t previous = 0;
    for (auto allocation = heap.allocated.begin();
         allocation != heap.allocated.end(); ++allocation) {
        auto next = allocation;
        ++next;
        const uint32_t block =
            allocation->first - abi::kExpandedBlockSize;
        ExpandedHeap::MirrorRec rec{
            allocation->second.from_end ? uint32_t{1} << 31 : 0,
            allocation->second.size,
            previous,
            next == heap.allocated.end()
                ? 0
                : next->first - abi::kExpandedBlockSize,
            abi::kExpandedUsedTag,
            0};
        mirror_block(heap, block, rec, pc);
        previous = block;
    }

    if (incremental) {
        // Drop headers that are no longer in either list: the guest may
        // reuse that memory, so a later identical header must be rewritten.
        const size_t live = heap.free.size() + heap.allocated.size();
        if (heap.mirror_shadow.size() > live) {
            std::erase_if(heap.mirror_shadow, [&](const auto& entry) {
                return entry.second.generation != heap.mirror_generation;
            });
        }
    }
}

uint32_t CafeCoreinit::create_expanded_heap_impl(uint32_t base, uint32_t size,
                                            uint32_t flags, uint32_t pc) {
    constexpr uint32_t alignment = 4;
    if (base == 0 ||
        base > std::numeric_limits<uint32_t>::max() - (alignment - 1) ||
        size > std::numeric_limits<uint32_t>::max() - base) {
        return 0;
    }
    const uint32_t handle = (base + alignment - 1) & ~(alignment - 1);
    const uint32_t end = (base + size) & ~(alignment - 1);
    if (end <= handle ||
        end - handle <
            abi::kExpandedHeapSize + abi::kExpandedBlockSize + 4 ||
        expanded_heaps_.contains(handle)) {
        return 0;
    }
    validate_range(handle, end - handle, pc, MemoryAccess::write);

    const uint32_t start = handle + abi::kExpandedHeapSize;
    const auto [found, inserted] = expanded_heaps_.try_emplace(
        handle, ExpandedHeap{handle,
                             start,
                             end,
                             {{start, end - start}},
                             {},
                             flags,
                             true});
    if (!inserted) {
        return 0;
    }
    for (uint32_t offset = 0; offset < abi::kExpandedHeapSize; offset += 4) {
        abi::write_u32(memory_, handle, offset, 0, pc);
    }
    abi::write_u32(memory_, handle, abi::kHeapTagOffset,
                   abi::kExpandedHeapTag, pc);
    abi::write_u32(memory_, handle, abi::kHeapDataStartOffset, start, pc);
    abi::write_u32(memory_, handle, abi::kHeapDataEndOffset, end, pc);
    abi::write_u32(memory_, handle, abi::kHeapFlagsOffset, flags, pc);
    if (heap_fast_enabled()) {
        auto& heap = found->second;
        heap.fast = std::make_shared<FastLists>();
        for (const auto& block : heap.free) {
            heap.fast->free.insert(heap.fast->free.end(), block);
        }
        heap.free.clear();
    }
    mirror_expanded(found->second, pc);
    return handle;
}

uint32_t CafeCoreinit::destroy_expanded_heap_impl(uint32_t handle, uint32_t pc) {
    const auto& heap = expanded_heap(handle, pc);
    if (heap.fast) {
        // pm22: the guest owns the memory again; leave the reference image.
        flush_deferred_mirror(heap, pc);
    }
    // Cemu MEMDestroyExpHeap (coreinit_MEM_ExpHeap.cpp:439) only
    // validates the handle and unlinks the heap; blocks still allocated die
    // with it (games tear down whole scene heaps this way).
    // NWIIU_HEAP_STRICT_DESTROY=1 restores the old fault for debugging.
    const bool live = heap.fast ? !heap.fast->used.empty()
                                : !heap.allocated.empty();
    if (live &&
        NWII_CACHED_GETENV("NWIIU_HEAP_STRICT_DESTROY") != nullptr) {
        fault("expanded heap has live allocations", handle,
              abi::kExpandedHeapSize, pc);
    }
    abi::write_u32(memory_, handle, abi::kHeapTagOffset, 0, pc);
    expanded_heaps_.erase(handle);
    return handle;
}

uint32_t CafeCoreinit::create_frame_heap(uint32_t base, uint32_t size,
                                         uint32_t flags, uint32_t pc) {
    constexpr uint32_t alignment = 4;
    if (base == 0 ||
        base > std::numeric_limits<uint32_t>::max() - (alignment - 1) ||
        size > std::numeric_limits<uint32_t>::max() - base) {
        return 0;
    }
    const uint32_t handle = (base + alignment - 1) & ~(alignment - 1);
    const uint32_t end = (base + size) & ~(alignment - 1);
    if (end <= handle || end - handle < abi::kFrameHeapSize ||
        frame_heaps_.contains(handle)) {
        return 0;
    }
    validate_range(handle, end - handle, pc, MemoryAccess::write);

    const auto [found, inserted] = frame_heaps_.try_emplace(
        handle, FrameHeap{handle, handle + abi::kFrameHeapSize, end,
                          handle + abi::kFrameHeapSize, end, flags});
    if (!inserted) {
        return 0;
    }
    for (uint32_t offset = 0; offset < abi::kFrameHeapSize; offset += 4) {
        abi::write_u32(memory_, handle, offset, 0, pc);
    }
    abi::write_u32(memory_, handle, abi::kHeapTagOffset, abi::kFrameHeapTag,
                   pc);
    abi::write_u32(memory_, handle, abi::kHeapDataStartOffset,
                   found->second.start, pc);
    abi::write_u32(memory_, handle, abi::kHeapDataEndOffset,
                   found->second.end, pc);
    abi::write_u32(memory_, handle, abi::kHeapFlagsOffset,
                   found->second.flags, pc);
    mirror_frame(found->second);
    return handle;
}

uint32_t CafeCoreinit::destroy_frame_heap(uint32_t handle, uint32_t pc) {
    static_cast<void>(frame_heap(handle, pc));
    abi::write_u32(memory_, handle, abi::kHeapTagOffset, 0, pc);
    frame_heaps_.erase(handle);
    return handle;
}

uint32_t CafeCoreinit::create_unit_heap(uint32_t base, uint32_t size,
                                        uint32_t block_size,
                                        uint32_t alignment, uint32_t flags,
                                        uint32_t pc) {
    if (base == 0 || block_size == 0 || alignment < 4 ||
        alignment > 32 || alignment % 4 != 0 ||
        size > std::numeric_limits<uint32_t>::max() - base) {
        return 0;
    }

    const uint32_t handle = (base + 3) & ~3u;
    const uint32_t end = (base + size) & ~3u;

    if (end <= handle ||
        handle > std::numeric_limits<uint32_t>::max() -
                     abi::kUnitHeapSize) {
        return 0;
    }

    const uint32_t start =
        align_up(handle + abi::kUnitHeapSize, alignment, pc, handle);
    const uint32_t aligned_block_size =
        align_up(block_size, alignment, pc, handle);

    if (start >= end || aligned_block_size == 0 ||
        (end - start) / aligned_block_size == 0 ||
        unit_heaps_.contains(handle)) {
        return 0;
    }

    validate_range(handle, end - handle, pc, MemoryAccess::write);

    const uint32_t block_count = (end - start) / aligned_block_size;
    const uint32_t actual_end = start + block_count * aligned_block_size;

    const auto [found, inserted] = unit_heaps_.try_emplace(
        handle, UnitHeap{handle, start, actual_end, aligned_block_size,
                         start, flags, {}});
    if (!inserted) {
        return 0;
    }

    for (uint32_t offset = 0; offset < abi::kUnitHeapSize; offset += 4) {
        abi::write_u32(memory_, handle, offset, 0, pc);
    }

    abi::write_u32(memory_, handle, abi::kHeapTagOffset,
                   abi::kUnitHeapTag, pc);
    abi::write_u32(memory_, handle, abi::kHeapDataStartOffset, start, pc);
    abi::write_u32(memory_, handle, abi::kHeapDataEndOffset, actual_end, pc);
    abi::write_u32(memory_, handle, abi::kHeapFlagsOffset, flags, pc);
    abi::write_u32(memory_, handle,
                   abi::kUnitHeapFirstFreeBlockOffset, start, pc);
    abi::write_u32(memory_, handle, abi::kUnitHeapBlockSizeOffset,
                   aligned_block_size, pc);

    for (uint32_t index = 0; index < block_count; ++index) {
        const uint32_t address = start + index * aligned_block_size;
        const uint32_t next =
            index + 1 < block_count ? address + aligned_block_size : 0;
        abi::write_u32(memory_, address, 0, next, pc);
    }

    return found->second.handle;
}

uint32_t CafeCoreinit::destroy_unit_heap(uint32_t handle, uint32_t pc) {
    const auto found = unit_heaps_.find(handle);
    if (found == unit_heaps_.end() ||
        abi::read_u32(memory_, handle, abi::kHeapTagOffset, pc) !=
            abi::kUnitHeapTag) {
        fault("invalid unit heap", handle, abi::kUnitHeapSize, pc);
    }

    if (!found->second.allocated.empty() &&
        NWII_CACHED_GETENV("NWIIU_HEAP_STRICT_DESTROY") != nullptr) {
        fault("unit heap has live allocations", handle,
              abi::kUnitHeapSize, pc);
    }

    abi::write_u32(memory_, handle, abi::kHeapTagOffset, 0, pc);
    unit_heaps_.erase(found);
    return handle;
}

uint32_t CafeCoreinit::allocate_unit(uint32_t handle, uint32_t pc) {
    const auto found = unit_heaps_.find(handle);
    if (found == unit_heaps_.end() ||
        abi::read_u32(memory_, handle, abi::kHeapTagOffset, pc) !=
            abi::kUnitHeapTag) {
        fault("invalid unit heap", handle, abi::kUnitHeapSize, pc);
    }

    auto& heap = found->second;
    if (heap.free_head == 0) {
        return 0;
    }

    const uint32_t address = heap.free_head;
    if (address < heap.start || address >= heap.end ||
        (address - heap.start) % heap.block_size != 0) {
        fault("corrupt unit heap free list", address, 4, pc);
    }

    heap.free_head = abi::read_u32(memory_, address, 0, pc);
    heap.allocated.emplace(address, true);

    abi::write_u32(memory_, handle,
                   abi::kUnitHeapFirstFreeBlockOffset, heap.free_head, pc);
    return address;
}

void CafeCoreinit::free_unit(uint32_t handle, uint32_t address,
                             uint32_t pc) {
    const auto found = unit_heaps_.find(handle);
    if (found == unit_heaps_.end() ||
        abi::read_u32(memory_, handle, abi::kHeapTagOffset, pc) !=
            abi::kUnitHeapTag) {
        fault("invalid unit heap", handle, abi::kUnitHeapSize, pc);
    }

    auto& heap = found->second;
    if (address < heap.start || address >= heap.end ||
        (address - heap.start) % heap.block_size != 0 ||
        !heap.allocated.contains(address)) {
        fault("invalid unit heap free", address, heap.block_size, pc);
    }

    abi::write_u32(memory_, address, 0, heap.free_head, pc);
    heap.free_head = address;
    heap.allocated.erase(address);

    abi::write_u32(memory_, handle,
                   abi::kUnitHeapFirstFreeBlockOffset, heap.free_head, pc);
}

uint32_t CafeCoreinit::unit_free_count(uint32_t handle, uint32_t pc) const {
    const auto found = unit_heaps_.find(handle);
    if (found == unit_heaps_.end() ||
        abi::read_u32(memory_, handle, abi::kHeapTagOffset, pc) !=
            abi::kUnitHeapTag) {
        fault("invalid unit heap", handle, abi::kUnitHeapSize, pc);
  }

    const auto& heap = found->second;
    const uint32_t total = (heap.end - heap.start) / heap.block_size;
    return total - static_cast<uint32_t>(heap.allocated.size());
}
uint32_t CafeCoreinit::init_block_heap(
    uint32_t handle, uint32_t start, uint32_t end,
    uint32_t tracking, uint32_t tracking_size,
    uint32_t flags, uint32_t pc) {

    if (handle == 0 || start == 0 || end <= start ||
        block_heaps_.contains(handle)) {
        return 0;
    }

    validate_range(handle, abi::kBlockHeapSize, pc,
                   MemoryAccess::write);
    validate_range(start, end - start, pc, MemoryAccess::write);

    for (uint32_t offset = 0; offset < abi::kBlockHeapSize; offset += 4) {
        abi::write_u32(memory_, handle, offset, 0, pc);
    }

    abi::write_u32(memory_, handle, abi::kHeapTagOffset,
                   abi::kBlockHeapTag, pc);
    abi::write_u32(memory_, handle, abi::kHeapDataStartOffset,
                   start, pc);
    abi::write_u32(memory_, handle, abi::kHeapDataEndOffset,
                   end, pc);
    abi::write_u32(memory_, handle, abi::kHeapFlagsOffset,
                   flags, pc);

    const uint32_t first_tracking =
        handle + abi::kBlockHeapTrackingOffset;

    abi::write_u32(memory_, first_tracking, 0, start, pc);
    abi::write_u32(memory_, first_tracking, 4, end - 1, pc);
    abi::write_u32(memory_, first_tracking, 8, 1, pc);

    abi::write_u32(memory_, handle, abi::kBlockHeapHeadOffset,
                   first_tracking, pc);
    abi::write_u32(memory_, handle, abi::kBlockHeapTailOffset,
                   first_tracking, pc);

    block_heaps_.emplace(
        handle, BlockHeap{handle, start, end, flags});

    if (tracking_size != 0 && tracking != 0) {
        validate_range(tracking, tracking_size, pc,
                       MemoryAccess::write);

        if (add_block_heap_tracking(
                handle, tracking, tracking_size, pc) != 0) {
            block_heaps_.erase(handle);
            abi::write_u32(memory_, handle,
                           abi::kHeapTagOffset, 0, pc);
            return 0;
        }
    }

    return handle;
}
int32_t CafeCoreinit::add_block_heap_tracking(
    uint32_t handle, uint32_t tracking,
    uint32_t tracking_size, uint32_t pc) {

    const auto found = block_heaps_.find(handle);
    if (found == block_heaps_.end() ||
        abi::read_u32(memory_, handle, abi::kHeapTagOffset, pc) !=
            abi::kBlockHeapTag) {
        return 0;
    }

    if (tracking == 0 ||
        tracking_size <= 16 + abi::kBlockHeapTrackingSize) {
        return -4;
    }

    validate_range(tracking, tracking_size, pc, MemoryAccess::write);

    const uint32_t count =
        (tracking_size - 16) / abi::kBlockHeapTrackingSize;
    const uint32_t records = tracking + 16;

    abi::write_u32(memory_, tracking, 0, 0, pc);
    abi::write_u32(memory_, tracking, 4, 0, pc);
    abi::write_u32(memory_, tracking, 8, records, pc);
    abi::write_u32(memory_, tracking, 12, count, pc);

    const uint32_t old_free = abi::read_u32(
        memory_, handle, abi::kBlockHeapNextFreeOffset, pc);

    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t record =
            records + i * abi::kBlockHeapTrackingSize;

        abi::write_u32(memory_, record, 12, 0, pc);

        const uint32_t next = (i + 1 < count)
            ? record + abi::kBlockHeapTrackingSize
            : old_free;

        abi::write_u32(memory_, record, 16, next, pc);
    }

    abi::write_u32(memory_, handle, abi::kBlockHeapNextFreeOffset,
                   records, pc);

    const uint32_t free_count = abi::read_u32(
        memory_, handle, abi::kBlockHeapFreeBlocksLeftOffset, pc);

    abi::write_u32(memory_, handle,
                   abi::kBlockHeapFreeBlocksLeftOffset,
                   free_count + count, pc);

    return 0;
}
uint32_t CafeCoreinit::block_allocatable(
    uint32_t handle, int32_t alignment, uint32_t pc) const {

    const auto found = block_heaps_.find(handle);
    if (found == block_heaps_.end() ||
        abi::read_u32(memory_, handle, abi::kHeapTagOffset, pc) !=
            abi::kBlockHeapTag) {
        fault("invalid block heap", handle, abi::kBlockHeapSize, pc);
    }

    const uint32_t magnitude =
        alignment == 0 ? 4 : alignment_magnitude(alignment, pc, handle);

    uint32_t largest = 0;
    uint32_t record = abi::read_u32(
        memory_, handle, abi::kBlockHeapHeadOffset, pc);

    while (record != 0) {
        const uint32_t start = abi::read_u32(memory_, record, 0, pc);
        const uint32_t end = abi::read_u32(memory_, record, 4, pc);
        const uint32_t is_free = abi::read_u32(memory_, record, 8, pc);

        if (is_free != 0 && end >= start) {
            const uint32_t aligned = align_up(start, magnitude, pc, handle);
            if (aligned <= end) {
                largest = std::max(largest, end - aligned + 1);
            }
        }

        record = abi::read_u32(memory_, record, 16, pc);
    }

    return largest;
}
uint32_t CafeCoreinit::allocate_block(
    uint32_t handle, uint32_t size, int32_t alignment, uint32_t pc) {

    const auto found = block_heaps_.find(handle);
    if (found == block_heaps_.end() ||
        abi::read_u32(memory_, handle, abi::kHeapTagOffset, pc) !=
            abi::kBlockHeapTag) {
        fault("invalid block heap", handle, abi::kBlockHeapSize, pc);
    }

    if (size == 0) {
        return 0;
    }

    const uint32_t magnitude =
        alignment == 0 ? 4 : alignment_magnitude(alignment, pc, handle);

    const bool from_end = alignment < 0;

    auto pop_tracking = [&]() -> uint32_t {
        const uint32_t record = abi::read_u32(
            memory_, handle, abi::kBlockHeapNextFreeOffset, pc);

        if (record == 0) {
            return 0;
        }

        const uint32_t next = abi::read_u32(memory_, record, 16, pc);

        abi::write_u32(memory_, handle,
                       abi::kBlockHeapNextFreeOffset, next, pc);

        const uint32_t count = abi::read_u32(
            memory_, handle, abi::kBlockHeapFreeBlocksLeftOffset, pc);

        if (count != 0) {
            abi::write_u32(memory_, handle,
                           abi::kBlockHeapFreeBlocksLeftOffset,
                           count - 1, pc);
        }

        return record;
    };

    uint32_t current = abi::read_u32(
        memory_, handle,
        from_end ? abi::kBlockHeapTailOffset
                 : abi::kBlockHeapHeadOffset, pc);

    while (current != 0) {
        const uint32_t start = abi::read_u32(memory_, current, 0, pc);
        const uint32_t end = abi::read_u32(memory_, current, 4, pc);
        const uint32_t is_free = abi::read_u32(memory_, current, 8, pc);

        const uint32_t previous = abi::read_u32(memory_, current, 12, pc);
        const uint32_t next = abi::read_u32(memory_, current, 16, pc);

        if (is_free != 0 && end >= start) {
            uint32_t address = 0;

            if (from_end) {
                if (size <= end - start + 1) {
                    address = align_down(end + 1 - size, magnitude);
                    if (address < start) {
                        address = 0;
                    }
                }
            } else {
                address = align_up(start, magnitude, pc, handle);
            }

            if (address != 0 && address >= start &&
                address <= end && size - 1 <= end - address) {

                const uint32_t allocation_end = address + size - 1;
                const bool prefix = address > start;
                const bool suffix = allocation_end < end;

                const uint32_t needed =
                    static_cast<uint32_t>(prefix) +
                    static_cast<uint32_t>(suffix);

                const uint32_t available = abi::read_u32(
                    memory_, handle,
                    abi::kBlockHeapFreeBlocksLeftOffset, pc);

                if (available < needed) {
                    current = from_end ? previous : next;
                    continue;
                }

                uint32_t prefix_record = 0;
                uint32_t suffix_record = 0;

                if (prefix) {
                    prefix_record = pop_tracking();
                }

                if (suffix) {
                    suffix_record = pop_tracking();
                }

                if (prefix_record != 0) {
                    abi::write_u32(memory_, prefix_record, 0, start, pc);
                    abi::write_u32(memory_, prefix_record, 4,
                                   address - 1, pc);
                    abi::write_u32(memory_, prefix_record, 8, 1, pc);
                    abi::write_u32(memory_, prefix_record, 12,
                                   previous, pc);
                    abi::write_u32(memory_, prefix_record, 16,
                                   current, pc);

                    if (previous != 0) {
                        abi::write_u32(memory_, previous, 16,
                                       prefix_record, pc);
                    } else {
                        abi::write_u32(memory_, handle,
                                       abi::kBlockHeapHeadOffset,
                                       prefix_record, pc);
                    }
                }

                abi::write_u32(memory_, current, 0, address, pc);
                abi::write_u32(memory_, current, 4,
                               allocation_end, pc);
                abi::write_u32(memory_, current, 8, 0, pc);
                abi::write_u32(memory_, current, 12,
                               prefix ? prefix_record : previous, pc);

                if (suffix_record != 0) {
                    abi::write_u32(memory_, suffix_record, 0,
                                   allocation_end + 1, pc);
                    abi::write_u32(memory_, suffix_record, 4, end, pc);
                    abi::write_u32(memory_, suffix_record, 8, 1, pc);
                    abi::write_u32(memory_, suffix_record, 12,
                                   current, pc);
                    abi::write_u32(memory_, suffix_record, 16,
                                   next, pc);

                    abi::write_u32(memory_, current, 16,
                                   suffix_record, pc);
                } else {
                    abi::write_u32(memory_, current, 16, next, pc);
                }

                const uint32_t new_previous =
                    suffix_record != 0 ? suffix_record : current;

                if (next != 0) {
                    abi::write_u32(memory_, next, 12, new_previous, pc);
                } else {
                    abi::write_u32(memory_, handle,
                                   abi::kBlockHeapTailOffset,
                                   new_previous, pc);
                }

                if (prefix_record == 0 && previous == 0) {
                    abi::write_u32(memory_, handle,
                                   abi::kBlockHeapHeadOffset,
                                   current, pc);
                }

                return address;
            }
        }

        current = from_end ? previous : next;
    }

    return 0;
}
void CafeCoreinit::free_block(
    uint32_t handle, uint32_t address, uint32_t pc) {

    const auto found = block_heaps_.find(handle);
    if (found == block_heaps_.end() ||
        abi::read_u32(memory_, handle, abi::kHeapTagOffset, pc) !=
            abi::kBlockHeapTag) {
        fault("invalid block heap", handle, abi::kBlockHeapSize, pc);
    }

    uint32_t current = abi::read_u32(
        memory_, handle, abi::kBlockHeapHeadOffset, pc);

    while (current != 0 &&
           abi::read_u32(memory_, current, 0, pc) != address) {
        current = abi::read_u32(memory_, current, 16, pc);
    }

    if (current == 0 ||
        abi::read_u32(memory_, current, 8, pc) != 0) {
        fault("invalid block heap free", address, 4, pc);
    }

    auto recycle = [&](uint32_t record) {
        const uint32_t free_head = abi::read_u32(
            memory_, handle, abi::kBlockHeapNextFreeOffset, pc);

        abi::write_u32(memory_, record, 12, 0, pc);
        abi::write_u32(memory_, record, 16, free_head, pc);

        abi::write_u32(memory_, handle,
                       abi::kBlockHeapNextFreeOffset, record, pc);

        const uint32_t count = abi::read_u32(
            memory_, handle, abi::kBlockHeapFreeBlocksLeftOffset, pc);

        abi::write_u32(memory_, handle,
                       abi::kBlockHeapFreeBlocksLeftOffset,
                       count + 1, pc);
    };

    abi::write_u32(memory_, current, 8, 1, pc);

    uint32_t previous = abi::read_u32(memory_, current, 12, pc);

    if (previous != 0 &&
        abi::read_u32(memory_, previous, 8, pc) != 0) {
        abi::write_u32(memory_, previous, 4,
                       abi::read_u32(memory_, current, 4, pc), pc);

        const uint32_t next = abi::read_u32(
            memory_, current, 16, pc);

        if (next != 0) {
            abi::write_u32(memory_, next, 12, previous, pc);
        } else {
            abi::write_u32(memory_, handle,
                           abi::kBlockHeapTailOffset, previous, pc);
        }

        abi::write_u32(memory_, previous, 16, next, pc);
        recycle(current);
        current = previous;
    }

    uint32_t next = abi::read_u32(memory_, current, 16, pc);

    if (next != 0 &&
        abi::read_u32(memory_, next, 8, pc) != 0) {
        abi::write_u32(memory_, current, 4,
                       abi::read_u32(memory_, next, 4, pc), pc);

        const uint32_t after = abi::read_u32(
            memory_, next, 16, pc);

        if (after != 0) {
            abi::write_u32(memory_, after, 12, current, pc);
        } else {
            abi::write_u32(memory_, handle,
                           abi::kBlockHeapTailOffset, current, pc);
        }

        abi::write_u32(memory_, current, 16, after, pc);
        recycle(next);
    }
}
uint32_t CafeCoreinit::allocate_frame(uint32_t handle, uint32_t size,
                                      int32_t alignment, uint32_t pc) {
    auto& heap = frame_heap(handle, pc);
    const uint32_t magnitude = alignment_magnitude(alignment, pc, handle);
    if (size == 0) {
        return 0;
    }

    uint32_t result;
    if (alignment > 0) {
        result = align_up(heap.head, magnitude, pc, handle);
        if (result > heap.tail || size > heap.tail - result) {
            return 0;
        }
        heap.head = result + size;
    } else {
        if (size > heap.tail - heap.head) {
            return 0;
        }
        result = align_down(heap.tail - size, magnitude);
        if (result < heap.head) {
            return 0;
        }
        heap.tail = result;
    }
    mirror_frame(heap);
    return result;
}

uint32_t CafeCoreinit::frame_allocatable(uint32_t handle, int32_t alignment,
                                         uint32_t pc) const {
    const auto& heap = frame_heap(handle, pc);
    const uint32_t magnitude = alignment_magnitude(alignment, pc, handle);
    const uint32_t begin =
        align_up(heap.head, magnitude, pc, handle);
    const uint32_t end = heap.tail;
    return end > begin ? end - begin : 0;
}

uint32_t CafeCoreinit::allocate_expanded_impl(uint32_t handle, uint32_t size,
                                         int32_t alignment, uint32_t pc) {
    auto& heap = expanded_heap(handle, pc);
    if (heap.fast) {
        flush_deferred_mirror(heap, pc);  // pm22: every alloc ends a free run
    }
    uint32_t magnitude = alignment_magnitude(alignment, pc, handle);
    const uint32_t header =
        heap.mirror_blocks ? abi::kExpandedBlockSize : 0;
    const uint32_t minimum_split =
        heap.mirror_blocks ? abi::kExpandedBlockSize + 4 : 1;
    if (heap.mirror_blocks) {
        magnitude = std::max(magnitude, uint32_t{4});
        if (size == 0) {
            size = 1;
        }
        if (size > std::numeric_limits<uint32_t>::max() - 3) {
            return 0;
        }
        size = (size + 3) & ~uint32_t{3};
    } else if (size == 0) {
        return 0;
    }
    if (heap.fast) {
        return allocate_expanded_fast(heap, handle, size, alignment, magnitude,
                                      header, minimum_split, pc);
    }

    for (size_t step = 0; step < heap.free.size(); ++step) {
        const size_t index = alignment > 0 ? step : heap.free.size() - 1 - step;
        const FreeBlock block = heap.free[index];
        const uint32_t block_end = block.address + block.size;
        if (block.size <= header) {
            continue;
        }

        uint32_t result;
        if (alignment > 0) {
            result = align_up(block.address + header, magnitude, pc, handle);
            if (result > block_end || size > block_end - result) {
                continue;
            }
        } else {
            if (size > block.size - header) {
                continue;
            }
            result = align_down(block_end - size, magnitude);
            if (result < block.address + header) {
                continue;
            }
        }

        uint32_t allocation_start = result - header;
        uint32_t allocation_end = result + size;
        const uint32_t prefix = allocation_start - block.address;
        const uint32_t suffix = block_end - allocation_end;
        if (prefix != 0 && prefix < minimum_split) {
            allocation_start = block.address;
        }
        if (suffix != 0 && suffix < minimum_split) {
            allocation_end = block_end;
        }

        mark_free_around(heap, index);
        heap.free.erase(heap.free.begin() + static_cast<ptrdiff_t>(index));
        size_t insert = index;
        if (allocation_start > block.address) {
            heap.free.insert(
                heap.free.begin() + static_cast<ptrdiff_t>(insert),
                {block.address, allocation_start - block.address});
            ++insert;
        }
        if (allocation_end < block_end) {
            heap.free.insert(
                heap.free.begin() + static_cast<ptrdiff_t>(insert),
                {allocation_end, block_end - allocation_end});
        }
        mark_free_window(heap, index > 0 ? index - 1 : 0, insert);
        const auto placed = heap.allocated.emplace(
            result,
            ExpandedAllocation{allocation_start,
                               allocation_end - allocation_start,
                               allocation_end - result, alignment < 0});
        mark_alloc_around(heap, placed.first);
        mirror_expanded(heap, pc);
        if (result == 0x4DEACB80u &&
            NWII_CACHED_GETENV("NWIIU_COLOR_TABLE_TRACE") != nullptr) {
            std::array<uint32_t, 8> payload{};
            for (size_t word = 0; word < payload.size(); ++word) {
                payload[word] = memory_.read32(
                    result + static_cast<uint32_t>(word * 4), pc);
            }
            std::fprintf(stderr,
                         "COLOR_OBJECT_ALLOC handle=%08X flags=%08X "
                         "size=%08X alignment=%d pc=%08X raw=%08X "
                         "raw_size=%08X payload=%08X,%08X,%08X,%08X "
                         "%08X,%08X,%08X,%08X\n",
                         handle, heap.flags, size, alignment, pc,
                         allocation_start, allocation_end - allocation_start,
                         payload[0], payload[1], payload[2], payload[3],
                         payload[4], payload[5], payload[6], payload[7]);
        }
        last_alloc_steps_ = static_cast<uint32_t>(step) + 1;
        return result;
    }
    last_alloc_steps_ = static_cast<uint32_t>(heap.free.size());
    return 0;
}

void CafeCoreinit::free_expanded_impl(uint32_t handle, uint32_t address,
                                 uint32_t pc) {
    auto& heap = expanded_heap(handle, pc);
    if (heap.fast) {
        free_expanded_fast(heap, address, pc);
        return;
    }
    const auto allocation = heap.allocated.find(address);
    if (allocation == heap.allocated.end()) {
        fault("invalid expanded allocation", address, 4, pc);
    }
    const FreeBlock released{allocation->second.raw_address,
                             allocation->second.raw_size};
    mark_alloc_around(heap, allocation);
    heap.allocated.erase(allocation);
    const auto position = std::lower_bound(
        heap.free.begin(), heap.free.end(), released.address,
        [](const FreeBlock& block, uint32_t value) {
            return block.address < value;
        });
    size_t index = static_cast<size_t>(position - heap.free.begin());
    mark_free_window(heap, index > 0 ? index - 1 : 0, index);
    if (delta_mirror_enabled()) {
        heap.mirror_dirty.push_back(released.address);
    }
    heap.free.insert(position, released);
    if (index > 0 &&
        heap.free[index - 1].address + heap.free[index - 1].size ==
            heap.free[index].address) {
        heap.free[index - 1].size += heap.free[index].size;
        heap.free.erase(heap.free.begin() + static_cast<ptrdiff_t>(index));
        --index;
    }
    if (index + 1 < heap.free.size() &&
        heap.free[index].address + heap.free[index].size ==
            heap.free[index + 1].address) {
        heap.free[index].size += heap.free[index + 1].size;
        heap.free.erase(heap.free.begin() +
                        static_cast<ptrdiff_t>(index + 1));
    }
    mark_free_around(heap, index);
    mirror_expanded(heap, pc);
}

uint32_t CafeCoreinit::resize_expanded_impl(uint32_t handle, uint32_t address,
                                       uint32_t new_size, uint32_t pc) {
    auto& heap = expanded_heap(handle, pc);
    if (heap.fast) {
        return resize_expanded_fast(heap, address, new_size, pc);
    }
    const auto found = heap.allocated.find(address);
    if (found == heap.allocated.end()) {
        fault("invalid expanded allocation", address, 4, pc);
    }
    auto& block = found->second;
    new_size = (new_size + 3u) & ~3u;
    if (new_size == 0) {
        new_size = 4;
    }
    const uint32_t minimum_split =
        heap.mirror_blocks ? abi::kExpandedBlockSize + 4 : 1;
    const uint32_t current_end = block.raw_address + block.raw_size;
    const uint32_t wanted_end = address + new_size;
    if (wanted_end == current_end) {
        return new_size;
    }
    if (wanted_end < current_end) {
        if (current_end - wanted_end < minimum_split) {
            return block.size;  // too small to split off
        }
        const FreeBlock released{wanted_end, current_end - wanted_end};
        block.raw_size = wanted_end - block.raw_address;
        block.size = new_size;
        mark_alloc_around(heap, found);
        const auto position = std::lower_bound(
            heap.free.begin(), heap.free.end(), released.address,
            [](const FreeBlock& f, uint32_t v) { return f.address < v; });
        const size_t index = static_cast<size_t>(position - heap.free.begin());
        mark_free_window(heap, index > 0 ? index - 1 : 0, index);
        if (delta_mirror_enabled()) {
            heap.mirror_dirty.push_back(released.address);
        }
        heap.free.insert(position, released);
        if (index + 1 < heap.free.size() &&
            heap.free[index].address + heap.free[index].size ==
                heap.free[index + 1].address) {
            heap.free[index].size += heap.free[index + 1].size;
            heap.free.erase(heap.free.begin() +
                            static_cast<ptrdiff_t>(index + 1));
        }
        mark_free_around(heap, index);
        mirror_expanded(heap, pc);
        return new_size;
    }
    // Grow: needs a free block starting right after the allocation.
    for (size_t index = 0; index < heap.free.size(); ++index) {
        auto& f = heap.free[index];
        if (f.address != current_end) {
            continue;
        }
        const uint32_t need = wanted_end - current_end;
        if (f.size < need) {
            return 0;
        }
        uint32_t take = need;
        if (f.size - need < minimum_split) {
            take = f.size;
        }
        block.raw_size += take;
        block.size = block.raw_address + block.raw_size - address;
        mark_alloc_around(heap, found);
        mark_free_around(heap, index);
        if (take == f.size) {
            heap.free.erase(heap.free.begin() + static_cast<ptrdiff_t>(index));
        } else {
            f.address += take;
            f.size -= take;
        }
        mark_free_around(heap, index);
        mirror_expanded(heap, pc);
        return block.size;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// heapscan NWIIU_HEAP_FAST: the reference algorithm above, step for step, on
// the chunked free list / allocation set. Same first-fit order (chunks that
// cannot hold the request and cannot fault are skipped whole), same split and
// coalescing, same delta-mirror dirty set (the reference's index windows as
// list neighbours), same shadow rule per header. heap_fast_test and
// heap_replay compare results and the guest heap image byte for byte.
void CafeCoreinit::mirror_block_fast(const ExpandedHeap& heap, uint32_t block,
                                     const ExpandedHeap::MirrorRec& rec,
                                     uint32_t pc) {
    if (incremental_mirror_enabled()) {
        // One lookup instead of find + two operator[] (same shadow state).
        auto [it, inserted] = heap.mirror_shadow.try_emplace(block, rec);
        if (!inserted) {
            const bool same = it->second == rec;
            it->second.generation = heap.mirror_generation;
            if (same) {
                return;
            }
            it->second = rec;
        }
        it->second.generation = heap.mirror_generation;
    }
    uint8_t bytes[abi::kExpandedBlockTagOffset + 2];
    auto put32 = [&](uint32_t offset, uint32_t v) {
        bytes[offset] = static_cast<uint8_t>(v >> 24);
        bytes[offset + 1] = static_cast<uint8_t>(v >> 16);
        bytes[offset + 2] = static_cast<uint8_t>(v >> 8);
        bytes[offset + 3] = static_cast<uint8_t>(v);
    };
    put32(abi::kExpandedBlockAttribsOffset, rec.attribs);
    put32(abi::kExpandedBlockDataSizeOffset, rec.data_size);
    put32(abi::kExpandedBlockPrevOffset, rec.prev);
    put32(abi::kExpandedBlockNextOffset, rec.next);
    bytes[abi::kExpandedBlockTagOffset] = static_cast<uint8_t>(rec.tag >> 8);
    bytes[abi::kExpandedBlockTagOffset + 1] = static_cast<uint8_t>(rec.tag);
    memory_.write_bytes(block, bytes, pc);
}

namespace {
// Free / used header records from list neighbours (same fields as the
// reference mirror).
template <typename Free>
auto fast_free_rec(const Free& free, typename Free::Pos p) {
    const auto& b = free.at(p);
    auto q = p;
    const uint32_t prev = free.prev(q) ? free.at(q).address : 0;
    q = p;
    const uint32_t next = free.next(q) ? free.at(q).address : 0;
    return std::array<uint32_t, 4>{0, b.size - abi::kExpandedBlockSize, prev,
                                   next};
}
template <typename Used>
auto fast_used_rec(const Used& used, typename Used::Pos p) {
    const auto& r = used.at(p);
    auto q = p;
    const uint32_t prev =
        used.prev(q) ? used.at(q).key - abi::kExpandedBlockSize : 0;
    q = p;
    const uint32_t next =
        used.next(q) ? used.at(q).key - abi::kExpandedBlockSize : 0;
    return std::array<uint32_t, 4>{r.a.from_end ? uint32_t{1} << 31 : 0,
                                   r.a.size, prev, next};
}
// The reference's mark_free_window(index - before, index + after) around the
// element at p (p == end() stands for index == size).
template <typename Heap, typename Free>
void fast_mark_free(const Heap& heap, const Free& free, typename Free::Pos p,
                    uint32_t before, uint32_t after) {
    if (!delta_mirror_enabled() || free.empty()) {
        return;
    }
    auto q = p;
    for (uint32_t i = 0; i < before && free.prev(q); ++i) {
        heap.mirror_dirty.push_back(free.at(q).address);
    }
    if (free.is_end(p)) {
        return;
    }
    q = p;
    heap.mirror_dirty.push_back(free.at(q).address);
    for (uint32_t i = 0; i < after && free.next(q); ++i) {
        heap.mirror_dirty.push_back(free.at(q).address);
    }
}
template <typename Heap, typename Used>
void fast_mark_used(const Heap& heap, const Used& used, typename Used::Pos p) {
    if (!delta_mirror_enabled()) {
        return;
    }
    heap.mirror_dirty.push_back(used.at(p).key - abi::kExpandedBlockSize);
    auto q = p;
    if (used.prev(q)) {
        heap.mirror_dirty.push_back(used.at(q).key - abi::kExpandedBlockSize);
    }
    q = p;
    if (used.next(q)) {
        heap.mirror_dirty.push_back(used.at(q).key - abi::kExpandedBlockSize);
    }
}
} // namespace

// Free head/tail then used head/tail: 0x40..0x4F, one bulk write (same bytes
// as the reference's four write_u32). `cached` (pm22 deferred frees only)
// skips the write when these exact values were the last ones written, the
// same rule the header shadow applies to block headers.
void CafeCoreinit::write_lists_fast(const ExpandedHeap& heap, uint32_t pc,
                                    bool cached) {
    const auto& free = heap.fast->free;
    const auto& used = heap.fast->used;
    const std::array<uint32_t, 4> v = {
        free.empty() ? 0 : free.at(free.first()).address,
        free.empty() ? 0 : free.at(free.last()).address,
        used.empty() ? 0 : used.at(used.first()).key - abi::kExpandedBlockSize,
        used.empty() ? 0 : used.at(used.last()).key - abi::kExpandedBlockSize};
    if (cached && heap.lists_valid && heap.lists_written == v) {
        return;
    }
    static_assert(abi::kExpandedHeapUsedListOffset ==
                  abi::kExpandedHeapFreeListOffset + 8);
    uint8_t bytes[16];
    for (int i = 0; i < 4; ++i) {
        bytes[i * 4] = static_cast<uint8_t>(v[i] >> 24);
        bytes[i * 4 + 1] = static_cast<uint8_t>(v[i] >> 16);
        bytes[i * 4 + 2] = static_cast<uint8_t>(v[i] >> 8);
        bytes[i * 4 + 3] = static_cast<uint8_t>(v[i]);
    }
    memory_.write_bytes(heap.handle + abi::kExpandedHeapFreeListOffset, bytes,
                        pc);
    heap.lists_written = v;
    heap.lists_valid = true;
}

void CafeCoreinit::mirror_expanded_fast(const ExpandedHeap& heap, uint32_t pc) {
    const auto& free = heap.fast->free;
    const auto& used = heap.fast->used;
    auto write_lists = [&] { write_lists_fast(heap, pc, false); };
    auto mirror_free = [&](FastFree::Pos p) {
        const auto f = fast_free_rec(free, p);
        mirror_block_fast(heap, free.at(p).address,
                          ExpandedHeap::MirrorRec{f[0], f[1], f[2], f[3],
                                                  abi::kExpandedFreeTag, 0},
                          pc);
    };
    auto mirror_used = [&](FastUsed::Pos p) {
        const auto u = fast_used_rec(used, p);
        mirror_block_fast(heap, used.at(p).key - abi::kExpandedBlockSize,
                          ExpandedHeap::MirrorRec{u[0], u[1], u[2], u[3],
                                                  abi::kExpandedUsedTag, 0},
                          pc);
    };
    if (delta_mirror_enabled() && heap.mirror_primed) {
        write_lists();
        auto& dirty = heap.mirror_dirty;
        std::sort(dirty.begin(), dirty.end());
        dirty.erase(std::unique(dirty.begin(), dirty.end()), dirty.end());
        // Sorted addresses: cursors walk both lists instead of a search each.
        FastFree::Pos fcur{};
        FastUsed::Pos ucur{};
        bool fhave = false, uhave = false;
        for (const uint32_t address : dirty) {
            const auto fp = free.find_ascending(fcur, fhave, address);
            if (!free.is_end(fp)) {
                mirror_free(fp);
                continue;
            }
            const auto up = used.find_ascending(
                ucur, uhave, address + abi::kExpandedBlockSize);
            if (!used.is_end(up)) {
                mirror_used(up);
                continue;
            }
            heap.mirror_shadow.erase(address);
        }
        dirty.clear();
        return;
    }
    heap.mirror_dirty.clear();
    heap.mirror_primed = true;
    const bool incremental = incremental_mirror_enabled();
    ++heap.mirror_generation;
    write_lists();
    if (!free.empty()) {
        auto p = free.first();
        do {
            mirror_free(p);
        } while (free.next(p));
    }
    if (!used.empty()) {
        auto p = used.first();
        do {
            mirror_used(p);
        } while (used.next(p));
    }
    if (incremental) {
        const size_t live = free.size() + used.size();
        if (heap.mirror_shadow.size() > live) {
            std::erase_if(heap.mirror_shadow, [&](const auto& entry) {
                return entry.second.generation != heap.mirror_generation;
            });
        }
    }
}

uint32_t CafeCoreinit::allocate_expanded_fast(ExpandedHeap& heap,
                                              uint32_t handle, uint32_t size,
                                              int32_t alignment,
                                              uint32_t magnitude,
                                              uint32_t header,
                                              uint32_t minimum_split,
                                              uint32_t pc) {
    auto& free = heap.fast->free;
    auto& used = heap.fast->used;
    // A block can only fit if size >= header + size (both directions) and
    // size > header; smaller blocks are skipped chunk-wise.
    const uint64_t min_size =
        std::max<uint64_t>(uint64_t{header} + size, uint64_t{header} + 1);
    uint32_t result = 0;
    uint32_t steps = 0;
    const auto fits = [&](const FreeBlock& block) {
        ++steps;
        const uint32_t block_end = block.address + block.size;
        if (block.size <= header) {
            return false;
        }
        if (alignment > 0) {
            result = align_up(block.address + header, magnitude, pc, handle);
            return !(result > block_end || size > block_end - result);
        }
        if (size > block.size - header) {
            return false;
        }
        result = align_down(block_end - size, magnitude);
        return !(result < block.address + header);
    };
    FastFree::Pos p;
    if (alignment > 0) {
        // align_up faults on overflow: a chunk whose last block could fault
        // is scanned block by block, exactly like the reference.
        const uint64_t limit =
            uint64_t{std::numeric_limits<uint32_t>::max()} - (magnitude - 1);
        p = free.scan_forward(
            min_size,
            [&](uint32_t last) { return uint64_t{last} + header > limit; },
            fits);
    } else {
        p = free.scan_backward(min_size, fits);
    }
    last_alloc_steps_ = steps;
    if (free.is_end(p)) {
        return 0;
    }
    const FreeBlock block = free.at(p);
    const uint32_t block_end = block.address + block.size;
    uint32_t allocation_start = result - header;
    uint32_t allocation_end = result + size;
    const uint32_t prefix = allocation_start - block.address;
    const uint32_t suffix = block_end - allocation_end;
    if (prefix != 0 && prefix < minimum_split) {
        allocation_start = block.address;
    }
    if (suffix != 0 && suffix < minimum_split) {
        allocation_end = block_end;
    }
    const bool has_prefix = allocation_start > block.address;
    const bool has_suffix = allocation_end < block_end;
    // reference: mark_free_around(index) before the change
    fast_mark_free(heap, free, p, 1, 1);
    if (has_prefix) {
        free.replace(p, {block.address, allocation_start - block.address});
        if (has_suffix) {
            auto q = p;
            q = free.next(q) ? q : free.end();
            free.insert(q, {allocation_end, block_end - allocation_end});
        }
    } else if (has_suffix) {
        free.replace(p, {allocation_end, block_end - allocation_end});
    } else {
        free.erase(p);
    }
    // reference: mark_free_window(index - 1, insert) after the change, insert =
    // index + has_prefix; the element now at index is the first key >= the
    // old block address.
    fast_mark_free(heap, free, free.lower_bound(block.address), 1,
                   has_prefix ? 1 : 0);
    auto placed = used.lower_bound(result);
    if (used.is_end(placed) || used.at(placed).key != result) {
        placed = used.insert(
            placed, UsedRec{result, ExpandedAllocation{
                                        allocation_start,
                                        allocation_end - allocation_start,
                                        allocation_end - result, alignment < 0}});
    }
    fast_mark_used(heap, used, placed);
    mirror_expanded(heap, pc);
    if (result == 0x4DEACB80u &&
        NWII_CACHED_GETENV("NWIIU_COLOR_TABLE_TRACE") != nullptr) {
        std::fprintf(stderr,
                     "COLOR_OBJECT_ALLOC handle=%08X flags=%08X size=%08X "
                     "alignment=%d pc=%08X raw=%08X raw_size=%08X (fast)\n",
                     handle, heap.flags, size, alignment, pc, allocation_start,
                     allocation_end - allocation_start);
    }
    return result;
}

namespace {
std::atomic<int> g_free_fast{-1};
bool free_fast_enabled() {
    const int forced = g_free_fast.load(std::memory_order_relaxed);
    if (forced >= 0) return forced != 0;
    static const bool on = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_HEAP_FREE_FAST");
        return v != nullptr && v[0] == '1';
    }();
    return on;
}
} // namespace

void CafeCoreinit::set_heap_free_fast(int mode) {
    g_free_fast.store(mode, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// pm22 NWIIU_HEAP_MIRROR_DEFER (default off). The reference rewrites the
// headers of the free blocks a free touched after every free. In a run of
// frees on one heap most of those writes are overwritten by the next free
// (a block that keeps growing) or end up inside a merged block. Here a free
// writes only what is not free memory: the used-list neighbours' headers
// (live allocations, written as the reference does) and the heap's list
// head/tail words. The free-block headers are written once when the run ends:
// at the next alloc / resize / destroy of the heap, a free in a later swap, a
// mode change, a fault, or flush_deferred_heap_mirrors(). A free block about
// to be merged away gets its previous header written first ("absorb"), so the
// bytes it leaves behind inside the merged block are the reference's.
// Result: at every flush the guest image is the reference's byte for byte;
// between the frees of a run only free-block header bytes (inside free
// memory) are stale. Nothing reads them: every expanded-heap HLE entry that
// depends on free-block state flushes first or reads the host lists
// (allocatable / total free), MEMVisitAllocatedForExpHeap is a STOP, and no
// guest code owns free memory. Mode 2 checks every pending range is inside a
// free block; mode 3 also poisons the pending headers until the flush, so a
// guest that did read them would see garbage (diagnostic).
namespace {
std::atomic<int> g_heap_defer{-1};
int heap_defer_mode() {
    const int forced = g_heap_defer.load(std::memory_order_relaxed);
    if (forced >= 0) return forced;
    static const int mode = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_HEAP_MIRROR_DEFER");
        return v != nullptr && v[0] >= '1' && v[0] <= '3' && v[1] == '\0'
                   ? v[0] - '0'
                   : 0;
    }();
    return mode;
}
bool heap_defer_trace() {
    static const bool on =
        NWII_CACHED_GETENV("NWIIU_HEAP_MIRROR_DEFER_TRACE") != nullptr;
    return on;
}
struct DeferCounters {
    std::atomic<uint64_t> frees{}, flushes{}, absorbed{}, violations{},
        poisoned{}, max_run{};
};
DeferCounters& defer_counters() {
    static DeferCounters c;
    return c;
}
// A run whose marks outgrow the free list flushes by walking the free list
// instead of sorting its marks; runs this long flush anyway.
constexpr size_t kDeferMaxRun = 1u << 20;
constexpr uint8_t kDeferPoison[abi::kExpandedBlockTagOffset + 2] = {
    0xD0, 0xD0, 0xD0, 0xD0, 0xFF, 0xFF, 0xFF, 0xF0, 0xDE,
    0xAD, 0xDE, 0xAD, 0xDE, 0xAD, 0xDE, 0xAD, 0x58, 0x58};
} // namespace

void CafeCoreinit::set_heap_mirror_defer(int mode) {
    g_heap_defer.store(mode, std::memory_order_relaxed);
}

CafeCoreinit::DeferStats CafeCoreinit::heap_mirror_defer_stats() {
    auto& c = defer_counters();
    DeferStats s;
    s.frees = c.frees.load(std::memory_order_relaxed);
    s.flushes = c.flushes.load(std::memory_order_relaxed);
    s.absorbed = c.absorbed.load(std::memory_order_relaxed);
    s.violations = c.violations.load(std::memory_order_relaxed);
    s.poisoned = c.poisoned.load(std::memory_order_relaxed);
    s.max_run = c.max_run.load(std::memory_order_relaxed);
    return s;
}

void CafeCoreinit::flush_deferred_heap_mirrors(uint32_t pc) {
    for (const auto& [handle, heap] : expanded_heaps_) {
        if (heap.fast) flush_deferred_mirror(heap, pc);
    }
}

void CafeCoreinit::flush_deferred_mirror(const ExpandedHeap& heap,
                                         uint32_t pc) {
    if (heap.defer_run == 0) {
        return;
    }
    const uint32_t run = heap.defer_run;
    const bool trace = heap_defer_trace() && run >= 256;
    const uint64_t t0 = trace ? framecost::now_ns() : 0;
    const size_t marks = heap.defer_pending.size();
    const bool walk = heap.defer_walk;
    // Reset first: the mirror calls below must not see a pending run.
    heap.defer_run = 0;
    heap.defer_walk = false;
    if (walk) {
        // Dropped block starts lose their shadow first (as the reference does
        // in the free that dropped them); then every free block's header is
        // written unless the shadow shows it is already in guest memory.
        for (const uint32_t a : heap.defer_dead) heap.mirror_shadow.erase(a);
        const auto& free = heap.fast->free;
        if (!free.empty()) {
            auto p = free.first();
            do {
                const auto f = fast_free_rec(free, p);
                mirror_block_fast(heap, free.at(p).address,
                                  ExpandedHeap::MirrorRec{f[0], f[1], f[2], f[3],
                                                          abi::kExpandedFreeTag, 0},
                                  pc);
            } while (free.next(p));
        }
        write_lists_fast(heap, pc, true);
    } else {
        // The reference's delta mirror over the run's marks (sorted, unique;
        // an address that is no longer a block drops its shadow entry).
        heap.mirror_dirty.insert(heap.mirror_dirty.end(),
                                 heap.defer_pending.begin(),
                                 heap.defer_pending.end());
        mirror_expanded_fast(heap, pc);
    }
    heap.defer_pending.clear();
    heap.defer_dead.clear();
    auto& c = defer_counters();
    c.flushes.fetch_add(1, std::memory_order_relaxed);
    if (run > c.max_run.load(std::memory_order_relaxed)) {
        c.max_run.store(run, std::memory_order_relaxed);
    }
    if (trace) {
        std::fprintf(stderr,
                     "HEAP-DEFER flush heap=%08X frees=%u marks=%zu walk=%d "
                     "free_blocks=%zu ns=%llu swap=%u\n",
                     heap.handle, run, marks, walk ? 1 : 0,
                     heap.fast->free.size(),
                     static_cast<unsigned long long>(framecost::now_ns() - t0),
                     heap.defer_swap);
    }
}

void CafeCoreinit::free_expanded_defer(ExpandedHeap& heap, uint32_t address,
                                       uint32_t pc, int mode) {
    auto& free = heap.fast->free;
    auto& used = heap.fast->used;
    const auto allocation = used.find(address);
    if (used.is_end(allocation)) {
        flush_deferred_mirror(heap, pc);  // the guest stops on the reference image
        fault("invalid expanded allocation", address, 4, pc);
    }
    const uint32_t swap = oplog::swap_counter().load(std::memory_order_relaxed);
    if (heap.defer_run != 0 &&
        (swap != heap.defer_swap || heap.defer_run >= kDeferMaxRun)) {
        flush_deferred_mirror(heap, pc);
    }
    if (heap.defer_run == 0) {
        heap.defer_swap = swap;
    }
    ++heap.defer_run;
    defer_counters().frees.fetch_add(1, std::memory_order_relaxed);
    const FreeBlock released{used.at(allocation).a.raw_address,
                             used.at(allocation).a.raw_size};
    used.erase(allocation);
    // The used-list neighbours' link fields changed: live allocations' headers
    // are written now, exactly as the reference writes them.
    {
        const auto next = used.lower_bound(address);
        auto prev = next;
        const bool has_prev = used.prev(prev);
        auto put_used = [&](FastUsed::Pos p) {
            const auto u = fast_used_rec(used, p);
            mirror_block_fast(heap, used.at(p).key - abi::kExpandedBlockSize,
                              ExpandedHeap::MirrorRec{u[0], u[1], u[2], u[3],
                                                      abi::kExpandedUsedTag, 0},
                              pc);
        };
        if (has_prev) put_used(prev);
        if (!used.is_end(next)) put_used(next);
    }
    // Free list: the single-search merge of NWIIU_HEAP_FREE_FAST (same lists
    // as the reference's insert / merge / erase sequence).
    auto position = free.lower_bound(released.address);
    auto before = position;
    const bool has_before = free.prev(before);
    const bool merge_before =
        has_before &&
        free.at(before).address + free.at(before).size == released.address;
    const bool has_after = !free.is_end(position);
    const bool merge_after =
        has_after && released.address + released.size == free.at(position).address;
    // Addresses that stop being block starts: the freed block's used header
    // when alignment padding put it after the raw start, the raw start when it
    // merges into the block before, and the absorbed block.
    uint32_t dead[3];
    int ndead = 0;
    if (address - abi::kExpandedBlockSize != released.address) {
        dead[ndead++] = address - abi::kExpandedBlockSize;
    }
    if (merge_before) dead[ndead++] = released.address;
    if (merge_after) {
        // Absorb: the free block about to be merged away keeps, inside the
        // merged block, the header the reference last wrote for it, which is
        // its header as of the previous operation.
        const uint32_t x = free.at(position).address;
        const auto f = fast_free_rec(free, position);
        mirror_block_fast(heap, x,
                          ExpandedHeap::MirrorRec{f[0], f[1], f[2], f[3],
                                                  abi::kExpandedFreeTag, 0},
                          pc);
        defer_counters().absorbed.fetch_add(1, std::memory_order_relaxed);
        dead[ndead++] = x;
    }
    FastFree::Pos at;
    if (merge_before && merge_after) {
        const FreeBlock b = free.at(before);
        const FreeBlock n = free.at(position);
        free.replace(before, {b.address, b.size + released.size + n.size});
        free.erase(position);
        at = free.find(b.address);  // the erase may have merged chunks
    } else if (merge_before) {
        const FreeBlock b = free.at(before);
        free.replace(before, {b.address, b.size + released.size});
        at = before;
    } else if (merge_after) {
        const FreeBlock n = free.at(position);
        free.replace(position, {released.address, released.size + n.size});
        at = position;
    } else {
        at = free.insert(position, released);
    }
    // Live free headers this free may have changed: the block and its list
    // neighbours (the reference's marks are these plus the dropped starts).
    uint32_t live[3];
    int nlive = 0;
    {
        auto q = at;
        if (free.prev(q)) live[nlive++] = free.at(q).address;
        live[nlive++] = free.at(at).address;
        q = at;
        if (free.next(q)) live[nlive++] = free.at(q).address;
    }
    for (int i = 0; i < ndead; ++i) heap.defer_dead.push_back(dead[i]);
    if (!heap.defer_walk) {
        auto& marks = heap.defer_pending;
        marks.insert(marks.end(), live, live + nlive);
        marks.insert(marks.end(), dead, dead + ndead);
        if (marks.size() > free.size() + 64) {
            heap.defer_walk = true;  // cheaper to rewrite every free header
            marks.clear();
        }
    }
    if (mode >= 2) {
        // Check: every pending header range lies inside one free block (so no
        // allocation, used header or heap handle byte is ever stale).
        auto inside_free = [&](uint32_t a) {
            auto p = free.lower_bound(a);
            if (free.is_end(p) || free.at(p).address != a) {
                if (!free.prev(p)) return false;
            }
            const auto& b = free.at(p);
            return a >= b.address &&
                   uint64_t{a} + abi::kExpandedBlockTagOffset + 2 <=
                       uint64_t{b.address} + b.size;
        };
        for (int i = 0; i < nlive + ndead; ++i) {
            const uint32_t a = i < nlive ? live[i] : dead[i - nlive];
            if (!inside_free(a)) {
                const uint64_t v = defer_counters().violations.fetch_add(
                    1, std::memory_order_relaxed);
                if (v < 8) {
                    std::fprintf(stderr,
                                 "HEAP-DEFER-CHECK violation heap=%08X "
                                 "addr=%08X free=%08X pc=%08X\n",
                                 heap.handle, a, address, pc);
                }
            }
        }
        if (mode >= 3) {
            // Poison the live pending headers until the flush (their shadow is
            // dropped and they are marked, so the flush rewrites them).
            for (int i = 0; i < nlive; ++i) {
                memory_.write_bytes(live[i], kDeferPoison, pc);
                heap.mirror_shadow.erase(live[i]);
            }
            defer_counters().poisoned.fetch_add(static_cast<uint64_t>(nlive),
                                                std::memory_order_relaxed);
        }
    }
    write_lists_fast(heap, pc, true);
}

void CafeCoreinit::free_expanded_fast(ExpandedHeap& heap, uint32_t address,
                                      uint32_t pc) {
    if (const int mode = heap_defer_mode();
        mode != 0 && heap.mirror_blocks && heap.mirror_primed &&
        delta_mirror_enabled() && incremental_mirror_enabled()) {
        free_expanded_defer(heap, address, pc, mode);
        return;
    }
    flush_deferred_mirror(heap, pc);  // a run left over from a mode change
    auto& free = heap.fast->free;
    auto& used = heap.fast->used;
    const auto allocation = used.find(address);
    if (used.is_end(allocation)) {
        fault("invalid expanded allocation", address, 4, pc);
    }
    const FreeBlock released{used.at(allocation).a.raw_address,
                             used.at(allocation).a.raw_size};
    fast_mark_used(heap, used, allocation);
    used.erase(allocation);
    auto position = free.lower_bound(released.address);
    // reference: mark_free_window(index - 1, index) before the insert
    fast_mark_free(heap, free, position, 1, 0);
    if (delta_mirror_enabled()) {
        heap.mirror_dirty.push_back(released.address);
    }
    if (free_fast_enabled()) {
        // Same final list and dirty set as the insert / merge / erase / find
        // sequence below, with one search instead of four: the merge cases
        // update the neighbour in place and the insert case reuses its position.
        auto before = position;
        const bool has_before = free.prev(before);
        const bool merge_before =
            has_before &&
            free.at(before).address + free.at(before).size == released.address;
        const bool has_after = !free.is_end(position);
        const bool merge_after =
            has_after &&
            released.address + released.size == free.at(position).address;
        FastFree::Pos at;
        if (merge_before && merge_after) {
            const FreeBlock b = free.at(before);
            const FreeBlock n = free.at(position);
            free.replace(before, {b.address, b.size + released.size + n.size});
            free.erase(position);
            at = free.find(b.address);  // the erase may have merged chunks
        } else if (merge_before) {
            const FreeBlock b = free.at(before);
            free.replace(before, {b.address, b.size + released.size});
            at = before;
        } else if (merge_after) {
            const FreeBlock n = free.at(position);
            free.replace(position, {released.address, released.size + n.size});
            at = position;
        } else {
            at = free.insert(position, released);
        }
        fast_mark_free(heap, free, at, 1, 1);
        mirror_expanded(heap, pc);
        return;
    }
    auto at = free.insert(position, released);
    uint32_t key = released.address;
    auto before = at;
    if (free.prev(before) &&
        free.at(before).address + free.at(before).size == released.address) {
        free.replace(before, {free.at(before).address,
                              free.at(before).size + released.size});
        key = free.at(before).address;
        free.erase(at);
    }
    at = free.find(key);
    auto after = at;
    if (free.next(after) &&
        free.at(at).address + free.at(at).size == free.at(after).address) {
        const uint32_t grown = free.at(at).size + free.at(after).size;
        free.replace(at, {key, grown});
        free.erase(after);
    }
    // reference: mark_free_around(index) after coalescing
    fast_mark_free(heap, free, free.find(key), 1, 1);
    mirror_expanded(heap, pc);
}

uint32_t CafeCoreinit::resize_expanded_fast(ExpandedHeap& heap,
                                            uint32_t address,
                                            uint32_t new_size, uint32_t pc) {
    flush_deferred_mirror(heap, pc);  // pm22
    auto& free = heap.fast->free;
    auto& used = heap.fast->used;
    const auto found = used.find(address);
    if (used.is_end(found)) {
        fault("invalid expanded allocation", address, 4, pc);
    }
    new_size = (new_size + 3u) & ~3u;
    if (new_size == 0) {
        new_size = 4;
    }
    const uint32_t minimum_split =
        heap.mirror_blocks ? abi::kExpandedBlockSize + 4 : 1;
    ExpandedAllocation block = used.at(found).a;
    const uint32_t current_end = block.raw_address + block.raw_size;
    const uint32_t wanted_end = address + new_size;
    if (wanted_end == current_end) {
        return new_size;
    }
    if (wanted_end < current_end) {
        if (current_end - wanted_end < minimum_split) {
            return block.size;  // too small to split off
        }
        const FreeBlock released{wanted_end, current_end - wanted_end};
        block.raw_size = wanted_end - block.raw_address;
        block.size = new_size;
        used.replace(found, UsedRec{address, block});
        fast_mark_used(heap, used, found);
        const auto position = free.lower_bound(released.address);
        fast_mark_free(heap, free, position, 1, 0);
        if (delta_mirror_enabled()) {
            heap.mirror_dirty.push_back(released.address);
        }
        auto at = free.insert(position, released);
        auto after = at;
        if (free.next(after) &&
            free.at(at).address + free.at(at).size == free.at(after).address) {
            const uint32_t grown = free.at(at).size + free.at(after).size;
            free.replace(at, {released.address, grown});
            free.erase(after);
        }
        fast_mark_free(heap, free, free.find(released.address), 1, 1);
        mirror_expanded(heap, pc);
        return new_size;
    }
    // Grow: needs a free block starting right after the allocation (addresses
    // are unique, so the reference's linear search finds this one).
    const auto f = free.find(current_end);
    if (free.is_end(f)) {
        return 0;
    }
    const FreeBlock fb = free.at(f);
    const uint32_t need = wanted_end - current_end;
    if (fb.size < need) {
        return 0;
    }
    uint32_t take = need;
    if (fb.size - need < minimum_split) {
        take = fb.size;
    }
    block.raw_size += take;
    block.size = block.raw_address + block.raw_size - address;
    used.replace(found, UsedRec{address, block});
    fast_mark_used(heap, used, found);
    fast_mark_free(heap, free, f, 1, 1);
    if (take == fb.size) {
        free.erase(f);
    } else {
        free.replace(f, {fb.address + take, fb.size - take});
    }
    fast_mark_free(heap, free, free.lower_bound(current_end), 1, 1);
    mirror_expanded(heap, pc);
    return block.size;
}

// heapscan NWIIU_HEAP_OPLOG wrappers (diagnostic; off = one cached test).
namespace {
template <typename Heaps>
void oplog_sizes(const Heaps& heaps, uint32_t handle, oplog::Record& r) {
    const auto found = heaps.find(handle);
    if (found != heaps.end()) {
        // hitches review: a NWIIU_HEAP_FAST heap keeps its blocks in the
        // chunked lists; the flat vector / map are empty for it.
        if (found->second.fast) {
            r.free_n = static_cast<uint32_t>(found->second.fast->free.size());
            r.used_n = static_cast<uint32_t>(found->second.fast->used.size());
        } else {
            r.free_n = static_cast<uint32_t>(found->second.free.size());
            r.used_n = static_cast<uint32_t>(found->second.allocated.size());
        }
    }
}
uint32_t oplog_ns(uint64_t t0) {
    const uint64_t d = framecost::now_ns() - t0;
    return d > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(d);
}
} // namespace

uint32_t CafeCoreinit::create_expanded_heap(uint32_t base, uint32_t size,
                                            uint32_t flags, uint32_t pc) {
    if (!oplog::on()) {
        return create_expanded_heap_impl(base, size, flags, pc);
    }
    const uint64_t t0 = framecost::now_ns();
    const uint32_t result = create_expanded_heap_impl(base, size, flags, pc);
    oplog::Record r{};
    r.ns = oplog_ns(t0);
    r.op = static_cast<uint8_t>(oplog::Op::create);
    r.handle = result;
    r.a = base;
    r.b = size;
    r.c = flags;
    r.result = result;
    oplog_sizes(expanded_heaps_, result, r);
    oplog::write(r);
    return result;
}

uint32_t CafeCoreinit::destroy_expanded_heap(uint32_t handle, uint32_t pc) {
    if (!oplog::on()) {
        return destroy_expanded_heap_impl(handle, pc);
    }
    const uint64_t t0 = framecost::now_ns();
    const uint32_t result = destroy_expanded_heap_impl(handle, pc);
    oplog::Record r{};
    r.ns = oplog_ns(t0);
    r.op = static_cast<uint8_t>(oplog::Op::destroy);
    r.handle = handle;
    r.result = result;
    oplog::write(r);
    return result;
}

uint32_t CafeCoreinit::allocate_expanded(uint32_t handle, uint32_t size,
                                         int32_t alignment, uint32_t pc) {
    if (!oplog::on()) {
        return allocate_expanded_impl(handle, size, alignment, pc);
    }
    const uint64_t t0 = framecost::now_ns();
    last_alloc_steps_ = 0;
    const uint32_t result = allocate_expanded_impl(handle, size, alignment, pc);
    oplog::Record r{};
    r.ns = oplog_ns(t0);
    r.op = static_cast<uint8_t>(oplog::Op::alloc);
    r.handle = handle;
    r.a = size;
    r.b = static_cast<uint32_t>(alignment);
    r.result = result;
    r.steps = last_alloc_steps_;
    oplog_sizes(expanded_heaps_, handle, r);
    oplog::write(r);
    return result;
}

void CafeCoreinit::free_expanded(uint32_t handle, uint32_t address,
                                 uint32_t pc) {
    if (!oplog::on()) {
        free_expanded_impl(handle, address, pc);
        return;
    }
    const uint64_t t0 = framecost::now_ns();
    free_expanded_impl(handle, address, pc);
    oplog::Record r{};
    r.ns = oplog_ns(t0);
    r.op = static_cast<uint8_t>(oplog::Op::free);
    r.handle = handle;
    r.a = address;
    oplog_sizes(expanded_heaps_, handle, r);
    oplog::write(r);
}

uint32_t CafeCoreinit::resize_expanded(uint32_t handle, uint32_t address,
                                       uint32_t new_size, uint32_t pc) {
    if (!oplog::on()) {
        return resize_expanded_impl(handle, address, new_size, pc);
    }
    const uint64_t t0 = framecost::now_ns();
    const uint32_t result = resize_expanded_impl(handle, address, new_size, pc);
    oplog::Record r{};
    r.ns = oplog_ns(t0);
    r.op = static_cast<uint8_t>(oplog::Op::resize);
    r.handle = handle;
    r.a = address;
    r.b = new_size;
    r.result = result;
    oplog_sizes(expanded_heaps_, handle, r);
    oplog::write(r);
    return result;
}

uint32_t CafeCoreinit::expanded_allocatable(uint32_t handle,
                                            int32_t alignment,
                                            uint32_t pc) const {
    const auto& heap = expanded_heap(handle, pc);
    uint32_t magnitude = alignment_magnitude(alignment, pc, handle);
    const uint32_t header =
        heap.mirror_blocks ? abi::kExpandedBlockSize : 0;
    if (heap.mirror_blocks) {
        magnitude = std::max(magnitude, uint32_t{4});
    }
    uint32_t largest = 0;
    const auto visit = [&](const FreeBlock& block) {
        if (block.size <= header) {
            return;
        }
        const uint32_t begin =
            align_up(block.address + header, magnitude, pc, handle);
        const uint32_t end = block.address + block.size;
        if (end > begin) {
            largest = std::max(largest, end - begin);
        }
    };
    if (heap.fast) {
        heap.fast->free.for_each(visit);
    } else {
        for (const auto& block : heap.free) {
            visit(block);
        }
    }
    return largest;
}

uint32_t CafeCoreinit::expanded_total_free(uint32_t handle,
                                           uint32_t pc) const {
    const auto& heap = expanded_heap(handle, pc);
    const uint32_t header =
        heap.mirror_blocks ? abi::kExpandedBlockSize : 0;
    uint64_t total = 0;
    const auto visit = [&](const FreeBlock& block) {
        if (block.size > header) {
            total += block.size - header;
        }
    };
    if (heap.fast) {
        heap.fast->free.for_each(visit);
    } else {
        for (const auto& block : heap.free) {
            visit(block);
        }
    }
    return static_cast<uint32_t>(total);
}

void CafeCoreinit::initialize_thread(uint32_t address, uint16_t id,
                                     int32_t priority, uint32_t stack_start,
                                     uint32_t stack_end) {
    validate_range(address, abi::kOsThreadSize, 0, MemoryAccess::write);
    abi::write_u64(memory_, address, abi::kOsContextTagOffset,
                   abi::kOsContextTag, 0);
    abi::write_u32(memory_, address, abi::kOsThreadTagOffset,
                   abi::kOsThreadTag, 0);
    abi::write_u8(memory_, address, abi::kOsThreadStateOffset,
                  abi::kThreadReady, 0);
    abi::write_u8(memory_, address, abi::kOsThreadAttrOffset, 7, 0);
    abi::write_u16(memory_, address, abi::kOsThreadIdOffset, id, 0);
    abi::write_u32(memory_, address, abi::kOsThreadPriorityOffset,
                   static_cast<uint32_t>(priority + 64), 0);
    abi::write_u32(memory_, address, abi::kOsThreadBasePriorityOffset,
                   static_cast<uint32_t>(priority + 64), 0);
    abi::write_u32(memory_, address, abi::kOsThreadStackStartOffset,
                   stack_start, 0);
    abi::write_u32(memory_, address, abi::kOsThreadStackEndOffset, stack_end,
                   0);
    abi::write_u32(memory_, address, abi::kOsThreadTypeOffset, 2, 0);
}

void CafeCoreinit::set_thread_state(uint32_t address, uint8_t state) {
    abi::write_u8(memory_, address, abi::kOsThreadStateOffset, state, 0);
}

void CafeCoreinit::init_mutex(uint32_t address, uint32_t pc) {
    if ((address & 3) != 0) {
        fault("invalid mutex alignment", address, abi::kOsMutexSize, pc);
    }
    validate_range(address, abi::kOsMutexSize, pc, MemoryAccess::write);
    for (uint32_t offset = 0; offset < abi::kOsMutexSize; ++offset) {
        memory_.write8(address + offset, 0, pc);
    }
    abi::write_u32(memory_, address, abi::kMutexTagOffset, abi::kOsMutexTag,
                   pc);
    mutexes_.insert_or_assign(address, MutexState{});
}
void CafeCoreinit::init_fast_mutex(uint32_t address, uint32_t name,
                                   uint32_t pc) {
    if (NWII_CACHED_GETENV("NWIIU_MUTEX_TRACE") != nullptr) {
        static uint32_t traces = 0;
        if (traces++ < 256) {
            std::fprintf(stderr,
                         "FASTMUTEX init address=%08X name=%08X pc=%08X\n",
                         address, name, pc);
        }
    }
    if ((address & 3) != 0) {
        fault("invalid fast mutex alignment", address, abi::kOsMutexSize, pc);
    }
    validate_range(address, abi::kOsMutexSize, pc, MemoryAccess::write);
    for (uint32_t offset = 0; offset < abi::kOsMutexSize; ++offset) {
        memory_.write8(address + offset, 0, pc);
    }
    abi::write_u32(memory_, address, abi::kMutexTagOffset,
                   abi::kOsFastMutexTag, pc);
    abi::write_u32(memory_, address, 0x04, name, pc);
    fast_mutexes_.insert_or_assign(address, FastMutexState{});
}
CafeCoreinit::MutexState& CafeCoreinit::mutex(uint32_t address, uint32_t pc) {
    if ((address & 3) != 0) {
        fault("invalid mutex alignment", address, abi::kOsMutexSize, pc);
    }
    validate_range(address, abi::kOsMutexSize, pc, MemoryAccess::read);
    const auto found = mutexes_.find(address);
       if (found == mutexes_.end() ||
        abi::read_u32(memory_, address, abi::kMutexTagOffset, pc) !=
            abi::kOsMutexTag) {
        fault("invalid mutex", address, abi::kOsMutexSize, pc);
    }
    return found->second;
}
CafeCoreinit::FastMutexState& CafeCoreinit::fast_mutex(
    uint32_t address, uint32_t pc) {
    if ((address & 3) != 0) {
        fault("invalid fast mutex alignment", address, abi::kOsMutexSize, pc);
    }
    validate_range(address, abi::kOsMutexSize, pc, MemoryAccess::read);
    auto found = fast_mutexes_.find(address);
    uint32_t tag =
        abi::read_u32(memory_, address, abi::kMutexTagOffset, pc);
    // Some Cafe libraries use statically zero-initialized fast mutexes and
    // acquire them before their explicit init path has run.
    if (found == fast_mutexes_.end() && tag == 0) {
        init_fast_mutex(address, 0, pc);
        found = fast_mutexes_.find(address);
        tag = abi::read_u32(memory_, address, abi::kMutexTagOffset, pc);
    }
    if (found == fast_mutexes_.end() || tag != abi::kOsFastMutexTag) {
        if (NWII_CACHED_GETENV("NWIIU_MUTEX_TRACE") != nullptr) {
            std::fprintf(stderr,
                         "FASTMUTEX invalid address=%08X pc=%08X tag=%08X "
                         "known=%u\n",
                         address, pc,
                         tag,
                         found != fast_mutexes_.end());
        }
        fault("invalid fast mutex", address, abi::kOsMutexSize, pc);
    }
    return found->second;
}
bool CafeCoreinit::waiter_before(const MutexWaiter& left,
                                 const MutexWaiter& right) {
    return left.priority < right.priority ||
           (left.priority == right.priority &&
            left.sequence < right.sequence);
}

void CafeCoreinit::mirror_thread_queue(
    uint32_t base, uint32_t head_offset,
    const std::vector<MutexWaiter>& waiters, uint32_t pc) {
    uint32_t head = 0;
    uint32_t tail = 0;
    if (!waiters.empty()) {
        head = std::min_element(waiters.begin(), waiters.end(),
                                waiter_before)
                   ->thread;
        tail = std::max_element(waiters.begin(), waiters.end(),
                                waiter_before)
                   ->thread;
    }
    abi::write_u32(memory_, base, head_offset, head, pc);
    abi::write_u32(memory_, base, head_offset + 4, tail, pc);
}

void CafeCoreinit::mirror_mutex(uint32_t address, const MutexState& state,
                                uint32_t pc) {
    mirror_thread_queue(address, abi::kMutexQueueHeadOffset, state.waiters,
                        pc);
    abi::write_u32(memory_, address, abi::kMutexOwnerOffset, state.owner, pc);
    abi::write_u32(memory_, address, abi::kMutexRecursionOffset,
                   state.recursion, pc);
}
void CafeCoreinit::mirror_fast_mutex(
    uint32_t address, const FastMutexState& state, uint32_t pc) {
    // Fast mutexes have owner/count fields before their compact wait queue;
    // the OSMutex queue offsets would overwrite those fields.
    mirror_thread_queue(address, abi::kFastMutexQueueHeadOffset,
                        state.waiters, pc);
    abi::write_u32(memory_, address, abi::kFastMutexOwnerOffset, state.owner,
                   pc);
    abi::write_u32(memory_, address, abi::kFastMutexRecursionOffset,
                   state.recursion, pc);
}
HleAction CafeCoreinit::lock_mutex(uint32_t address, CPUContext& cpu) {
    auto& state = mutex(address, cpu.pc);
    if (machine_ == nullptr) {
        fault("mutex requires Cafe scheduler", address, abi::kOsMutexSize,
              cpu.pc);
    }
    const uint32_t current = machine_->current_thread_address();
    if (state.owner == 0) {
        state.owner = current;
        state.recursion = 1;
        state.granted = 0;
        mirror_mutex(address, state, cpu.pc);
        return HleAction::return_to_lr;
    }
    if (state.owner == current) {
        if (state.granted == current) {
            state.granted = 0;
        } else {
            if (state.recursion == std::numeric_limits<uint32_t>::max()) {
                fault("mutex recursion overflow", address,
                      abi::kOsMutexSize, cpu.pc);
            }
            ++state.recursion;
        }
        mirror_mutex(address, state, cpu.pc);
        return HleAction::return_to_lr;
    }

    const auto waiting = std::find_if(
        state.waiters.begin(), state.waiters.end(),
        [current](const MutexWaiter& waiter) {
            return waiter.thread == current;
        });
    if (waiting == state.waiters.end()) {
        state.waiters.push_back(
            {current, machine_->current_thread_priority(),
             wait_sequence_++});
    }
    mirror_mutex(address, state, cpu.pc);
    machine_->block_current(address);
    return HleAction::reschedule;
}

HleAction CafeCoreinit::try_lock_mutex(uint32_t address, CPUContext& cpu) {
    auto& state = mutex(address, cpu.pc);
    if (machine_ == nullptr) {
        fault("mutex requires Cafe scheduler", address, abi::kOsMutexSize,
              cpu.pc);
    }
    const uint32_t current = machine_->current_thread_address();
    if (state.owner != 0 && state.owner != current) {
        cpu.gpr[3] = 0;
        return HleAction::return_to_lr;
    }
    if (state.owner == current &&
        state.recursion == std::numeric_limits<uint32_t>::max()) {
        fault("mutex recursion overflow", address, abi::kOsMutexSize, cpu.pc);
    }
    validate_range(address, abi::kOsMutexSize, cpu.pc, MemoryAccess::write);
    if (state.owner == 0) {
        state.owner = current;
        state.recursion = 1;
        state.granted = 0;
    } else {
        ++state.recursion;
    }
    mirror_mutex(address, state, cpu.pc);
    cpu.gpr[3] = 1;
    return HleAction::return_to_lr;
}

HleAction CafeCoreinit::unlock_mutex(uint32_t address, CPUContext& cpu) {
    auto& state = mutex(address, cpu.pc);
    if (machine_ == nullptr ||
        state.owner != machine_->current_thread_address()) {
        fault("mutex unlock by non-owner", address, abi::kOsMutexSize,
              cpu.pc);
    }
    if (state.recursion > 1) {
        --state.recursion;
        mirror_mutex(address, state, cpu.pc);
        return HleAction::return_to_lr;
    }
    if (state.waiters.empty()) {
        state.owner = 0;
        state.recursion = 0;
        state.granted = 0;
        mirror_mutex(address, state, cpu.pc);
        return HleAction::return_to_lr;
    }

    const auto next = std::min_element(state.waiters.begin(),
                                       state.waiters.end(), waiter_before);
    const uint32_t woken = next->thread;
    state.waiters.erase(next);
    state.owner = woken;
    state.recursion = 1;
    state.granted = woken;
    mirror_mutex(address, state, cpu.pc);
    machine_->wake_thread(woken);
    return HleAction::return_to_lr;
}
HleAction CafeCoreinit::lock_fast_mutex(uint32_t address,
                                        CPUContext& cpu) {
    auto& state = fast_mutex(address, cpu.pc);
    if (machine_ == nullptr) {
        fault("fast mutex requires Cafe scheduler", address,
              abi::kOsMutexSize, cpu.pc);
    }

    const uint32_t current = machine_->current_thread_address();

    if (state.owner == 0) {
        state.owner = current;
        state.recursion = 1;
        state.granted = 0;
        mirror_fast_mutex(address, state, cpu.pc);
        return HleAction::return_to_lr;
    }

    if (state.owner == current) {
        if (state.granted == current) {
            state.granted = 0;
        } else {
            if (state.recursion == std::numeric_limits<uint32_t>::max()) {
                fault("fast mutex recursion overflow", address,
                      abi::kOsMutexSize, cpu.pc);
            }
            ++state.recursion;
        }
        mirror_fast_mutex(address, state, cpu.pc);
        return HleAction::return_to_lr;
    }

    const auto waiting = std::find_if(
        state.waiters.begin(), state.waiters.end(),
        [current](const MutexWaiter& waiter) {
            return waiter.thread == current;
        });

    if (waiting == state.waiters.end()) {
        state.waiters.push_back(
            {current, machine_->current_thread_priority(),
             wait_sequence_++});
    }

    mirror_fast_mutex(address, state, cpu.pc);
    machine_->block_current(address);
    return HleAction::reschedule;
}
HleAction CafeCoreinit::unlock_fast_mutex(uint32_t address,
                                          CPUContext& cpu) {
    auto& state = fast_mutex(address, cpu.pc);

    if (machine_ == nullptr) {
        fault("fast mutex requires Cafe scheduler", address,
              abi::kOsMutexSize, cpu.pc);
    }
    if (state.owner != machine_->current_thread_address()) {
        // Cemu ignores non-owner fast-mutex unlocks observed in this title.
        return HleAction::return_to_lr;
    }
    if (state.recursion > 1) {
        --state.recursion;
        mirror_fast_mutex(address, state, cpu.pc);
        return HleAction::return_to_lr;
    }

    if (state.waiters.empty()) {
        state.owner = 0;
        state.recursion = 0;
        state.granted = 0;
        mirror_fast_mutex(address, state, cpu.pc);
        return HleAction::return_to_lr;
    }

    const auto next = std::min_element(
        state.waiters.begin(), state.waiters.end(), waiter_before);

    const uint32_t woken = next->thread;
    state.waiters.erase(next);
    state.owner = woken;
    state.recursion = 1;
    state.granted = woken;

    mirror_fast_mutex(address, state, cpu.pc);
    machine_->wake_thread(woken);

    return HleAction::return_to_lr;
}
uint32_t CafeCoreinit::pointer_to_mutex(CPUContext& cpu,
                                        GuestMemory& memory) const {
    const uint32_t pointer = cpu.gpr[3];
    if ((pointer & 3) != 0) {
        fault("invalid GHS mutex pointer alignment", pointer, 4, cpu.pc);
    }
    validate_range(pointer, 4, cpu.pc, MemoryAccess::read);
    return memory.read32(pointer, cpu.pc);
}

CafeCoreinit::MessageQueueState& CafeCoreinit::message_queue(uint32_t address,
                                                             uint32_t pc) {
    validate_range(address, abi::kOsMessageQueueSize, pc, MemoryAccess::read);
    const auto found = message_queues_.find(address);
    if (found == message_queues_.end() ||
        abi::read_u32(memory_, address, abi::kMessageQueueTagOffset, pc) !=
            abi::kOsMessageQueueTag) {
        fault("invalid message queue", address, abi::kOsMessageQueueSize, pc);
    }
    return found->second;
}

CafeCoreinit::EventState& CafeCoreinit::event(uint32_t address, uint32_t pc) {
    validate_range(address, abi::kOsEventSize, pc, MemoryAccess::read);
    const auto found = events_.find(address);
    if (found == events_.end() ||
        abi::read_u32(memory_, address, 0, pc) != abi::kOsEventTag) {
        fault("invalid event", address, abi::kOsEventSize, pc);
    }
    return found->second;
}

HleAction CafeCoreinit::wait_event(CPUContext& cpu) {
    const uint32_t address = cpu.gpr[3];
    auto& state = event(address, cpu.pc);
    if (machine_ == nullptr) {
        fault("event requires Cafe scheduler", address, abi::kOsEventSize,
              cpu.pc);
    }
    validate_range(address, abi::kOsEventSize, cpu.pc, MemoryAccess::write);
    const uint32_t mode =
        abi::read_u32(memory_, address, abi::kEventModeOffset, cpu.pc);
    if (mode > 1) {
        fault("invalid event mode", address, abi::kOsEventSize, cpu.pc);
    }
    const uint32_t current = machine_->current_thread_address();
    static uint32_t wait_trace_count = 0;
    const bool trace_wait = NWII_CACHED_GETENV("NWIIU_EVENT_TRACE") != nullptr &&
                            wait_trace_count++ < 160;
    if (trace_wait) {
        uint32_t r29_target = 0;
        uint32_t r30_field_34 = 0;
        uint32_t r31_head = 0;
        uint32_t r31_callback = 0;
        uint32_t r31_pending = 0;
        std::array<uint32_t, 4> r30_progress{};
        try {
            r29_target = memory_.read32(cpu.gpr[29], cpu.pc);
            r30_field_34 = memory_.read32(cpu.gpr[30] + 0x34, cpu.pc);
            if (address == 0x4DEA6418u || address == 0x4DEA648Cu) {
                r31_head = memory_.read32(cpu.gpr[31], cpu.pc);
                if (r31_head != 0) {
                    r31_callback = memory_.read32(r31_head + 12, cpu.pc);
                }
                r31_pending = memory_.read32(cpu.gpr[31] + 32, cpu.pc);
            }
        } catch (const GuestFault&) {
        }
        for (size_t index = 0; index < r30_progress.size(); ++index) {
            try {
                r30_progress[index] = memory_.read32(
                    cpu.gpr[30] + 0x80 + static_cast<uint32_t>(index * 4),
                    cpu.pc);
            } catch (const GuestFault&) {
                break;
            }
        }
        std::fprintf(stderr,
                     "EVENT_WAIT thread=%08X event=%08X lr=%08X mode=%u "
                     "value=%u waiters=%zu r29=%08X r29_value=%08X "
                     "r30=%08X r30_34=%08X progress=%08X,%08X,%08X,%08X "
                     "r31=%08X head=%08X callback=%08X pending=%08X\n",
                     current, address, cpu.lr, mode,
                     abi::read_u32(memory_, address,
                                   abi::kEventValueOffset, cpu.pc),
                     state.waiters.size(), cpu.gpr[29], r29_target,
                     cpu.gpr[30], r30_field_34, r30_progress[0],
                     r30_progress[1], r30_progress[2], r30_progress[3],
                     cpu.gpr[31], r31_head, r31_callback, r31_pending);
    }
    const auto granted =
        std::find(state.granted.begin(), state.granted.end(), current);
    if (granted != state.granted.end()) {
        state.granted.erase(granted);
        return HleAction::return_to_lr;
    }
    if (abi::read_u32(memory_, address, abi::kEventValueOffset, cpu.pc) != 0) {
        if (mode == 1) {
            abi::write_u32(memory_, address, abi::kEventValueOffset, 0,
                           cpu.pc);
        }
        return HleAction::return_to_lr;
    }
    if (std::none_of(
            state.waiters.begin(), state.waiters.end(),
            [current](const MutexWaiter& waiter) {
                return waiter.thread == current;
            })) {
        state.waiters.push_back(
            {current, machine_->current_thread_priority(), wait_sequence_++});
        mirror_thread_queue(address, abi::kEventQueueOffset, state.waiters,
                            cpu.pc);
    }
    if (trace_wait) {
        std::fprintf(stderr, "EVENT_WAIT_BLOCK thread=%08X event=%08X\n",
                     current, address);
    }
    machine_->block_current(address);
    return HleAction::reschedule;
}

uint64_t CafeCoreinit::pair_argument(const CPUContext& cpu,
                                     uint32_t first) const {
    // EABI: a 64-bit argument after one 32-bit argument starts at the next
    // odd register (r5:r6), r4 is skipped. The legacy read took r4:r5.
    const uint32_t hi = pair_abi_ ? first : first - 1;
    return (static_cast<uint64_t>(cpu.gpr[hi]) << 32) | cpu.gpr[hi + 1];
}

uint64_t CafeCoreinit::wait_timeout_argument(const CPUContext& cpu) const {
    return pair_argument(cpu, 5);
}

HleAction CafeCoreinit::wait_event_with_timeout(CPUContext& cpu) {
    const uint32_t address = cpu.gpr[3];
    auto& state = event(address, cpu.pc);
    if (machine_ == nullptr) {
        fault("event requires Cafe scheduler", address, abi::kOsEventSize,
              cpu.pc);
    }
    validate_range(address, abi::kOsEventSize, cpu.pc, MemoryAccess::write);
    const uint32_t mode =
        abi::read_u32(memory_, address, abi::kEventModeOffset, cpu.pc);
    if (mode > 1) {
        fault("invalid event mode", address, abi::kOsEventSize, cpu.pc);
    }
    const uint32_t current = machine_->current_thread_address();
    const auto granted =
        std::find(state.granted.begin(), state.granted.end(), current);
    if (granted != state.granted.end()) {
        state.granted.erase(granted);
        state.timed_wait_deadlines.erase(current);
        cpu.gpr[3] = 1;
        return HleAction::return_to_lr;
    }

    const auto deadline = state.timed_wait_deadlines.find(current);
    if (abi::read_u32(memory_, address, abi::kEventValueOffset, cpu.pc) != 0) {
        if (mode == 1) {
            abi::write_u32(memory_, address, abi::kEventValueOffset, 0,
                           cpu.pc);
        }
        state.timed_wait_deadlines.erase(current);
        cpu.gpr[3] = 1;
        return HleAction::return_to_lr;
    }

    const uint64_t now = machine_->current_time_ticks();
    if (deadline != state.timed_wait_deadlines.end() &&
        now >= deadline->second) {
        std::erase_if(state.waiters, [current](const MutexWaiter& waiter) {
            return waiter.thread == current;
        });
        state.timed_wait_deadlines.erase(deadline);
        mirror_thread_queue(address, abi::kEventQueueOffset, state.waiters,
                            cpu.pc);
        cpu.gpr[3] = 0;
        return HleAction::return_to_lr;
    }

    uint64_t timeout = 0;
    if (deadline == state.timed_wait_deadlines.end()) {
        timeout = wait_timeout_argument(cpu);
        if (static_cast<int64_t>(timeout) <= 0) {
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        }
        timeout = static_cast<uint64_t>(static_cast<int64_t>(timeout));
        state.timed_wait_deadlines.emplace(
            current,
            timeout > std::numeric_limits<uint64_t>::max() - now
                ? std::numeric_limits<uint64_t>::max()
                : now + timeout);
        state.waiters.push_back(
            {current, machine_->current_thread_priority(), wait_sequence_++});
        mirror_thread_queue(address, abi::kEventQueueOffset, state.waiters,
                            cpu.pc);
    } else {
        timeout = deadline->second - now;
    }

    machine_->sleep_current_on(address, timeout);
    return HleAction::reschedule;
}

HleAction CafeCoreinit::signal_event(CPUContext& cpu, bool all) {
    const uint32_t address = cpu.gpr[3];
    auto& state = event(address, cpu.pc);
    if (machine_ == nullptr) {
        fault("event requires Cafe scheduler", address, abi::kOsEventSize,
              cpu.pc);
    }
    validate_range(address, abi::kOsEventSize, cpu.pc, MemoryAccess::write);
    const uint32_t mode =
        abi::read_u32(memory_, address, abi::kEventModeOffset, cpu.pc);
    if (mode > 1) {
        fault("invalid event mode", address, abi::kOsEventSize, cpu.pc);
    }
    std::erase_if(state.waiters, [&](const MutexWaiter& waiter) {
        const auto timed = state.timed_wait_deadlines.find(waiter.thread);
        if (timed == state.timed_wait_deadlines.end() ||
            machine_->is_waiting_on(waiter.thread, address)) {
            return false;
        }
        state.timed_wait_deadlines.erase(timed);
        return true;
    });
    if (NWII_CACHED_GETENV("NWIIU_EVENT_TRACE") != nullptr &&
        address == 0x4DEA6418u) {
        uint32_t head = 0;
        uint32_t callback = 0;
        uint32_t pending = 0;
        try {
            head = memory_.read32(0x4DEA63ECu, cpu.pc);
            if (head != 0) {
                callback = memory_.read32(head + 12, cpu.pc);
            }
            pending = memory_.read32(0x4DEA640Cu, cpu.pc);
        } catch (const GuestFault&) {
        }
        std::fprintf(stderr,
                     "EVENT_WORK_SIGNAL thread=%08X pc=%08X head=%08X "
                     "callback=%08X pending=%08X waiters=%zu\n",
                     machine_->current_thread_address(), cpu.pc, head,
                     callback, pending, state.waiters.size());
    }
    if (NWII_CACHED_GETENV("NWIIU_EVENT_TRACE") != nullptr &&
        !state.waiters.empty()) {
        std::fprintf(stderr,
                     "EVENT_SIGNAL address=%08X thread=%08X pc=%08X "
                     "mode=%u waiters=%zu all=%u\n",
                     address, machine_->current_thread_address(), cpu.pc,
                     mode, state.waiters.size(), all ? 1u : 0u);
    }
    if (abi::read_u32(memory_, address, abi::kEventValueOffset, cpu.pc) != 0) {
        return HleAction::return_to_lr;
    }
    if (state.waiters.empty()) {
        abi::write_u32(memory_, address, abi::kEventValueOffset, 1, cpu.pc);
        return HleAction::return_to_lr;
    }

    if (mode == 1 && !all) {
        const auto next = std::min_element(state.waiters.begin(),
                                           state.waiters.end(), waiter_before);
        const uint32_t thread = next->thread;
        state.waiters.erase(next);
        state.granted.push_back(thread);
        mirror_thread_queue(address, abi::kEventQueueOffset, state.waiters,
                            cpu.pc);
        machine_->wake_thread(thread);
    } else {
        if (mode == 0) {
            abi::write_u32(memory_, address, abi::kEventValueOffset, 1,
                           cpu.pc);
        }
        for (const auto& waiter : state.waiters) {
            if (mode == 1) {
                state.granted.push_back(waiter.thread);
            }
            machine_->wake_thread(waiter.thread);
        }
        state.waiters.clear();
        mirror_thread_queue(address, abi::kEventQueueOffset, state.waiters,
                            cpu.pc);
    }
    cpu.pc = cpu.lr;
    return HleAction::reschedule;
}


HleAction CafeCoreinit::send_message(CPUContext& cpu) {
    const uint32_t queue = cpu.gpr[3];
    const uint32_t message = cpu.gpr[4];
    const uint32_t flags = cpu.gpr[5];
    auto& state = message_queue(queue, cpu.pc);
    if (machine_ == nullptr) {
        fault("message queue requires Cafe scheduler", queue,
              abi::kOsMessageQueueSize, cpu.pc);
    }
    validate_range(queue, abi::kOsMessageQueueSize, cpu.pc,
                   MemoryAccess::write);
    const uint32_t messages = abi::read_u32(
        memory_, queue, abi::kMessageQueueMessagesOffset, cpu.pc);
    const uint32_t size =
        abi::read_u32(memory_, queue, abi::kMessageQueueSizeOffset, cpu.pc);
    const uint32_t first =
        abi::read_u32(memory_, queue, abi::kMessageQueueFirstOffset, cpu.pc);
    const uint32_t used =
        abi::read_u32(memory_, queue, abi::kMessageQueueUsedOffset, cpu.pc);
    if (used > size || (size != 0 && first >= size)) {
        fault("corrupt message queue ring", queue, abi::kOsMessageQueueSize,
              cpu.pc);
    }
    const uint64_t buffer_bytes = uint64_t{size} * abi::kOsMessageSize;
    if (buffer_bytes > std::numeric_limits<uint32_t>::max()) {
        fault("message buffer overflow", messages, abi::kOsMessageSize,
              cpu.pc, MemoryAccess::write);
    }
    memory_.validate_range(messages, static_cast<uint32_t>(buffer_bytes),
                           cpu.pc, MemoryAccess::write);
    memory_.validate_range(message, abi::kOsMessageSize, cpu.pc,
                           MemoryAccess::read);

    const uint32_t current = machine_->current_thread_address();
    const auto self = std::find_if(
        state.send_waiters.begin(), state.send_waiters.end(),
        [current](const MutexWaiter& waiter) {
            return waiter.thread == current;
        });
    if (used == size) {
        if ((flags & abi::kMessageFlagBlocking) == 0) {
            trace_message_queue(memory_, *machine_, cpu, "send-full",
                                queue, message, flags, used, size, true);
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        }
        if (self == state.send_waiters.end()) {
            state.send_waiters.push_back(
                {current, machine_->current_thread_priority(),
                 wait_sequence_++});
            mirror_thread_queue(queue, abi::kMessageQueueSendQueueOffset,
                                state.send_waiters, cpu.pc);
        }
        trace_message_queue(memory_, *machine_, cpu, "send-block",
                            queue, message, flags, used, size, true);
        machine_->block_current(queue);
        return HleAction::reschedule;
    }
    if (self != state.send_waiters.end()) {
        state.send_waiters.erase(self);
        mirror_thread_queue(queue, abi::kMessageQueueSendQueueOffset,
                            state.send_waiters, cpu.pc);
    }

    uint32_t slot;
    if ((flags & abi::kMessageFlagHighPriority) != 0) {
        slot = first == 0 ? size - 1 : first - 1;
        abi::write_u32(memory_, queue, abi::kMessageQueueFirstOffset, slot,
                       cpu.pc);
    } else {
        slot = (first + used) % size;
    }
    const uint32_t destination = messages + slot * abi::kOsMessageSize;
    for (uint32_t offset = 0; offset < abi::kOsMessageSize; ++offset) {
        memory_.write8(destination + offset,
                       memory_.read8(message + offset, cpu.pc), cpu.pc);
    }
    abi::write_u32(memory_, queue, abi::kMessageQueueUsedOffset, used + 1,
                   cpu.pc);
    trace_message_queue(memory_, *machine_, cpu, "send",
                        queue, message, flags, used, size, true);
    cpu.gpr[3] = 1;
    if (!state.recv_waiters.empty()) {
        const auto woken = std::min_element(state.recv_waiters.begin(),
                                            state.recv_waiters.end(),
                                            waiter_before);
        const uint32_t thread = woken->thread;
        state.recv_waiters.erase(woken);
        mirror_thread_queue(queue, abi::kMessageQueueRecvQueueOffset,
                            state.recv_waiters, cpu.pc);
        machine_->wake_thread(thread);
        cpu.pc = cpu.lr;
        return HleAction::reschedule;
    }
    return HleAction::return_to_lr;
}

HleAction CafeCoreinit::receive_message(CPUContext& cpu) {
    const uint32_t queue = cpu.gpr[3];
    const uint32_t message = cpu.gpr[4];
    const uint32_t flags = cpu.gpr[5];
    auto& state = message_queue(queue, cpu.pc);
    if (machine_ == nullptr) {
        fault("message queue requires Cafe scheduler", queue,
              abi::kOsMessageQueueSize, cpu.pc);
    }
    validate_range(queue, abi::kOsMessageQueueSize, cpu.pc,
                   MemoryAccess::write);
    const uint32_t messages = abi::read_u32(
        memory_, queue, abi::kMessageQueueMessagesOffset, cpu.pc);
    const uint32_t size =
        abi::read_u32(memory_, queue, abi::kMessageQueueSizeOffset, cpu.pc);
    const uint32_t first =
        abi::read_u32(memory_, queue, abi::kMessageQueueFirstOffset, cpu.pc);
    const uint32_t used =
        abi::read_u32(memory_, queue, abi::kMessageQueueUsedOffset, cpu.pc);
    if (used > size || (size != 0 && first >= size)) {
        fault("corrupt message queue ring", queue, abi::kOsMessageQueueSize,
              cpu.pc);
    }
    const uint64_t buffer_bytes = uint64_t{size} * abi::kOsMessageSize;
    if (buffer_bytes > std::numeric_limits<uint32_t>::max()) {
        fault("message buffer overflow", messages, abi::kOsMessageSize,
              cpu.pc);
    }
    memory_.validate_range(messages, static_cast<uint32_t>(buffer_bytes),
                           cpu.pc, MemoryAccess::read);
    memory_.validate_range(message, abi::kOsMessageSize, cpu.pc,
                           MemoryAccess::write);

    const uint32_t current = machine_->current_thread_address();
    const auto self = std::find_if(
        state.recv_waiters.begin(), state.recv_waiters.end(),
        [current](const MutexWaiter& waiter) {
            return waiter.thread == current;
        });
    if (used == 0) {
        if ((flags & abi::kMessageFlagBlocking) == 0) {
            trace_message_queue(memory_, *machine_, cpu, "recv-empty",
                                queue, message, flags, used, size, false);
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        }
        if (self == state.recv_waiters.end()) {
            state.recv_waiters.push_back(
                {current, machine_->current_thread_priority(),
                 wait_sequence_++});
            mirror_thread_queue(queue, abi::kMessageQueueRecvQueueOffset,
                                state.recv_waiters, cpu.pc);
        }
        trace_message_queue(memory_, *machine_, cpu, "recv-block",
                            queue, message, flags, used, size, false);
        machine_->block_current(queue);
        return HleAction::reschedule;
    }
    if (self != state.recv_waiters.end()) {
        state.recv_waiters.erase(self);
        mirror_thread_queue(queue, abi::kMessageQueueRecvQueueOffset,
                            state.recv_waiters, cpu.pc);
    }

    const uint32_t source = messages + first * abi::kOsMessageSize;
    for (uint32_t offset = 0; offset < abi::kOsMessageSize; ++offset) {
        memory_.write8(message + offset,
                       memory_.read8(source + offset, cpu.pc), cpu.pc);
    }
    abi::write_u32(memory_, queue, abi::kMessageQueueFirstOffset,
                   (first + 1) % size, cpu.pc);
    abi::write_u32(memory_, queue, abi::kMessageQueueUsedOffset, used - 1,
                   cpu.pc);
    trace_message_queue(memory_, *machine_, cpu, "recv",
                        queue, message, flags, used, size, true);
    cpu.gpr[3] = 1;
    if (!state.send_waiters.empty()) {
        const auto woken = std::min_element(state.send_waiters.begin(),
                                            state.send_waiters.end(),
                                            waiter_before);
        const uint32_t thread = woken->thread;
        state.send_waiters.erase(woken);
        mirror_thread_queue(queue, abi::kMessageQueueSendQueueOffset,
                            state.send_waiters, cpu.pc);
        machine_->wake_thread(thread);
        cpu.pc = cpu.lr;
        return HleAction::reschedule;
    }
    return HleAction::return_to_lr;
}

void CafeCoreinit::register_handlers(CafeRuntime& runtime) {
runtime.register_handler(
    "coreinit", "MCP_Open",
    [](CPUContext& cpu, GuestMemory&) {
        cpu.gpr[3] = 1;
        return HleAction::return_to_lr;
    });
    image_.imports.try_emplace(
        kErreulaStub, ImportTarget{"erreula", "unrendered_stub"});
image_.imports.try_emplace(
    kOSExitThreadStub, ImportTarget{"coreinit", "OSExitThread"});
    {
        auto keyboard = std::make_shared<CafeSwkbd>(CafeSwkbd::Config::from_env());
        for (uint32_t i = 0; i < CafeSwkbd::stub_count(); ++i) {
            image_.imports.try_emplace(
                CafeSwkbd::stub_address_at(i),
                ImportTarget{"swkbd", CafeSwkbd::stub_symbol(i)});
        }
        CafeSwkbd::register_handlers(runtime, std::move(keyboard));
    }
    runtime.register_handler(
        "erreula", "unrendered_stub",
        [](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
runtime.register_handler(
    "coreinit", "MCP_GetSysProdSettings",
    [](CPUContext& cpu, GuestMemory& memory) {
        constexpr uint32_t settings_size = 0x46;
        const uint32_t output = cpu.gpr[4];

        if (cpu.gpr[3] != 1 || output == 0) {
            cpu.gpr[3] = static_cast<uint32_t>(-1);
            return HleAction::return_to_lr;
        }

        memory.validate_range(output, settings_size, cpu.pc,
                              MemoryAccess::write);

        for (uint32_t i = 0; i < settings_size; ++i) {
            memory.write8(output + i, 0, cpu.pc);
        }

        memory.write32(output + 0x00, 0x04, cpu.pc);
        memory.write32(output + 0x08, 0x04, cpu.pc);

        memory.write8(output + 0x10, 'P', cpu.pc);
        memory.write8(output + 0x11, 'A', cpu.pc);
        memory.write8(output + 0x12, 'L', cpu.pc);

        cpu.gpr[3] = 0;
        return HleAction::return_to_lr;
    });
runtime.register_handler(
    "coreinit", "MCP_Close",
    [](CPUContext& cpu, GuestMemory&) {
        cpu.gpr[3] = 0;
        return HleAction::return_to_lr;
    });
runtime.register_handler(
    "coreinit", "IMIsAPDEnabledBySysSettings",
    [](CPUContext& cpu, GuestMemory&) {
        cpu.gpr[3] = 0;
        return HleAction::return_to_lr;
    });
    image_.imports.try_emplace(
        kYaz0Decompress, ImportTarget{"runtime", "Yaz0Decompress"});
    runtime.register_handler(
        "runtime", "Yaz0Decompress",
        [](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t destination = cpu.gpr[3];
            const uint32_t source = cpu.gpr[4];
            if (memory.read32(source, cpu.pc) != 0x59617A30) {
                throw GuestFault("invalid Yaz0 header", source, 4, cpu.pc,
                                 MemoryAccess::read);
            }
            const uint32_t output_size = memory.read32(source + 4, cpu.pc);
            memory.validate_range(destination, output_size, cpu.pc,
                                  MemoryAccess::write);
            uint32_t input = source + 16;
            uint32_t output = destination;
            uint32_t code = 0;
            uint32_t bits = 0;
            while (output - destination < output_size) {
                if (bits == 0) {
                    code = memory.read8(input++, cpu.pc);
                    bits = 8;
                }
                if ((code & 0x80) != 0) {
                    memory.write8(output++, memory.read8(input++, cpu.pc),
                                  cpu.pc);
                } else {
                    const uint32_t first = memory.read8(input++, cpu.pc);
                    const uint32_t second = memory.read8(input++, cpu.pc);
                    uint32_t count = first >> 4;
                    count = count == 0
                                ? memory.read8(input++, cpu.pc) + 0x12
                                : count + 2;
                    const uint32_t distance =
                        ((first & 0xF) << 8) | second;
                    if (distance >= output - destination) {
                        throw GuestFault("invalid Yaz0 back-reference", input,
                                         1, cpu.pc, MemoryAccess::read);
                    }
                    uint32_t copy = output - distance - 1;
                    while (count-- != 0 &&
                           output - destination < output_size) {
                        memory.write8(output++, memory.read8(copy++, cpu.pc),
                                      cpu.pc);
                    }
                }
                code <<= 1;
                --bits;
            }
            cpu.gpr[3] = destination;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "MEMAllocFromDefaultHeap",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = allocate_expanded(abi::kMem2Heap, cpu.gpr[3], 8,
                                           cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "MEMAllocFromDefaultHeapEx",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = allocate_expanded(
                abi::kMem2Heap, cpu.gpr[3], static_cast<int32_t>(cpu.gpr[4]),
                cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "MEMFreeToDefaultHeap",
        [this](CPUContext& cpu, GuestMemory&) {
            free_expanded(abi::kMem2Heap, cpu.gpr[3], cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "MEMCreateExpHeapEx",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = create_expanded_heap(cpu.gpr[3], cpu.gpr[4],
                                              cpu.gpr[5], cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "MEMDestroyExpHeap",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = destroy_expanded_heap(cpu.gpr[3], cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "MEMAllocFromExpHeapEx",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t heap = cpu.gpr[3];
            const uint32_t size = cpu.gpr[4];
            const int32_t alignment = static_cast<int32_t>(cpu.gpr[5]);
            cpu.gpr[3] = allocate_expanded(heap, size, alignment, cpu.pc);
            if (NWII_CACHED_GETENV("NWIIU_HEAP_TRACE") != nullptr) {
                std::fprintf(stderr,
                             "HEAP alloc heap=%08X size=%08X align=%d -> %08X "
                             "lr=%08X\n",
                             heap, size, alignment, cpu.gpr[3], cpu.lr);
            }
            if (cpu.gpr[3] == 0x4DEACB80u &&
                NWII_CACHED_GETENV("NWIIU_COLOR_TABLE_TRACE") != nullptr) {
                std::fprintf(stderr,
                             "COLOR_OBJECT_ALLOC_CALL lr=%08X heap=%08X "
                             "size=%08X alignment=%d result=%08X\n",
                             cpu.lr, heap, size, alignment, cpu.gpr[3]);
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "MEMResizeForMBlockExpHeap",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = resize_expanded(cpu.gpr[3], cpu.gpr[4], cpu.gpr[5],
                                         cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "MEMFreeToExpHeap",
        [this](CPUContext& cpu, GuestMemory&) {
            if (cpu.gpr[4] != 0) {
                free_expanded(cpu.gpr[3], cpu.gpr[4], cpu.pc);
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "MEMCreateFrmHeapEx",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] =
                create_frame_heap(cpu.gpr[3], cpu.gpr[4], cpu.gpr[5], cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "MEMDestroyFrmHeap",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = destroy_frame_heap(cpu.gpr[3], cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "MEMAllocFromFrmHeapEx",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = allocate_frame(cpu.gpr[3], cpu.gpr[4],
                                        static_cast<int32_t>(cpu.gpr[5]),
                                        cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "MEMFreeToFrmHeap",
        [this](CPUContext& cpu, GuestMemory&) {
            auto& heap = frame_heap(cpu.gpr[3], cpu.pc);
            if ((cpu.gpr[4] & 1u) != 0) {
                heap.head = heap.start;
            }
            if ((cpu.gpr[4] & 2u) != 0) {
                heap.tail = heap.end;
            }
            mirror_frame(heap);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "MEMCreateUnitHeapEx",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = create_unit_heap(
                cpu.gpr[3], cpu.gpr[4], cpu.gpr[5], cpu.gpr[6],
                cpu.gpr[7], cpu.pc);
            return HleAction::return_to_lr;
        });

    runtime.register_handler(
        "coreinit", "MEMDestroyUnitHeap",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = destroy_unit_heap(cpu.gpr[3], cpu.pc);
            return HleAction::return_to_lr;
        });

    runtime.register_handler(
        "coreinit", "MEMAllocFromUnitHeap",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = allocate_unit(cpu.gpr[3], cpu.pc);
            return HleAction::return_to_lr;
        });

    runtime.register_handler(
        "coreinit", "MEMFreeToUnitHeap",
        [this](CPUContext& cpu, GuestMemory&) {
            if (cpu.gpr[4] != 0) {
                free_unit(cpu.gpr[3], cpu.gpr[4], cpu.pc);
            }
            return HleAction::return_to_lr;
        });

    runtime.register_handler(
        "coreinit", "MEMCountFreeBlockForUnitHeap",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = unit_free_count(cpu.gpr[3], cpu.pc);
            return HleAction::return_to_lr;
        });
runtime.register_handler(
    "coreinit", "MEMInitBlockHeap",
    [this](CPUContext& cpu, GuestMemory&) {
        cpu.gpr[3] = init_block_heap(
            cpu.gpr[3], cpu.gpr[4], cpu.gpr[5],
            cpu.gpr[6], cpu.gpr[7], cpu.gpr[8], cpu.pc);
        return HleAction::return_to_lr;
    });

runtime.register_handler(
    "coreinit", "MEMAddBlockHeapTracking",
    [this](CPUContext& cpu, GuestMemory&) {
        cpu.gpr[3] = static_cast<uint32_t>(
            add_block_heap_tracking(
                cpu.gpr[3], cpu.gpr[4], cpu.gpr[5], cpu.pc));
        return HleAction::return_to_lr;
    });

runtime.register_handler(
    "coreinit", "MEMAllocFromBlockHeapEx",
    [this](CPUContext& cpu, GuestMemory&) {
        cpu.gpr[3] = allocate_block(
            cpu.gpr[3], cpu.gpr[4],
            static_cast<int32_t>(cpu.gpr[5]), cpu.pc);
        return HleAction::return_to_lr;
    });

runtime.register_handler(
    "coreinit", "MEMFreeToBlockHeap",
    [this](CPUContext& cpu, GuestMemory&) {
        if (cpu.gpr[4] != 0) {
            free_block(cpu.gpr[3], cpu.gpr[4], cpu.pc);
        }
        return HleAction::return_to_lr;
    });

runtime.register_handler(
    "coreinit", "MEMGetAllocatableSizeForBlockHeapEx",
    [this](CPUContext& cpu, GuestMemory&) {
        cpu.gpr[3] = block_allocatable(
            cpu.gpr[3], static_cast<int32_t>(cpu.gpr[4]), cpu.pc);
        return HleAction::return_to_lr;
    });
    runtime.register_handler(
        "coreinit", "MEMGetAllocatableSizeForExpHeapEx",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t heap_arg = cpu.gpr[3];
            cpu.gpr[3] = expanded_allocatable(
                cpu.gpr[3], static_cast<int32_t>(cpu.gpr[4]), cpu.pc);
            if (NWII_CACHED_GETENV("NWIIU_HEAP_TRACE") != nullptr) {
                std::fprintf(stderr, "HEAP allocatable heap=%08X align=%d -> %08X\n",
                             heap_arg, static_cast<int32_t>(cpu.gpr[4]), cpu.gpr[3]);
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "MEMGetAllocatableSizeForFrmHeapEx",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = frame_allocatable(
                cpu.gpr[3], static_cast<int32_t>(cpu.gpr[4]), cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "MEMGetBaseHeapHandle",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = base_heap(cpu.gpr[3], cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "MEMGetTotalFreeSizeForExpHeap",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = expanded_total_free(cpu.gpr[3], cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSBlockMove",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t destination = cpu.gpr[3];
            const uint32_t source = cpu.gpr[4];
            const uint32_t count = cpu.gpr[5];
            if (memcpy_fast_on() &&
                memory.move_bytes(destination, source, count, cpu.pc)) {
                cpu.gpr[3] = destination;
                return HleAction::return_to_lr;
            }
            memory.validate_range(source, count, cpu.pc, MemoryAccess::read);
            memory.validate_range(destination, count, cpu.pc,
                                  MemoryAccess::write);
            if (destination > source && destination - source < count) {
                for (uint32_t remaining = count; remaining != 0; --remaining) {
                    memory.write8(
                        destination + remaining - 1,
                        memory.read8(source + remaining - 1, cpu.pc), cpu.pc);
                }
            } else {
                for (uint32_t index = 0; index < count; ++index) {
                    memory.write8(destination + index,
                                  memory.read8(source + index, cpu.pc), cpu.pc);
                }
            }
            cpu.gpr[3] = destination;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSBlockSet",
        [](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t destination = cpu.gpr[3];
            const uint8_t value = static_cast<uint8_t>(cpu.gpr[4]);
            const uint32_t count = cpu.gpr[5];
            memory.validate_range(destination, count, cpu.pc,
                                  MemoryAccess::write);
            for (uint32_t index = 0; index < count; ++index) {
                memory.write8(destination + index, value, cpu.pc);
            }
            cpu.gpr[3] = destination;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSMemoryBarrier",
        [](CPUContext&, GuestMemory&) { return HleAction::return_to_lr; });
    runtime.register_handler(
        "coreinit", "DCZeroRange",
        [](CPUContext& cpu, GuestMemory& memory) {
            memory.validate_range(cpu.gpr[3], cpu.gpr[4], cpu.pc,
                                  MemoryAccess::write);
            for (uint32_t index = 0; index < cpu.gpr[4]; ++index) {
                memory.write8(cpu.gpr[3] + index, 0, cpu.pc);
            }
            return HleAction::return_to_lr;
        });
    const auto flush_range = [](CPUContext& cpu, GuestMemory& memory) {
        // The host runtime has unified CPU/GPU memory and no emulated data
        // cache, so Cafe cache range operations only preflight their source.
        memory.validate_range(cpu.gpr[3], cpu.gpr[4], cpu.pc,
                              MemoryAccess::read);
        return HleAction::return_to_lr;
    };
    runtime.register_handler("coreinit", "DCFlushRange", flush_range);
    runtime.register_handler("coreinit", "DCFlushRangeNoSync", flush_range);
    runtime.register_handler("coreinit", "DCStoreRange", flush_range);
    runtime.register_handler("coreinit", "DCStoreRangeNoSync", flush_range);
    runtime.register_handler("coreinit", "DCInvalidateRange", flush_range);
    runtime.register_handler(
        "coreinit", "OSIsAddressRangeDCValid",
        [](CPUContext& cpu, GuestMemory&) {
            constexpr uint32_t kInvalidBegin = 0xE8000000;
            constexpr uint32_t kInvalidEnd = 0xEC000000;
            const uint32_t begin = cpu.gpr[3];
            const uint32_t end = begin + cpu.gpr[4] - 1;
            cpu.gpr[3] = (begin < kInvalidBegin && end < kInvalidBegin) ||
                         (begin > kInvalidEnd && end > kInvalidEnd);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "UCOpen",
        [](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = 1;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "UCClose",
        [](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "UCReadSysConfig",
        [](CPUContext& cpu, GuestMemory& memory) {
            constexpr uint32_t setting_size = 0x54;
            constexpr char language_key[] = "cafe.language";
            constexpr char parental_prefix[] = "p_acct1.";
            const uint32_t count = cpu.gpr[4];
            const uint32_t settings = cpu.gpr[5];
            if (cpu.gpr[3] != 1) {
                cpu.gpr[3] = 0xFFFFFFFFu;
                return HleAction::return_to_lr;
            }
            if (count > std::numeric_limits<uint32_t>::max() / setting_size) {
                throw GuestFault("invalid UCReadSysConfig count", settings,
                                 count, cpu.pc, MemoryAccess::read);
            }
            memory.validate_range(settings, count * setting_size, cpu.pc,
                                  MemoryAccess::read);
            memory.validate_range(settings, count * setting_size, cpu.pc,
                                  MemoryAccess::write);
            const auto matches = [&](uint32_t setting, const char* key,
                                     size_t size) {
                for (size_t ch = 0; ch < size; ++ch) {
                    if (memory.read8(setting + static_cast<uint32_t>(ch),
                                     cpu.pc) !=
                        static_cast<uint8_t>(key[ch])) {
                        return false;
                    }
                }
                return true;
            };
            for (uint32_t index = 0; index < count; ++index) {
                const uint32_t setting = settings + index * setting_size;
                const bool is_language =
                    matches(setting, language_key, sizeof(language_key));
                const bool is_parental = matches(
                    setting, parental_prefix, sizeof(parental_prefix) - 1);
                const uint32_t type = memory.read32(setting + 0x44, cpu.pc);
                const uint32_t size = memory.read32(setting + 0x4C, cpu.pc);
                const uint32_t output = memory.read32(setting + 0x50, cpu.pc);
                if ((!is_language || type != 3 || size < 4) &&
                    (!is_parental || type != 1 || size < 1)) {
                    throw GuestFault("unsupported UCReadSysConfig setting",
                                     setting, setting_size, cpu.pc,
                                     MemoryAccess::read);
                }
                memory.validate_range(output, is_language ? 4 : 1, cpu.pc,
                                      MemoryAccess::write);
            }
            for (uint32_t index = 0; index < count; ++index) {
                const uint32_t setting = settings + index * setting_size;
                const bool is_language =
                    matches(setting, language_key, sizeof(language_key));
                const uint32_t output =
                    memory.read32(setting + 0x50, cpu.pc);
                memory.write32(setting + 0x48, 0, cpu.pc);
                if (is_language) {
                    memory.write32(output, 1, cpu.pc);
                } else {
                    memory.write8(output, 0, cpu.pc);
                }
            }
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSGetSharedData",
        [this](CPUContext& cpu, GuestMemory& memory) {
            constexpr uint32_t standard_font = 2;
            if (cpu.gpr[3] != standard_font || shared_font_.empty() ||
                cpu.gpr[5] == 0 || cpu.gpr[6] == 0) {
                cpu.gpr[3] = 0;
                return HleAction::return_to_lr;
            }
            memory.validate(cpu.gpr[5], 4, cpu.pc, MemoryAccess::write);
            memory.validate(cpu.gpr[6], 4, cpu.pc, MemoryAccess::write);
            if (shared_font_address_ == 0) {
                shared_font_address_ = allocate_expanded(
                    abi::kMem2Heap, static_cast<uint32_t>(shared_font_.size()),
                    64, cpu.pc);
                for (size_t index = 0; index < shared_font_.size(); ++index) {
                    memory.write8(
                        shared_font_address_ + static_cast<uint32_t>(index),
                        shared_font_[index], cpu.pc);
                }
            }
            memory.write32(cpu.gpr[5], shared_font_address_, cpu.pc);
            memory.write32(cpu.gpr[6],
                           static_cast<uint32_t>(shared_font_.size()), cpu.pc);
            cpu.gpr[3] = 1;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSReport",
        [](CPUContext&, GuestMemory&) { return HleAction::return_to_lr; });
    runtime.register_handler(
        "coreinit", "OSVReport",
        [](CPUContext&, GuestMemory&) { return HleAction::return_to_lr; });
    runtime.register_handler(
        "coreinit", "IMDisableDim",
        [this](CPUContext& cpu, GuestMemory&) {
            dim_enabled_ = false;
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
runtime.register_handler(
    "coreinit", "OSDynLoad_AddNotifyCallback",
    [this](CPUContext& cpu, GuestMemory&) {
        constexpr uint32_t invalid_callback = 0xBAD1000E;

        if (cpu.gpr[3] == 0) {
            cpu.gpr[3] = invalid_callback;
            return HleAction::return_to_lr;
        }

        dynload_notify_callbacks_.push_back(
            DynloadNotifyCallback{cpu.gpr[3], cpu.gpr[4]});

        cpu.gpr[3] = 0;
        return HleAction::return_to_lr;
    });
    runtime.register_handler(
        "coreinit", "OSDynLoad_Acquire",
        [this](CPUContext& cpu, GuestMemory& memory) {
            constexpr uint32_t invalid_name_pointer = 0xBAD1000F;
            constexpr uint32_t invalid_name = 0xBAD10010;
            constexpr uint32_t invalid_handle_pointer = 0xBAD10011;
            constexpr uint32_t module_not_found = 0xBAD10023;
            if (cpu.gpr[4] == 0) {
                cpu.gpr[3] = invalid_handle_pointer;
                return HleAction::return_to_lr;
            }
            if (cpu.gpr[3] == 0) {
                cpu.gpr[3] = invalid_name_pointer;
                return HleAction::return_to_lr;
            }
            memory.validate(cpu.gpr[4], 4, cpu.pc, MemoryAccess::write);
            if (memory.read8(cpu.gpr[3], cpu.pc) == 0) {
                cpu.gpr[3] = invalid_name;
                return HleAction::return_to_lr;
            }
            if (guest_string_equals(memory, cpu.gpr[3], "erreula.rpl",
                                    cpu.pc)) {
                memory.write32(cpu.gpr[4], kErreulaHandle, cpu.pc);
                cpu.gpr[3] = 0;
                return HleAction::return_to_lr;
            }
            if (guest_string_equals(memory, cpu.gpr[3], "swkbd.rpl",
                                    cpu.pc)) {
                memory.write32(cpu.gpr[4], kSwkbdHandle, cpu.pc);
                cpu.gpr[3] = 0;
                return HleAction::return_to_lr;
            }
            if (const auto action = acquire_cafe_library(cpu)) {
                return *action;
            }
            memory.write32(cpu.gpr[4], 0, cpu.pc);
            cpu.gpr[3] = module_not_found;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSDynLoad_FindExport",
        [this](CPUContext& cpu, GuestMemory& memory) {
            constexpr uint32_t invalid_argument = 0xBAD1000F;
            constexpr uint32_t export_not_found = 0xBAD10028;
            if (cpu.gpr[6] == 0) {
                cpu.gpr[3] = invalid_argument;
                return HleAction::return_to_lr;
            }
            memory.validate(cpu.gpr[6], 4, cpu.pc, MemoryAccess::write);
            if (const auto action = find_cafe_library_export(cpu)) {
                return *action;
            }
            if ((cpu.gpr[3] != kErreulaHandle &&
                 cpu.gpr[3] != kSwkbdHandle) ||
                cpu.gpr[4] != 0 || cpu.gpr[5] == 0 ||
                memory.read8(cpu.gpr[5], cpu.pc) == 0) {
                memory.write32(cpu.gpr[6], 0, cpu.pc);
                cpu.gpr[3] = export_not_found;
                return HleAction::return_to_lr;
            }
            uint32_t stub = kErreulaStub;
            if (cpu.gpr[3] == kSwkbdHandle) {
                std::string name;
                for (uint32_t i = 0; i < 256; ++i) {
                    const char c = static_cast<char>(
                        memory.read8(cpu.gpr[5] + i, cpu.pc));
                    if (c == 0) break;
                    name.push_back(c);
                }
                if (const uint32_t mapped = CafeSwkbd::stub_address(name)) {
                    stub = mapped;
                }
            }
            memory.write32(cpu.gpr[6], stub, cpu.pc);
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSDynLoad_Release",
        [this](CPUContext& cpu, GuestMemory&) {
            return release_cafe_library(cpu);
        });
    runtime.register_handler(
        "coreinit", "OSDynLoad_SetAllocator",
        [this](CPUContext& cpu, GuestMemory&) {
            constexpr uint32_t invalid_allocator = 0xBAD10017;
            if (cpu.gpr[3] == 0 || cpu.gpr[4] == 0) {
                cpu.gpr[3] = invalid_allocator;
                return HleAction::return_to_lr;
            }
            dynload_alloc_ = cpu.gpr[3];
            dynload_free_ = cpu.gpr[4];
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSCreateThread",
        [this](CPUContext& cpu, GuestMemory& memory) {
            if (machine_ == nullptr) {
                fault("thread creation requires Cafe scheduler", cpu.pc, 4,
                      cpu.pc);
            }

            const uint32_t thread = cpu.gpr[3];
            const uint32_t entry = cpu.gpr[4];
            const uint32_t argc = cpu.gpr[5];
            const uint32_t argv = cpu.gpr[6];
            const uint32_t stack = cpu.gpr[7];
            const uint32_t stack_size = cpu.gpr[8];
            const int32_t priority = static_cast<int32_t>(cpu.gpr[9]);
            uint8_t attributes = static_cast<uint8_t>(cpu.gpr[10]);

            if ((thread & 7) != 0) {
                fault("invalid OSThread alignment", thread,
                      abi::kOsThreadSize, cpu.pc, MemoryAccess::write);
            }
            if (entry == 0 || (entry & 3) != 0) {
                fault("invalid thread entry", entry, 4, cpu.pc,
                      MemoryAccess::execute);
            }
            if ((stack & 3) != 0 || stack_size < 8 ||
                (stack_size & 3) != 0 || stack < stack_size) {
                fault("invalid thread stack", stack, stack_size, cpu.pc,
                      MemoryAccess::write);
            }
            if (priority < 0 || priority > 31) {
                fault("thread priority out of range", cpu.gpr[9], 4, cpu.pc);
            }
            if (machine_->has_thread(thread)) {
                fault("duplicate OSThread", thread, abi::kOsThreadSize,
                      cpu.pc, MemoryAccess::write);
            }

            const uint32_t stack_end = stack - stack_size;
            const uint32_t aligned_stack = stack & ~uint32_t{7};
            validate_range(thread, abi::kOsThreadSize, cpu.pc,
                           MemoryAccess::write);
            validate_range(stack_end, stack_size, cpu.pc,
                           MemoryAccess::write);
            memory.validate(entry, 4, cpu.pc, MemoryAccess::execute);

            const auto exit_import = std::find_if(
                image_.imports.begin(), image_.imports.end(),
                [](const auto& item) {
                    return item.second.module == "coreinit" &&
                           item.second.symbol == "OSExitThread";
                });
            if (exit_import == image_.imports.end()) {
                fault("missing OSExitThread import", entry, 4, cpu.pc,
                      MemoryAccess::execute);
            }

            if ((attributes & 7) == 0) {
                attributes |= abi::read_u8(
                    memory_, machine_->current_thread_address(),
                    abi::kOsThreadAttrOffset, cpu.pc) & 7;
            }
            const uint8_t affinity = attributes & 7;
            if (affinity == 0) {
                fault("thread has no affinity", thread, abi::kOsThreadSize,
                      cpu.pc);
            }

            CPUContext created;
            created.pc = entry;
            created.lr = exit_import->first;
            created.gpr[1] = aligned_stack - 8;
            created.gpr[2] = cpu.gpr[2];
            created.gpr[3] = argc;
            created.gpr[4] = argv;
            created.gpr[13] = cpu.gpr[13];
            created.fpscr = 4 | (cpu.fpscr & 0xF8);

            for (uint32_t offset = 0; offset < abi::kOsThreadSize; ++offset) {
                memory.write8(thread + offset, 0, cpu.pc);
            }
            abi::write_u64(memory_, thread, abi::kOsContextTagOffset,
                           abi::kOsContextTag, cpu.pc);
            abi::write_u32(memory_, thread,
                           abi::kOsContextGprOffset + 1 * 4,
                           created.gpr[1], cpu.pc);
            abi::write_u32(memory_, thread,
                           abi::kOsContextGprOffset + 2 * 4,
                           created.gpr[2], cpu.pc);
            abi::write_u32(memory_, thread,
                           abi::kOsContextGprOffset + 3 * 4, argc, cpu.pc);
            abi::write_u32(memory_, thread,
                           abi::kOsContextGprOffset + 4 * 4, argv, cpu.pc);
            abi::write_u32(memory_, thread,
                           abi::kOsContextGprOffset + 13 * 4,
                           created.gpr[13], cpu.pc);
            abi::write_u32(memory_, thread, abi::kOsContextLrOffset,
                           created.lr, cpu.pc);
            abi::write_u32(memory_, thread, abi::kOsContextSrr0Offset,
                           created.pc, cpu.pc);
            abi::write_u32(memory_, thread, abi::kOsContextFpscrOffset,
                           created.fpscr, cpu.pc);
            abi::write_u32(memory_, thread,
                           abi::kOsContextGqrOffset + 2 * 4, 0x40004,
                           cpu.pc);
            abi::write_u32(memory_, thread,
                           abi::kOsContextGqrOffset + 3 * 4, 0x50005,
                           cpu.pc);
            abi::write_u32(memory_, thread,
                           abi::kOsContextGqrOffset + 4 * 4, 0x60006,
                           cpu.pc);
            abi::write_u32(memory_, thread,
                           abi::kOsContextGqrOffset + 5 * 4, 0x70007,
                           cpu.pc);
            abi::write_u32(memory_, thread, abi::kOsContextPirOffset, 1,
                           cpu.pc);
            abi::write_u32(memory_, thread, abi::kOsContextAttrOffset,
                           affinity, cpu.pc);

            abi::write_u32(memory_, thread, abi::kOsThreadTagOffset,
                           abi::kOsThreadTag, cpu.pc);
            abi::write_u8(memory_, thread, abi::kOsThreadStateOffset,
                          abi::kThreadReady, cpu.pc);
            abi::write_u8(memory_, thread, abi::kOsThreadAttrOffset,
                          attributes, cpu.pc);
            abi::write_u16(memory_, thread, abi::kOsThreadIdOffset,
                           next_thread_id_, cpu.pc);
            abi::write_u32(memory_, thread, abi::kOsThreadSuspendOffset, 1,
                           cpu.pc);
            abi::write_u32(memory_, thread, abi::kOsThreadPriorityOffset,
                           static_cast<uint32_t>(priority + 64), cpu.pc);
            abi::write_u32(memory_, thread,
                           abi::kOsThreadBasePriorityOffset,
                           static_cast<uint32_t>(priority + 64), cpu.pc);
            abi::write_u32(memory_, thread, 0x334, 0xFFFFFFFF, cpu.pc);
            abi::write_u32(memory_, thread, 0x370, thread, cpu.pc);
            abi::write_u32(memory_, thread, 0x384, thread, cpu.pc);
            abi::write_u32(memory_, thread, abi::kOsThreadStackStartOffset,
                           stack, cpu.pc);
            abi::write_u32(memory_, thread, abi::kOsThreadStackEndOffset,
                           stack_end, cpu.pc);
            abi::write_u32(memory_, thread, abi::kOsThreadEntryOffset, entry,
                           cpu.pc);
            abi::write_u32(memory_, thread, abi::kOsThreadTypeOffset, 2,
                           cpu.pc);
            abi::write_u32(memory_, thread, 0x5D4, 1, cpu.pc);
            abi::write_u32(memory_, thread, 0x5E0, 0xFFFFFFFF, cpu.pc);
            abi::write_u32(memory_, thread, 0x5EC, thread, cpu.pc);
            abi::write_u64(memory_, thread, 0x620,
                           0x7FFFFFFFFFFFFFFFULL, cpu.pc);

            memory.write32(aligned_stack - 4, 0, cpu.pc);
            memory.write32(aligned_stack - 8, 0, cpu.pc);
            memory.write32(stack_end, 0xDEADBABE, cpu.pc);
            static uint32_t create_trace_count = 0;
            if (NWII_CACHED_GETENV("NWIIU_EVENT_TRACE") != nullptr &&
                create_trace_count++ < 128) {
                std::fprintf(stderr,
                             "THREAD_CREATE thread=%08X entry=%08X argc=%08X "
                             "argv=%08X stack=%08X size=%08X priority=%d "
                             "affinity=%u pc=%08X lr=%08X\n",
                             thread, entry, argc, argv, stack, stack_size,
                             priority, affinity, cpu.pc, cpu.lr);
            }
            machine_->add_suspended_thread(thread, std::move(created),
                                           priority, affinity);
            ++next_thread_id_;
            cpu.gpr[3] = 1;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSExitThread",
        [this](CPUContext& cpu, GuestMemory&) {
            if (machine_ == nullptr) {
                fault("thread exit requires Cafe scheduler", cpu.pc, 4,
                      cpu.pc);
            }
            if (!machine_->return_from_callback()) {
                machine_->exit_current(static_cast<int32_t>(cpu.gpr[3]));
            }
            return HleAction::reschedule;
        });
    runtime.register_handler(
        "coreinit", "OSCreateAlarm",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t alarm = cpu.gpr[3];
            validate_range(alarm, abi::kOsAlarmSize, cpu.pc,
                           MemoryAccess::write);
            for (uint32_t offset = 0; offset < abi::kOsAlarmSize;
                 offset += 4) {
                abi::write_u32(memory_, alarm, offset, 0, cpu.pc);
            }
            abi::write_u32(memory_, alarm, abi::kAlarmTagOffset,
                           abi::kOsAlarmTag, cpu.pc);
            abi::write_u32(
                memory_, alarm,
                abi::kAlarmThreadQueueOffset +
                    abi::kThreadQueueParentOffset,
                alarm, cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSSetAlarmUserData",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t alarm = cpu.gpr[3];
            validate_range(alarm, abi::kOsAlarmSize, cpu.pc,
                           MemoryAccess::read);
            validate_range(alarm + abi::kAlarmUserDataOffset, 4, cpu.pc,
                           MemoryAccess::write);
            if (abi::read_u32(memory_, alarm, abi::kAlarmTagOffset,
                              cpu.pc) != abi::kOsAlarmTag) {
                fault("invalid alarm", alarm, abi::kOsAlarmSize, cpu.pc,
                      MemoryAccess::read);
            }
            abi::write_u32(memory_, alarm, abi::kAlarmUserDataOffset,
                           cpu.gpr[4], cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSGetAlarmUserData",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t alarm = cpu.gpr[3];
            validate_range(alarm, abi::kOsAlarmSize, cpu.pc,
                           MemoryAccess::read);
            if (abi::read_u32(memory_, alarm, abi::kAlarmTagOffset,
                              cpu.pc) != abi::kOsAlarmTag) {
                fault("invalid alarm", alarm, abi::kOsAlarmSize, cpu.pc,
                      MemoryAccess::read);
            }
            cpu.gpr[3] = abi::read_u32(memory_, alarm,
                                       abi::kAlarmUserDataOffset, cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSCancelAlarm",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t alarm = cpu.gpr[3];
            validate_range(alarm, abi::kOsAlarmSize, cpu.pc,
                           MemoryAccess::read);
            validate_range(alarm, abi::kOsAlarmSize, cpu.pc,
                           MemoryAccess::write);
            if (abi::read_u32(memory_, alarm, abi::kAlarmTagOffset,
                              cpu.pc) != abi::kOsAlarmTag) {
                fault("invalid alarm", alarm, abi::kOsAlarmSize, cpu.pc,
                      MemoryAccess::read);
            }
            const bool was_active =
                abi::read_u32(memory_, alarm, abi::kAlarmStateOffset,
                              cpu.pc) != 0;
            abi::write_u32(memory_, alarm, abi::kAlarmStateOffset, 0,
                           cpu.pc);
            abi::write_u32(memory_, alarm, abi::kAlarmCallbackOffset, 0,
                           cpu.pc);
            armed_alarms_.erase(alarm);
            cpu.gpr[3] = was_active;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSSetPeriodicAlarm",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t alarm = cpu.gpr[3];
            validate_range(alarm, abi::kOsAlarmSize, cpu.pc,
                           MemoryAccess::read);
            validate_range(alarm, abi::kOsAlarmSize, cpu.pc,
                           MemoryAccess::write);
            if (abi::read_u32(memory_, alarm, abi::kAlarmTagOffset,
                              cpu.pc) != abi::kOsAlarmTag) {
                fault("invalid alarm", alarm, abi::kOsAlarmSize, cpu.pc,
                      MemoryAccess::read);
            }
            uint64_t start = static_cast<uint64_t>(cpu.gpr[5]) << 32 |
                             cpu.gpr[6];
            const uint64_t interval =
                static_cast<uint64_t>(cpu.gpr[7]) << 32 | cpu.gpr[8];
            if (start == 0) {
                start = (machine_ == nullptr ? ticks_
                                             : machine_->current_time_ticks()) +
                        interval;
            }
            abi::write_u32(memory_, alarm, abi::kAlarmCallbackOffset,
                           cpu.gpr[9], cpu.pc);
            abi::write_u64(memory_, alarm, abi::kAlarmNextFireOffset, start,
                           cpu.pc);
            abi::write_u64(memory_, alarm, abi::kAlarmPeriodOffset, interval,
                           cpu.pc);
            abi::write_u32(memory_, alarm, abi::kAlarmStateOffset, 1, cpu.pc);
            abi::write_u32(memory_, alarm, abi::kAlarmContextOffset, 0,
                           cpu.pc);
            arm_alarm(alarm, start, interval, cpu.gpr[9]);
            cpu.gpr[3] = 1;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSYieldThread",
        [this](CPUContext& cpu, GuestMemory&) {
            if (machine_ == nullptr) {
                fault("thread yield requires Cafe scheduler", cpu.pc, 4,
                      cpu.pc);
            }
            cpu.pc = cpu.lr;
            // Host-thread mode: when no other thread could take this core,
            // a yield is a no-op; skip the slice exit and scheduler round.
            if (machine_->host_thread_count() != 0 &&
                !machine_->yield_would_switch()) {
                return HleAction::return_to_lr;
            }
            return HleAction::reschedule;
        });
    runtime.register_handler(
        "coreinit", "OSGetCoreId",
        [this](CPUContext& cpu, GuestMemory&) {
            if (machine_ == nullptr) {
                fault("core id requires Cafe scheduler", cpu.pc, 4, cpu.pc);
            }
            cpu.gpr[3] = machine_->current_core_id();
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSIsThreadTerminated",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t thread = cpu.gpr[3];
            memory.validate_range(thread, abi::kOsThreadSize, cpu.pc,
                                  MemoryAccess::read);
            if (abi::read_u32(memory_, thread, abi::kOsThreadTagOffset,
                              cpu.pc) != abi::kOsThreadTag) {
                fault("invalid thread", thread, abi::kOsThreadSize, cpu.pc,
                      MemoryAccess::read);
            }
            cpu.gpr[3] = memory.read8(thread + abi::kOsThreadStateOffset,
                                      cpu.pc) == abi::kThreadMoribund;
            return HleAction::return_to_lr;
        });
    // OSJoinThread (Cemu coreinit_Thread): TRUE and *result = exit
    // value once the thread is moribund; otherwise yield and retry the call.
    runtime.register_handler(
        "coreinit", "OSJoinThread",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t thread = cpu.gpr[3];
            const uint32_t result = cpu.gpr[4];
            memory.validate_range(thread, abi::kOsThreadSize, cpu.pc,
                                  MemoryAccess::read);
            if (memory.read8(thread + abi::kOsThreadStateOffset, cpu.pc) ==
                abi::kThreadMoribund) {
                if (result != 0) {
                    memory.write32(result,
                                   memory.read32(thread +
                                                     abi::kOsThreadExitValueOffset,
                                                 cpu.pc),
                                   cpu.pc);
                }
                cpu.gpr[3] = 1;
                return HleAction::return_to_lr;
            }
            if (machine_ == nullptr) {
                fault("OSJoinThread requires Cafe scheduler", cpu.pc, 4,
                      cpu.pc);
            }
            return HleAction::reschedule;  // pc stays: the join re-executes
        });
    // MEMAllocator over an expanded heap (Cemu coreinit_MEMAllocator:
    // struct {func*, heap, align}). Custom guest allocator functions are not
    // dispatched; the heap is always treated as an expanded heap.
    runtime.register_handler(
        "coreinit", "MEMInitAllocatorForExpHeap",
        [](CPUContext& cpu, GuestMemory& memory) {
            memory.write32(cpu.gpr[3] + 0, 0, cpu.pc);
            memory.write32(cpu.gpr[3] + 4, cpu.gpr[4], cpu.pc);
            memory.write32(cpu.gpr[3] + 8, cpu.gpr[5], cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "MEMAllocFromAllocator",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t heap = memory.read32(cpu.gpr[3] + 4, cpu.pc);
            const int32_t align = static_cast<int32_t>(
                memory.read32(cpu.gpr[3] + 8, cpu.pc));
            cpu.gpr[3] = allocate_expanded(heap, cpu.gpr[4], align, cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "MEMFreeToAllocator",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t heap = memory.read32(cpu.gpr[3] + 4, cpu.pc);
            if (cpu.gpr[4] != 0) {
                free_expanded(heap, cpu.gpr[4], cpu.pc);
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSGetMemBound",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t type = cpu.gpr[3];
            uint32_t base = 0;
            uint32_t size = 0;
            if (type == 1) {
                base = abi::kMem1Heap;
                size = abi::kMem1End - abi::kMem1Heap;
            } else if (type == 2) {
                base = 0x10000000;
                size = 0x40000000;
            } else {
                fault("unsupported memory bound type", type, 4, cpu.pc);
            }
            memory.validate_range(cpu.gpr[4], 4, cpu.pc,
                                  MemoryAccess::write);
            memory.validate_range(cpu.gpr[5], 4, cpu.pc,
                                  MemoryAccess::write);
            memory.write32(cpu.gpr[4], base, cpu.pc);
            memory.write32(cpu.gpr[5], size, cpu.pc);
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSSwapAtomic64",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t address = cpu.gpr[3];
            const uint64_t old_value = memory.read64(address, cpu.pc);
            const uint64_t new_value = pair_argument(cpu, 5);
            memory.write64(address, new_value, cpu.pc);
            cpu.gpr[3] = static_cast<uint32_t>(old_value >> 32);
            cpu.gpr[4] = static_cast<uint32_t>(old_value);
            return HleAction::return_to_lr;
        });
runtime.register_handler(
    "coreinit", "OSGetMainCoreId",
    [](CPUContext& cpu, GuestMemory&) {
        cpu.gpr[3] = 0;
        return HleAction::return_to_lr;
    });
    runtime.register_handler(
        "coreinit", "OSReadRegister16",
        [](CPUContext& cpu, GuestMemory&) {
            // The standalone runtime does not model Cafe's MMIO register map.
            // Return the reset value for unmapped register probes.
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "COSWarn",
        [](CPUContext&, GuestMemory&) { return HleAction::return_to_lr; });
    runtime.register_handler(
        "coreinit", "OSConsoleWrite",
        [](CPUContext&, GuestMemory&) { return HleAction::return_to_lr; });
    runtime.register_handler(
        "coreinit", "OSCoherencyBarrier",
        [](CPUContext&, GuestMemory&) {
            std::atomic_thread_fence(std::memory_order_seq_cst);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSIsDebuggerPresent",
        [](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    // __OSReadRegister32Ex(interface, register) / __OSWriteRegister32Ex(
    // interface, register, value). The standalone runtime does not model
    // Cafe's MMIO register map: reads are 0, writes are dropped, except the
    // legacy serial interface (interface 6) with NWIIU_SI_MODEL=1, which
    // reports "no controller" on every polled GameCube port like Cemu
    // (runtime/legacy_si.h).
    runtime.register_handler(
        "coreinit", "__OSReadRegister32Ex",
        [this](CPUContext& cpu, GuestMemory&) {
            static const bool si_model =
                legacy_si::si_model_enabled(NWII_CACHED_GETENV("NWIIU_SI_MODEL"));
            cpu.gpr[3] = si_model && cpu.gpr[3] == legacy_si::kInterfaceSi
                             ? si_.read(cpu.gpr[4])
                             : 0;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "__OSWriteRegister32Ex",
        [this](CPUContext& cpu, GuestMemory&) {
            static const bool si_model =
                legacy_si::si_model_enabled(NWII_CACHED_GETENV("NWIIU_SI_MODEL"));
            if (si_model && cpu.gpr[3] == legacy_si::kInterfaceSi) {
                si_.write(cpu.gpr[4], cpu.gpr[5]);
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSWriteRegister16",
        [](CPUContext&, GuestMemory&) {
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSEnforceInorderIO",
        [](CPUContext&, GuestMemory&) {
            std::atomic_thread_fence(std::memory_order_seq_cst);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSDriver_Register",
        [](CPUContext& cpu, GuestMemory&) {
            // Driver registration has no backing device in the standalone run.
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "bspGetHardwareVersion",
        [this](CPUContext& cpu, GuestMemory&) {
            // Color Splash targets retail Cafe hardware (Latte A5X).
            validate_range(cpu.gpr[3], 4, cpu.pc, MemoryAccess::write);
            abi::write_u32(memory_, cpu.gpr[3], 0, 0x25100028, cpu.pc);
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSDisableInterrupts",
        [this](CPUContext& cpu, GuestMemory&) {
            bool& enabled = interrupt_state(cpu.pc);
            const bool previous = enabled;
            enabled = false;
            cpu.gpr[3] = previous;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSEnableInterrupts",
        [this](CPUContext& cpu, GuestMemory&) {
            bool& enabled = interrupt_state(cpu.pc);
            const bool previous = enabled;
            enabled = true;
            cpu.gpr[3] = previous;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSRestoreInterrupts",
        [this](CPUContext& cpu, GuestMemory&) {
            bool& enabled = interrupt_state(cpu.pc);
            const bool previous = enabled;
            enabled = cpu.gpr[3] != 0;
            cpu.gpr[3] = previous;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSIsInterruptEnabled",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = interrupt_state(cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSGetCurrentThread",
        [this](CPUContext& cpu, GuestMemory&) {
            if (machine_ == nullptr) {
                fault("current thread requires Cafe scheduler", cpu.pc, 4,
                      cpu.pc);
            }
            cpu.gpr[3] = machine_->current_thread_address();
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSGetSystemInfo",
        [](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = abi::kOsSystemInfo;
            return HleAction::return_to_lr;
        });
    const char* const clock_symbols[] = {"OSGetSystemTime", "OSGetTime"};
    for (const char* symbol : clock_symbols) {
        runtime.register_handler(
            "coreinit", symbol,
            [this](CPUContext& cpu, GuestMemory&) {
                g_os_time_reads.fetch_add(1, std::memory_order_relaxed);
                const uint64_t time =
                    machine_ == nullptr ? ticks_
                                        : machine_->current_time_ticks();
                cpu.gpr[3] = static_cast<uint32_t>(time >> 32);
                cpu.gpr[4] = static_cast<uint32_t>(time);
                return HleAction::return_to_lr;
            });
    }
    runtime.register_handler(
        "coreinit", "OSGetTick",
        [this](CPUContext& cpu, GuestMemory&) {
            g_os_time_reads.fetch_add(1, std::memory_order_relaxed);
            const uint64_t time =
                machine_ == nullptr ? ticks_ : machine_->current_time_ticks();
            cpu.gpr[3] = static_cast<uint32_t>(time);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSGetThreadSpecific",
        [this](CPUContext& cpu, GuestMemory&) {
            if (machine_ == nullptr || cpu.gpr[3] >= 16) {
                fault("invalid thread-specific id", cpu.gpr[3], 4, cpu.pc);
            }
            cpu.gpr[3] = abi::read_u32(
                memory_, machine_->current_thread_address(),
                abi::kOsThreadSpecificOffset + cpu.gpr[3] * 4, cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSGetThreadPriority",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t thread = cpu.gpr[3];
            validate_range(thread, abi::kOsThreadSize, cpu.pc,
                           MemoryAccess::read);
            const uint32_t base_priority = abi::read_u32(
                memory_, thread, abi::kOsThreadBasePriorityOffset, cpu.pc);
            switch (abi::read_u32(memory_, thread, abi::kOsThreadTypeOffset,
                                  cpu.pc)) {
            case 0:
                cpu.gpr[3] = base_priority;
                break;
            case 1:
                cpu.gpr[3] = base_priority - 32;
                break;
            case 2:
                cpu.gpr[3] = base_priority - 64;
                break;
            default:
                fault("invalid thread type",
                      thread + abi::kOsThreadTypeOffset, 4, cpu.pc);
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSResumeThread",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t thread = cpu.gpr[3];
            const uint32_t counter_address =
                thread + abi::kOsThreadSuspendOffset;
            memory_.validate(counter_address, 4, cpu.pc,
                             MemoryAccess::read);
            memory_.validate(counter_address, 4, cpu.pc,
                             MemoryAccess::write);
            if (machine_ == nullptr || !machine_->has_thread(thread)) {
                fault("unknown Cafe thread", thread, abi::kOsThreadSize,
                      cpu.pc);
            }

            const int32_t old = static_cast<int32_t>(
                abi::read_u32(memory_, thread, abi::kOsThreadSuspendOffset,
                              cpu.pc));
            const int32_t counter = old > 0 ? old - 1 : 0;
            abi::write_u32(memory_, thread, abi::kOsThreadSuspendOffset,
                           static_cast<uint32_t>(counter), cpu.pc);
            cpu.gpr[3] = static_cast<uint32_t>(old);
            if (old == 1) {
                machine_->resume_thread(thread);
                cpu.pc = cpu.lr;
                return HleAction::reschedule;
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSGetDefaultThread",
        [](CPUContext& cpu, GuestMemory&) {
            switch (cpu.gpr[3]) {
            case 0: cpu.gpr[3] = abi::kDefaultThreadCore0; break;
            case 1: cpu.gpr[3] = abi::kMainThread; break;
            case 2: cpu.gpr[3] = abi::kDefaultThreadCore2; break;
            default: cpu.gpr[3] = 0; break;
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSRunThread",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t thread = cpu.gpr[3];
            const uint32_t entry = cpu.gpr[4];
            if (machine_ == nullptr ||
                (thread != abi::kDefaultThreadCore0 &&
                 thread != abi::kDefaultThreadCore2) ||
                !machine_->has_thread(thread) || entry == 0 ||
                (entry & 3) != 0 ||
                abi::read_u8(memory_, thread, abi::kOsThreadStateOffset,
                             cpu.pc) != 0 ||
                abi::read_u32(memory_, thread, abi::kOsThreadEntryOffset,
                              cpu.pc) != 0) {
                cpu.gpr[3] = 0;
                return HleAction::return_to_lr;
            }

            const auto exit_import = std::find_if(
                image_.imports.begin(), image_.imports.end(),
                [](const auto& item) {
                    return item.second.module == "coreinit" &&
                           item.second.symbol == "OSExitThread";
                });
            if (exit_import == image_.imports.end()) {
                fault("missing OSExitThread import", entry, 4, cpu.pc,
                      MemoryAccess::execute);
            }
            const uint32_t stack_top = abi::read_u32(
                memory_, thread, abi::kOsThreadStackStartOffset, cpu.pc);
            memory.validate(entry, 4, cpu.pc, MemoryAccess::execute);
            if (stack_top < 8) {
                fault("invalid default thread stack", thread, 4, cpu.pc,
                      MemoryAccess::write);
            }

            auto& context = machine_->context(thread);
            context.pc = entry;
            context.lr = exit_import->first;
            context.gpr[1] = (stack_top & ~uint32_t{7}) - 8;
            context.gpr[2] = cpu.gpr[2];
            context.gpr[3] = cpu.gpr[5];
            context.gpr[4] = cpu.gpr[6];
            context.gpr[13] = cpu.gpr[13];
            context.fpscr = 4 | (cpu.fpscr & 0xF8);

            abi::write_u32(memory_, thread,
                           abi::kOsContextGprOffset + 1 * 4,
                           context.gpr[1], cpu.pc);
            abi::write_u32(memory_, thread,
                           abi::kOsContextGprOffset + 2 * 4,
                           context.gpr[2], cpu.pc);
            abi::write_u32(memory_, thread,
                           abi::kOsContextGprOffset + 3 * 4,
                           context.gpr[3], cpu.pc);
            abi::write_u32(memory_, thread,
                           abi::kOsContextGprOffset + 4 * 4,
                           context.gpr[4], cpu.pc);
            abi::write_u32(memory_, thread,
                           abi::kOsContextGprOffset + 13 * 4,
                           context.gpr[13], cpu.pc);
            abi::write_u32(memory_, thread, abi::kOsContextLrOffset,
                           context.lr, cpu.pc);
            abi::write_u32(memory_, thread, abi::kOsContextSrr0Offset,
                           context.pc, cpu.pc);
            abi::write_u32(memory_, thread, abi::kOsContextFpscrOffset,
                           context.fpscr, cpu.pc);
            abi::write_u32(memory_, thread, abi::kOsThreadEntryOffset,
                           entry, cpu.pc);
            abi::write_u32(memory_, thread, abi::kOsThreadSuspendOffset, 0,
                           cpu.pc);
            set_thread_state(thread, abi::kThreadReady);
            machine_->resume_thread(thread);
            cpu.gpr[3] = 1;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSSetThreadAffinity",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t thread = cpu.gpr[3];
            const uint8_t affinity = static_cast<uint8_t>(cpu.gpr[4]);
            memory_.validate(thread + abi::kOsThreadAttrOffset, 1, cpu.pc,
                             MemoryAccess::write);
            const uint8_t attributes =
                abi::read_u8(memory_, thread, abi::kOsThreadAttrOffset,
                             cpu.pc);
            if (machine_ != nullptr && machine_->has_thread(thread)) {
                machine_->set_thread_affinity(thread, affinity);
            }
            abi::write_u8(memory_, thread, abi::kOsThreadAttrOffset,
                          static_cast<uint8_t>((attributes & ~uint8_t{7}) |
                                               affinity),
                          cpu.pc);
            cpu.gpr[3] = 1;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSSetThreadName",
        [this](CPUContext& cpu, GuestMemory&) {
            abi::write_u32(memory_, cpu.gpr[3], abi::kOsThreadNameOffset,
                           cpu.gpr[4], cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSSetThreadSpecific",
        [this](CPUContext& cpu, GuestMemory&) {
            if (machine_ == nullptr || cpu.gpr[3] >= 16) {
                fault("invalid thread-specific id", cpu.gpr[3], 4, cpu.pc);
            }
            abi::write_u32(
                memory_, machine_->current_thread_address(),
                abi::kOsThreadSpecificOffset + cpu.gpr[3] * 4, cpu.gpr[4],
                cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSInitEvent",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t event = cpu.gpr[3];
            validate_range(event, abi::kOsEventSize, cpu.pc,
                           MemoryAccess::write);
            abi::write_u32(memory_, event, 0, abi::kOsEventTag, cpu.pc);
            abi::write_u32(memory_, event, abi::kEventNameOffset, 0, cpu.pc);
            abi::write_u32(memory_, event, abi::kEventValueOffset,
                           cpu.gpr[4] != 0, cpu.pc);
            abi::write_u32(memory_, event, abi::kEventQueueOffset, 0, cpu.pc);
            abi::write_u32(memory_, event, abi::kEventQueueOffset + 4, 0,
                           cpu.pc);
            abi::write_u32(memory_, event, abi::kEventQueueOffset + 8, event,
                           cpu.pc);
            abi::write_u32(memory_, event, abi::kEventModeOffset, cpu.gpr[5],
                           cpu.pc);
            events_.insert_or_assign(event, EventState{});
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSResetEvent",
        [this](CPUContext& cpu, GuestMemory&) {
            static_cast<void>(event(cpu.gpr[3], cpu.pc));
            if (NWII_CACHED_GETENV("NWIIU_EVENT_TRACE") != nullptr &&
                cpu.gpr[3] == 0x4DEA643Cu) {
                std::fprintf(stderr,
                             "EVENT_RESET address=%08X thread=%08X pc=%08X\n",
                             cpu.gpr[3],
                             machine_ != nullptr
                                 ? machine_->current_thread_address()
                                 : 0,
                             cpu.pc);
            }
            abi::write_u32(memory_, cpu.gpr[3], abi::kEventValueOffset, 0,
                           cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSSignalEvent",
        [this](CPUContext& cpu, GuestMemory&) {
            return signal_event(cpu, false);
        });
    runtime.register_handler(
        "coreinit", "OSSignalEventAll",
        [this](CPUContext& cpu, GuestMemory&) {
            return signal_event(cpu, true);
        });
    runtime.register_handler(
        "coreinit", "OSWaitEvent",
        [this](CPUContext& cpu, GuestMemory&) {
            return wait_event(cpu);
        });
    runtime.register_handler(
        "coreinit", "OSWaitEventWithTimeout",
        [this](CPUContext& cpu, GuestMemory&) {
            return wait_event_with_timeout(cpu);
        });
    runtime.register_handler(
        "coreinit", "OSInitMutex",
        [this](CPUContext& cpu, GuestMemory&) {
            init_mutex(cpu.gpr[3], cpu.pc);
            return HleAction::return_to_lr;
        });
runtime.register_handler(
    "coreinit", "OSFastMutex_Init",
    [this](CPUContext& cpu, GuestMemory&) {
        init_fast_mutex(cpu.gpr[3], cpu.gpr[4], cpu.pc);
        return HleAction::return_to_lr;
    });
    runtime.register_handler(
        "coreinit", "OSInitThreadQueue",
        [this](CPUContext& cpu, GuestMemory&) {
            validate_range(
                cpu.gpr[3], abi::kThreadQueueParentOffset + 4, cpu.pc,
                MemoryAccess::write);
            abi::write_u32(memory_, cpu.gpr[3],
                           abi::kThreadQueueHeadOffset, 0, cpu.pc);
            abi::write_u32(memory_, cpu.gpr[3],
                           abi::kThreadQueueTailOffset, 0, cpu.pc);
            abi::write_u32(memory_, cpu.gpr[3],
                           abi::kThreadQueueParentOffset, 0, cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSInitRendezvous",
        [this](CPUContext& cpu, GuestMemory&) {
            validate_range(cpu.gpr[3], 0x0C, cpu.pc, MemoryAccess::write);
            for (uint32_t offset = 0; offset < 0x0C; offset += 4) {
                abi::write_u32(memory_, cpu.gpr[3], offset, 0, cpu.pc);
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSWaitRendezvous",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t rendezvous = cpu.gpr[3];
            const uint32_t core_mask = cpu.gpr[4];
            if (machine_ == nullptr) {
                fault("rendezvous requires Cafe scheduler", rendezvous, 0x10,
                      cpu.pc);
            }
            validate_range(rendezvous, 0x0C, cpu.pc, MemoryAccess::read);
            validate_range(rendezvous, 0x0C, cpu.pc, MemoryAccess::write);
            abi::write_u32(memory_, rendezvous,
                           machine_->current_core_id() * 4, 1, cpu.pc);
            bool complete = true;
            for (uint32_t core = 0; core < 3; ++core) {
                if ((core_mask & (1u << core)) != 0 &&
                    abi::read_u32(memory_, rendezvous, core * 4, cpu.pc) == 0) {
                    complete = false;
                }
            }
            static uint32_t rendezvous_trace_count = 0;
            if (NWII_CACHED_GETENV("NWIIU_EVENT_TRACE") != nullptr &&
                rendezvous == 0x10165D44u &&
                rendezvous_trace_count++ < 32) {
                std::fprintf(stderr,
                             "RENDEZVOUS address=%08X thread=%08X pc=%08X lr=%08X core=%u mask=%02X slots=%u,%u,%u complete=%u\n",
                             rendezvous, machine_->current_thread_address(),
                             cpu.pc, cpu.lr, machine_->current_core_id(),
                             core_mask,
                             abi::read_u32(memory_, rendezvous, 0, cpu.pc),
                             abi::read_u32(memory_, rendezvous, 4, cpu.pc),
                             abi::read_u32(memory_, rendezvous, 8, cpu.pc),
                             complete ? 1u : 0u);
            }
            if (!complete) {
                machine_->block_current(rendezvous);
                return HleAction::reschedule;
            }
            machine_->wake_waiters(rendezvous);
            cpu.gpr[3] = 1;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSInitMessageQueue",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t queue = cpu.gpr[3];
            validate_range(queue, abi::kOsMessageQueueSize, cpu.pc,
                           MemoryAccess::write);
            abi::write_u32(memory_, queue, abi::kMessageQueueTagOffset,
                           abi::kOsMessageQueueTag, cpu.pc);
            abi::write_u32(memory_, queue, abi::kMessageQueueNameOffset, 0,
                           cpu.pc);
            for (const uint32_t offset :
                 {abi::kMessageQueueSendQueueOffset,
                  abi::kMessageQueueRecvQueueOffset}) {
                abi::write_u32(memory_, queue,
                               offset + abi::kThreadQueueHeadOffset, 0,
                               cpu.pc);
                abi::write_u32(memory_, queue,
                               offset + abi::kThreadQueueTailOffset, 0,
                               cpu.pc);
                abi::write_u32(memory_, queue,
                               offset + abi::kThreadQueueParentOffset, queue,
                               cpu.pc);
            }
            abi::write_u32(memory_, queue, abi::kMessageQueueMessagesOffset,
                           cpu.gpr[4], cpu.pc);
            abi::write_u32(memory_, queue, abi::kMessageQueueSizeOffset,
                           cpu.gpr[5], cpu.pc);
            abi::write_u32(memory_, queue, abi::kMessageQueueFirstOffset, 0,
                           cpu.pc);
            abi::write_u32(memory_, queue, abi::kMessageQueueUsedOffset, 0,
                           cpu.pc);
            message_queues_.insert_or_assign(queue, MessageQueueState{});
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSSendMessage",
        [this](CPUContext& cpu, GuestMemory&) { return send_message(cpu); });
    runtime.register_handler(
        "coreinit", "OSReceiveMessage",
        [this](CPUContext& cpu, GuestMemory&) {
            return receive_message(cpu);
        });
    runtime.register_handler(
        "coreinit", "OSSleepTicks",
        [this](CPUContext& cpu, GuestMemory&) {
            if (machine_ == nullptr) {
                fault("sleep requires Cafe scheduler", cpu.pc, 4, cpu.pc);
            }
            const int64_t ticks = static_cast<int64_t>(
                (uint64_t{cpu.gpr[3]} << 32) | cpu.gpr[4]);
            if (ticks <= 0) {
                return HleAction::return_to_lr;
            }
            machine_->sleep_current(static_cast<uint64_t>(ticks));
            cpu.pc = cpu.lr;
            return HleAction::reschedule;
        });
    runtime.register_handler(
        "coreinit", "OSEnableHomeButtonMenu",
        [this](CPUContext& cpu, GuestMemory&) {
            home_button_menu_enabled_ = cpu.gpr[3] != 0;
            cpu.gpr[3] = 1; // TRUE
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "IMEnableDim", [this](CPUContext& cpu, GuestMemory&) {
            dim_enabled_ = true;
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    for (const char* symbol : {"IMGetAPDPeriod", "IMGetTimeBeforeAPD"}) {
        runtime.register_handler(
            "coreinit", symbol,
            [](CPUContext& cpu, GuestMemory& memory) {
                if (cpu.gpr[3] != 0) {
                    memory.write32(cpu.gpr[3], 0, cpu.pc);
                }
                return HleAction::return_to_lr;
            });
    }
    runtime.register_handler(
        "coreinit", "IMIsDimEnabled",
        [this](CPUContext& cpu, GuestMemory& memory) {
            memory.write32(cpu.gpr[3], dim_enabled_, cpu.pc);
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSIsDebuggerInitialized",
        [](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSLockMutex",
        [this](CPUContext& cpu, GuestMemory&) {
            return lock_mutex(cpu.gpr[3], cpu);
        });
runtime.register_handler(
    "coreinit", "OSFastMutex_Lock",
    [this](CPUContext& cpu, GuestMemory&) {
        return lock_fast_mutex(cpu.gpr[3], cpu);
    });
    runtime.register_handler(
        "coreinit", "OSTryLockMutex",
        [this](CPUContext& cpu, GuestMemory&) {
            return try_lock_mutex(cpu.gpr[3], cpu);
        });
    runtime.register_handler(
        "coreinit", "OSSetExceptionCallback",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t type = cpu.gpr[3];
            if (type >= exception_callbacks_.size()) {
                fault("invalid exception type", type, 4, cpu.pc);
            }
            const uint32_t previous = exception_callbacks_[type];
            exception_callbacks_[type] = cpu.gpr[4];
            cpu.gpr[3] = previous;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "OSUnlockMutex",
        [this](CPUContext& cpu, GuestMemory&) {
            return unlock_mutex(cpu.gpr[3], cpu);
        });
runtime.register_handler(
    "coreinit", "OSFastMutex_Unlock",
    [this](CPUContext& cpu, GuestMemory&) {
        return unlock_fast_mutex(cpu.gpr[3], cpu);
    });
    runtime.register_handler(
        "coreinit", "__gh_set_errno",
        [](CPUContext& cpu, GuestMemory& memory) {
            memory.write32(abi::kGhsErrno, cpu.gpr[3], cpu.pc);
            return HleAction::return_to_lr;
        });
    // Cemu __ghs_flock_create assigns a free lock index into the flock.
    // All GHS file locks share one mutex here, so the index is the flock's own
    // slot in the flock array (valid and unique).
    runtime.register_handler(
        "coreinit", "__ghs_flock_create",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t flock = cpu.gpr[3];
            const uint32_t last = abi::kGhsFlocks +
                                  (abi::kGhsIobCount - 1) * sizeof(uint32_t);
            if (flock < abi::kGhsFlocks || flock > last ||
                (flock - abi::kGhsFlocks) % sizeof(uint32_t) != 0) {
                fault("invalid GHS flock", flock, 4, cpu.pc);
            }
            memory_.write32(flock, (flock - abi::kGhsFlocks) / sizeof(uint32_t),
                            cpu.pc);
            return HleAction::return_to_lr;
        });
    // empty in WWHD (threads.cpp) and Cemu has no thread-exit blocking.
    for (const char* symbol :
         {"OSBlockThreadsOnExit", "OSSavesDone_ReadyToRelease"}) {
        runtime.register_handler(
            "coreinit", symbol, [](CPUContext&, GuestMemory&) {
                return HleAction::return_to_lr;
            });
    }
    // Cemu coreinit_DynLoad.cpp OSDynLoad_GetNumberOfRPLs returns the
    // loaded module count; this runtime loads exactly the main RPX.
    runtime.register_handler(
        "coreinit", "OSDynLoad_GetNumberOfRPLs",
        [](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = 1;
            return HleAction::return_to_lr;
        });
    // WWHD hle/coreinit_misc.cpp OSPanic / Cemu coreinit.cpp OSPanic:
    // report file:line and message, then stop.
    runtime.register_handler(
        "coreinit", "OSPanic",
        [this](CPUContext& cpu, GuestMemory&) -> HleAction {
            const auto text = [this, &cpu](uint32_t address) {
                std::string value;
                for (uint32_t i = 0; address != 0 && i < 256; ++i) {
                    const auto byte = memory_.read8(address + i, cpu.pc);
                    if (byte == 0) {
                        break;
                    }
                    value.push_back(static_cast<char>(byte));
                }
                return value;
            };
            const std::string message =
                "OSPanic " + text(cpu.gpr[3]) + ":" +
                std::to_string(static_cast<int32_t>(cpu.gpr[4])) + " " +
                text(cpu.gpr[5]);
            std::fprintf(stderr, "%s\n", message.c_str());
            throw GuestFault("STOP " + message, cpu.lr, 4, cpu.pc,
                             MemoryAccess::read);
        });
    // one-shot OSSetAlarm (Cemu coreinit_Alarm.cpp OSSetAlarm): stored
    // like OSSetPeriodicAlarm above; dispatched only with NWIIU_ALARM_FIRE=1.
    runtime.register_handler(
        "coreinit", "OSSetAlarm",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t alarm = cpu.gpr[3];
            validate_range(alarm, abi::kOsAlarmSize, cpu.pc,
                           MemoryAccess::read);
            validate_range(alarm, abi::kOsAlarmSize, cpu.pc,
                           MemoryAccess::write);
            if (abi::read_u32(memory_, alarm, abi::kAlarmTagOffset,
                              cpu.pc) != abi::kOsAlarmTag) {
                fault("invalid alarm", alarm, abi::kOsAlarmSize, cpu.pc,
                      MemoryAccess::read);
            }
            const uint64_t delay = static_cast<uint64_t>(cpu.gpr[5]) << 32 |
                                   cpu.gpr[6];
            const uint64_t now = machine_ == nullptr
                                     ? ticks_
                                     : machine_->current_time_ticks();
            abi::write_u32(memory_, alarm, abi::kAlarmCallbackOffset,
                           cpu.gpr[7], cpu.pc);
            abi::write_u64(memory_, alarm, abi::kAlarmNextFireOffset,
                           now + delay, cpu.pc);
            abi::write_u64(memory_, alarm, abi::kAlarmPeriodOffset, 0,
                           cpu.pc);
            abi::write_u32(memory_, alarm, abi::kAlarmStateOffset, 1, cpu.pc);
            abi::write_u32(memory_, alarm, abi::kAlarmContextOffset, 0,
                           cpu.pc);
            arm_alarm(alarm, now + delay, 0, cpu.gpr[7]);
            cpu.gpr[3] = 1;
            return HleAction::return_to_lr;
        });
    // STOP list: no Cemu/WWHD implementation or needs guest-context /
    // guest-callback machinery this runtime does not have.
    for (const auto& [symbol, why] :
         {std::pair<const char*, const char*>{
              "MEMVisitAllocatedForExpHeap",
              "needs a guest visitor callback loop over the used-block chain"},
          {"OSSaveContext", "setjmp-like CPU context capture"},
          {"OSLoadContext", "CPU context restore"},
          {"OSSwitchStack", "stack switch with a guest call"},
          {"OSDynLoad_GetLoaderHeapStatistics",
           "no reference implementation"}}) {
        runtime.register_handler(
            "coreinit", symbol,
            [symbol = std::string(symbol), why = std::string(why)](
                CPUContext& cpu, GuestMemory&) -> HleAction {
                throw GuestFault("STOP unsupported HLE coreinit::" + symbol +
                                     " (" + why + ")",
                                 cpu.lr, 4, cpu.pc, MemoryAccess::read);
            });
    }
    runtime.register_handler(
        "coreinit", "__ghs_flock_destroy",
        [this](CPUContext& cpu, GuestMemory&) {
            if (cpu.gpr[3] >= abi::kGhsIobCount) {
                fault("invalid GHS file lock index", cpu.gpr[3], 4, cpu.pc);
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "__ghs_flock_file",
        [this](CPUContext& cpu, GuestMemory&) {
            if (cpu.gpr[3] >= abi::kGhsIobCount) {
                fault("invalid GHS file lock index", cpu.gpr[3], 4, cpu.pc);
            }
            return lock_mutex(abi::kGhsMutex, cpu);
        });
    runtime.register_handler(
        "coreinit", "__ghs_flock_ptr",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t pointer = cpu.gpr[3];
            uint32_t base = abi::kGhsIob;
            const auto in_iob = [pointer](uint32_t candidate) {
                return pointer >= candidate &&
                       pointer <
                           candidate +
                               abi::kGhsIobEntrySize * abi::kGhsIobCount &&
                       (pointer - candidate) % abi::kGhsIobEntrySize == 0;
            };
            if (!in_iob(base)) {
                const auto alias = std::find_if(
                    image_.imports.begin(), image_.imports.end(),
                    [&in_iob](const auto& entry) {
                        return entry.second.module == "coreinit" &&
                               entry.second.symbol == "_iob" &&
                               in_iob(entry.first);
                    });
                if (alias == image_.imports.end()) {
                    fault("invalid GHS file pointer", pointer,
                          abi::kGhsIobEntrySize, cpu.pc);
                }
                base = alias->first;
            }
            const uint32_t index =
                (pointer - base) / abi::kGhsIobEntrySize;
            cpu.gpr[3] = abi::kGhsFlocks + index * sizeof(uint32_t);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "__ghs_funlock_file",
        [this](CPUContext& cpu, GuestMemory&) {
            if (cpu.gpr[3] >= abi::kGhsIobCount) {
                fault("invalid GHS file lock index", cpu.gpr[3], 4, cpu.pc);
            }
            return unlock_mutex(abi::kGhsMutex, cpu);
        });
    runtime.register_handler(
        "coreinit", "__ghsLock",
        [this](CPUContext& cpu, GuestMemory&) {
            return lock_mutex(abi::kGhsMutex, cpu);
        });
    runtime.register_handler(
        "coreinit", "__ghsUnlock",
        [this](CPUContext& cpu, GuestMemory&) {
            return unlock_mutex(abi::kGhsMutex, cpu);
        });
    runtime.register_handler(
        "coreinit", "__ghs_mtx_dst",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t pointer = cpu.gpr[3];
            const uint32_t address = pointer_to_mutex(cpu, memory);
            auto& state = mutex(address, cpu.pc);
            if (state.owner != 0 || !state.waiters.empty()) {
                fault("destroying locked GHS mutex", address,
                      abi::kOsMutexSize, cpu.pc);
            }
            mutexes_.erase(address);
            free_expanded(abi::kMem2Heap, address, cpu.pc);
            validate_range(pointer, 4, cpu.pc, MemoryAccess::write);
            memory.write32(pointer, 0, cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "__ghs_mtx_init",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t pointer = cpu.gpr[3];
            if ((pointer & 3) != 0) {
                fault("invalid GHS mutex pointer alignment", pointer, 4,
                      cpu.pc);
            }
            validate_range(pointer, 4, cpu.pc, MemoryAccess::write);
            const uint32_t address = allocate_expanded(
                abi::kMem2Heap, abi::kOsMutexSize, 8, cpu.pc);
            if (address == 0) {
                fault("GHS mutex heap exhausted", abi::kMem2Heap, 4,
                      cpu.pc);
            }
            init_mutex(address, cpu.pc);
            memory.write32(pointer, address, cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "__ghs_mtx_lock",
        [this](CPUContext& cpu, GuestMemory& memory) {
            return lock_mutex(pointer_to_mutex(cpu, memory), cpu);
        });
    runtime.register_handler(
        "coreinit", "__ghs_mtx_unlock",
        [this](CPUContext& cpu, GuestMemory& memory) {
            return unlock_mutex(pointer_to_mutex(cpu, memory), cpu);
        });
    runtime.register_handler(
        "coreinit", "exit", [](CPUContext&, GuestMemory&) {
            return HleAction::exit;
        });
    runtime.register_handler(
        "coreinit", "_Exit", [](CPUContext&, GuestMemory&) {
            return HleAction::exit;
        });
    for (const char* symbol : {"__atexit_cleanup", "__stdio_cleanup"}) {
        runtime.register_handler(
            "coreinit", symbol,
            [](CPUContext&, GuestMemory&) {
                return HleAction::return_to_lr;
            });
    }
    runtime.register_handler(
        "coreinit", "memmove",
        [](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t destination = cpu.gpr[3];
            const uint32_t source = cpu.gpr[4];
            const uint32_t count = cpu.gpr[5];
            if (memcpy_fast_on() &&
                memory.move_bytes(destination, source, count, cpu.pc)) {
                cpu.gpr[3] = destination;
                return HleAction::return_to_lr;
            }
            memory.validate_range(source, count, cpu.pc, MemoryAccess::read);
            memory.validate_range(destination, count, cpu.pc,
                                  MemoryAccess::write);
            std::array<uint8_t, 4096> buffer{};
            if (destination > source && destination - source < count) {
                uint32_t remaining = count;
                while (remaining != 0) {
                    const uint32_t amount =
                        std::min<uint32_t>(buffer.size(), remaining);
                    remaining -= amount;
                    const std::span chunk(buffer.data(), amount);
                    memory.read_bytes(source + remaining, chunk, cpu.pc);
                    memory.write_bytes(destination + remaining, chunk, cpu.pc);
                }
            } else {
                for (uint32_t copied = 0; copied < count;) {
                    const uint32_t amount =
                        std::min<uint32_t>(buffer.size(), count - copied);
                    const std::span chunk(buffer.data(), amount);
                    memory.read_bytes(source + copied, chunk, cpu.pc);
                    memory.write_bytes(destination + copied, chunk, cpu.pc);
                    copied += amount;
                }
            }
            cpu.gpr[3] = destination;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "memcpy",
        [](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t destination = cpu.gpr[3];
            const uint32_t source = cpu.gpr[4];
            const uint32_t count = cpu.gpr[5];
            if (memcpy_fast_on() &&
                memory.move_bytes(destination, source, count, cpu.pc)) {
                cpu.gpr[3] = destination;
                return HleAction::return_to_lr;
            }
            memory.validate_range(source, count, cpu.pc, MemoryAccess::read);
            memory.validate_range(destination, count, cpu.pc,
                                  MemoryAccess::write);
            std::array<uint8_t, 4096> buffer{};
            for (uint32_t copied = 0; copied < count;) {
                const uint32_t amount =
                    std::min<uint32_t>(buffer.size(), count - copied);
                const std::span chunk(buffer.data(), amount);
                memory.read_bytes(source + copied, chunk, cpu.pc);
                memory.write_bytes(destination + copied, chunk, cpu.pc);
                copied += amount;
            }
            cpu.gpr[3] = destination;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "coreinit", "memset",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t destination = cpu.gpr[3];
            const uint8_t value = static_cast<uint8_t>(cpu.gpr[4]);
            const uint32_t count = cpu.gpr[5];
            memory.validate_range(destination, count, cpu.pc,
                                  MemoryAccess::write);
            const std::array pattern{value};
            memory.fill(destination, count, pattern, cpu.pc);
            cpu.gpr[3] = destination;
            return HleAction::return_to_lr;
        });
    register_extra_handlers(runtime);
}
} // namespace nwii::runtime

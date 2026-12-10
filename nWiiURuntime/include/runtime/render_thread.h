#pragma once
// csrender NWIIU_RENDER_THREAD (default off): live-read render thread.
//
// The guest host thread (single producer: all guest cores are cooperative)
// hands each GX2 event to the render thread through a fixed ring of recycled
// slots. Nothing the renderer reads from guest memory is copied; ordering
// against guest writes is kept by ticket fences instead:
//
//   ticket = ring.commit()      number of commands submitted so far
//   ring.wait(ticket)           producer blocks until that many are completed
//   ring.drain()                wait(submitted())
//
// Pure C++ (no SDL, no GX2) so the queue / fence / ordering rules are unit
// tested on synthetic command streams (tests/render_thread_test.cpp).

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

namespace nwii::runtime::rthread {

enum class Mode : uint8_t {
    off,
    on,      // producer and consumer overlap; fences only where required
    serial,  // stress / ordering proof: every command is waited for
};

// NWIIU_RENDER_THREAD: unset / "" / 0 / off = off, 1 / on = on, 2 / serial =
// serial. Anything else is off (an unknown value must not change rendering).
inline Mode parse_mode(const char* value) {
    if (value == nullptr) return Mode::off;
    const std::string_view text{value};
    if (text == "1" || text == "on") return Mode::on;
    if (text == "2" || text == "serial") return Mode::serial;
    return Mode::off;
}

// NWIIU_RENDER_THREAD_RING: slots in the command ring. Default 256; a value
// is clamped to 64..4096 (each slot holds a GX2 state copy, ~12.5 KB). With
// NWIIU_RENDER_THREAD_FRAMES=1 the ring bounds how far the render thread may
// lag, so it must hold a whole frame of commands to overlap one.
inline size_t parse_ring_slots(const char* value, size_t fallback = 256) {
    if (value == nullptr || *value == 0) return fallback;
    size_t slots = 0;
    for (const char* c = value; *c != 0; ++c) {
        if (*c < '0' || *c > '9') return fallback;
        slots = slots * 10 + static_cast<size_t>(*c - '0');
        if (slots > 1u << 20) return 4096;
    }
    return slots < 64 ? 64 : slots > 4096 ? 4096 : slots;
}

inline void cpu_relax() {
#if defined(__aarch64__)
    __asm__ __volatile__("isb");
#elif defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#else
    std::this_thread::yield();
#endif
}

// 64-bit content hash of guest ranges (NWIIU_RENDER_THREAD_VERIFY). Not
// cryptographic; equal bytes in equal order give equal values.
struct RangeHash {
    uint64_t value{0x9E3779B97F4A7C15ull};
    void add(const uint8_t* data, size_t size) {
        uint64_t h = value ^ (uint64_t{size} * 0xFF51AFD7ED558CCDull);
        while (size >= 8) {
            uint64_t word;
            std::memcpy(&word, data, 8);
            h = (h ^ word) * 0xC4CEB9FE1A85EC53ull;
            h ^= h >> 29;
            data += 8;
            size -= 8;
        }
        uint64_t tail = 0;
        if (size != 0) std::memcpy(&tail, data, size);
        h = (h ^ tail) * 0xC4CEB9FE1A85EC53ull;
        h ^= h >> 32;
        value = h;
    }
};

// Single-producer / single-consumer ring of reusable slots with a ticket
// fence. Slots keep their storage between uses (no per-command allocation).
template <class T> class Ring {
public:
    struct Stats {
        uint64_t full_waits{};      // begin() found the ring full
        uint64_t producer_parks{};  // producer slept on the condition variable
        uint64_t consumer_parks{};  // consumer slept on the condition variable
        uint64_t max_depth{};
    };
    enum class Wake : uint8_t { work, interrupted, timeout };

    // capacity is rounded up to a power of two. spin = relax iterations
    // before either side parks (0 = park at once, used by tests).
    explicit Ring(size_t capacity = 1024, uint32_t spin = 2000)
        : spin_(spin) {
        size_t size = 2;
        while (size < capacity) size <<= 1;
        mask_ = size - 1;
        slots_ = std::make_unique<T[]>(size);
    }
    Ring(const Ring&) = delete;
    Ring& operator=(const Ring&) = delete;

    size_t capacity() const { return mask_ + 1; }

    // ---- producer ----
    // Slot for the next command. Blocks while the ring is full (back
    // pressure); after fail() it never blocks.
    T& begin() {
        const uint64_t head = head_.load(std::memory_order_relaxed);
        if (head - tail_.load(std::memory_order_acquire) >= capacity()) {
            ++full_waits_;
            if (!wait(head - capacity() + 1)) {
                // Failed and still full: the command is dropped, the caller
                // gets a private slot so it never touches one in use.
                if (overflow_ == nullptr) overflow_ = std::make_unique<T>();
                dropping_ = true;
                return *overflow_;
            }
        }
        return slots_[head & mask_];
    }
    // Publishes the slot from begin(). Returns its ticket.
    uint64_t commit() {
        if (dropping_) {
            dropping_ = false;
            return head_.load(std::memory_order_relaxed);
        }
        const uint64_t ticket = head_.load(std::memory_order_relaxed) + 1;
        head_.store(ticket, std::memory_order_seq_cst);
        const uint64_t depth = ticket - tail_.load(std::memory_order_relaxed);
        if (depth > max_depth_.load(std::memory_order_relaxed))
            max_depth_.store(depth, std::memory_order_relaxed);
        if (consumer_parked_.load(std::memory_order_seq_cst)) {
            std::lock_guard lock(mutex_);
            work_cv_.notify_one();
        }
        return ticket;
    }
    uint64_t submitted() const { return head_.load(std::memory_order_acquire); }
    uint64_t completed() const { return tail_.load(std::memory_order_acquire); }
    // Blocks until `ticket` commands are completed. False = the ring failed
    // (the consumer reported an error); the caller must not rely on order.
    bool wait(uint64_t ticket) {
        for (uint32_t i = 0;; ++i) {
            if (tail_.load(std::memory_order_seq_cst) >= ticket) return true;
            if (failed_.load(std::memory_order_acquire)) return false;
            if (i >= spin_) break;
            cpu_relax();
        }
        std::unique_lock lock(mutex_);
        ++producer_parks_;
        producer_waiting_.store(true, std::memory_order_seq_cst);
        done_cv_.wait(lock, [&] {
            return tail_.load(std::memory_order_seq_cst) >= ticket ||
                   failed_.load(std::memory_order_acquire);
        });
        producer_waiting_.store(false, std::memory_order_seq_cst);
        return tail_.load(std::memory_order_seq_cst) >= ticket;
    }
    bool drain() { return wait(submitted()); }

    // ---- consumer ----
    // Oldest unfinished command, or nullptr when the ring is empty.
    T* peek() {
        const uint64_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_seq_cst)) return nullptr;
        return &slots_[tail & mask_];
    }
    // Marks the command from peek() finished and releases its fence.
    void complete() {
        tail_.store(tail_.load(std::memory_order_relaxed) + 1,
                    std::memory_order_seq_cst);
        if (producer_waiting_.load(std::memory_order_seq_cst)) {
            std::lock_guard lock(mutex_);
            done_cv_.notify_all();
        }
    }
    // Waits for a command, an interrupt() or the deadline.
    Wake wait_work(std::chrono::steady_clock::time_point deadline) {
        for (uint32_t i = 0;; ++i) {
            if (interrupt_.exchange(false, std::memory_order_seq_cst))
                return Wake::interrupted;
            if (tail_.load(std::memory_order_relaxed) !=
                head_.load(std::memory_order_seq_cst))
                return Wake::work;
            if (i >= spin_) break;
            cpu_relax();
        }
        std::unique_lock lock(mutex_);
        ++consumer_parks_;
        consumer_parked_.store(true, std::memory_order_seq_cst);
        const bool woke = work_cv_.wait_until(lock, deadline, [&] {
            return interrupt_.load(std::memory_order_seq_cst) ||
                   tail_.load(std::memory_order_relaxed) !=
                       head_.load(std::memory_order_seq_cst);
        });
        consumer_parked_.store(false, std::memory_order_seq_cst);
        if (interrupt_.exchange(false, std::memory_order_seq_cst))
            return Wake::interrupted;
        return woke ? Wake::work : Wake::timeout;
    }

    // ---- any thread ----
    // Makes the consumer's wait_work() return Wake::interrupted once.
    void interrupt() {
        interrupt_.store(true, std::memory_order_seq_cst);
        std::lock_guard lock(mutex_);
        work_cv_.notify_one();
    }
    // Consumer error: every current and later wait() returns false at once.
    void fail() {
        failed_.store(true, std::memory_order_release);
        std::lock_guard lock(mutex_);
        done_cv_.notify_all();
    }
    bool failed() const { return failed_.load(std::memory_order_acquire); }

    Stats stats() const {
        return {full_waits_, producer_parks_.load(), consumer_parks_.load(),
                max_depth_.load(std::memory_order_relaxed)};
    }
    void reset_max_depth() { max_depth_.store(0, std::memory_order_relaxed); }

private:
    std::unique_ptr<T[]> slots_;
    size_t mask_{};
    uint32_t spin_{};
    alignas(64) std::atomic<uint64_t> head_{0};  // submitted (producer writes)
    alignas(64) std::atomic<uint64_t> tail_{0};  // completed (consumer writes)
    alignas(64) std::atomic<bool> consumer_parked_{false};
    std::atomic<bool> producer_waiting_{false};
    std::atomic<bool> interrupt_{false};
    std::atomic<bool> failed_{false};
    std::atomic<uint64_t> max_depth_{0};
    uint64_t full_waits_{};  // producer only
    std::unique_ptr<T> overflow_;  // producer only
    bool dropping_{};              // producer only
    std::atomic<uint64_t> producer_parks_{0};
    std::atomic<uint64_t> consumer_parks_{0};
    std::mutex mutex_;
    std::condition_variable work_cv_;
    std::condition_variable done_cv_;
};

// csrender stage 2b NWIIU_RENDER_THREAD_SURF_ASYNC=1 (default off): a surface
// request (copy / clear / depth copy) whose answer the guest only needs to
// pick between "done on the GPU" and "guest-RAM fallback" is queued without
// a fence when the last answer for the same request key was "handled". The
// key is a content hash of the request (kind, arguments, descriptor bytes).
// The render thread publishes every answer; an answer of "not handled" for a
// request that was queued without a wait is a misprediction: the render
// thread runs the guest-RAM fallback itself (in queue order) and the guest
// takes the synchronous path for that key from then on, until the GPU
// handles it again.
class SurfacePredictor {
public:
    // Guest thread: true = queue `key` without waiting for its answer.
    bool predict_handled(uint64_t key) {
        std::lock_guard lock(mutex_);
        const auto it = find(key);
        return it != nullptr && it->handled;
    }
    // Render thread: the answer for one executed request. Returns true when
    // the request was queued without a wait and was not handled (the caller
    // must run the fallback).
    bool resolve(uint64_t key, bool queued_async, bool handled) {
        {
            std::lock_guard lock(mutex_);
            Entry* entry = find(key);
            if (entry == nullptr) {
                entry = &entries_[next_];
                next_ = (next_ + 1) % kEntries;
                entry->key = key;
            }
            entry->handled = handled;
        }
        if (queued_async && !handled) {
            mispredicts_.fetch_add(1, std::memory_order_release);
            return true;
        }
        return false;
    }
    uint64_t mispredicts() const { return mispredicts_.load(std::memory_order_acquire); }
    // Guest thread: true once for every new batch of mispredictions since
    // the last call (the caller drains the ring and logs).
    bool take_new_mispredicts() {
        const uint64_t now = mispredicts();
        if (now == seen_) return false;
        seen_ = now;
        return true;
    }

private:
    struct Entry {
        uint64_t key{};
        bool handled{};
    };
    // Small fixed table (a title issues a handful of distinct requests per
    // frame); round-robin replacement, so memory stays bounded.
    static constexpr size_t kEntries = 256;
    Entry* find(uint64_t key) {
        for (auto& entry : entries_)
            if (entry.key == key && key != 0) return &entry;
        return nullptr;
    }
    std::mutex mutex_;
    Entry entries_[kEntries]{};
    size_t next_{};
    std::atomic<uint64_t> mispredicts_{0};
    uint64_t seen_{};  // guest thread only
};

// NWIIU_RENDER_THREAD_SURF_ASYNC: 0 off (default, anything unknown), 1 clears
// only, 2 clears + copies + depth copies.
inline uint32_t parse_surf_async(const char* value) {
    if (value == nullptr || value[0] == 0 || value[1] != 0) return 0;
    return value[0] == '1' ? 1 : value[0] == '2' ? 2 : 0;
}

// The level the render thread runs with. Level 2 (copies and depth converts
// without the surface fence) is only correct when queued draws carry their
// inputs by value (NWIIU_RENDER_THREAD_SNAP >= 1): without the copies a
// title that rewrites draw inputs after GX2CopySurface returns (Color
// Splash: uniform blocks) reaches queued draws. So level 2 without
// snapshots runs as level 1; serial mode always fences.
inline uint32_t effective_surf_async(uint32_t level, uint32_t snap_level, bool serial) {
    if (serial) return 0;
    if (level >= 2 && snap_level == 0) return 1;
    return level;
}

// Key of a surface request: kind, argument words and the descriptor bytes.
// Never 0 (0 = "no key": always synchronous).
inline uint64_t surface_request_key(uint32_t kind, const uint32_t* words, size_t word_count,
                                    const uint8_t* bytes, size_t byte_count) {
    RangeHash hash;
    hash.add(reinterpret_cast<const uint8_t*>(&kind), sizeof kind);
    if (word_count != 0) hash.add(reinterpret_cast<const uint8_t*>(words), word_count * 4);
    if (byte_count != 0) hash.add(bytes, byte_count);
    return hash.value == 0 ? 1 : hash.value;
}

// pmfix (2026-12-07): the key of one renderer surface request
// (SplashRenderer::live_surface_request) from its by-value descriptor copies:
// kind, mode, sub-resource word, which descriptors are present, and their
// bytes, concatenated. The descriptor addresses are not part of it: the
// render thread answers from the copied bytes, so two requests with equal
// bytes get the same answer. A GX2CopySurface replayed from a display list
// (upstream e012ae8 records the copy) passes copies of its two GX2Surface
// descriptors stored in the list's replay block, behind the list's other
// payload (indices, uniforms), so their address moves whenever that payload
// changes size or the block moves. With the addresses in the key such a copy
// was rarely predicted, and each unpredicted one fenced on the whole queued
// frame (Color Splash: +1.1 ms route / +2.3 ms fountain main thread).
inline uint64_t surface_op_key(uint32_t kind, uint32_t mode, uint32_t sub_resource_args,
                               bool has_first, bool has_second, const uint8_t* bytes,
                               size_t byte_count) {
    const std::array<uint32_t, 3> words{
        mode, sub_resource_args, (has_first ? 1u : 0u) | (has_second ? 2u : 0u)};
    return surface_request_key(kind, words.data(), words.size(), bytes, byte_count);
}

// csrender stage 2c NWIIU_RENDER_THREAD_SNAP=1 (default off): by-value copy
// of the guest ranges a queued draw reads (uniform blocks, indices, vertex
// buffers, texture / sampler descriptors), taken when the draw is queued, so
// a guest write that overtakes the queued draw cannot change what it renders
// (the synchronous renderer reads them at that same point).
//
// The bytes live in one circular arena shared by all commands. A command's
// bytes are released when the render thread has completed its ticket; the
// producer reclaims space in ticket order and waits only when the arena is
// full of bytes still in flight.
struct SnapRange {
    uint32_t address{};  // guest address of the first byte
    uint32_t size{};
    uint64_t offset{};   // physical offset in the arena storage
};

class SnapArena {
public:
    struct Stats {
        uint64_t bytes{};       // bytes copied
        uint64_t ranges{};
        uint64_t waits{};       // allocations that had to wait for the consumer
        uint64_t overflow{};    // ranges that did not fit (read live instead)
    };

    // capacity in bytes, rounded up to 64. `extra` bytes after the circular
    // part are not managed by the arena (stage 2e: DescCache slots), so a
    // SnapRange can point there with offset >= capacity() and one SnapView
    // base serves both.
    explicit SnapArena(size_t capacity, size_t extra = 0)
        : capacity_(capacity < 64 ? 64 : (capacity + 63) & ~size_t{63}),
          extra_(extra),
          storage_(std::make_unique<uint8_t[]>(capacity_ + extra_)) {}
    SnapArena(const SnapArena&) = delete;
    SnapArena& operator=(const SnapArena&) = delete;

    size_t capacity() const { return capacity_; }
    const uint8_t* base() const { return storage_.get(); }
    // the unmanaged tail: [extra_offset(), extra_offset() + extra_size())
    uint8_t* extra() { return extra_ != 0 ? storage_.get() + capacity_ : nullptr; }
    uint64_t extra_offset() const { return capacity_; }
    size_t extra_size() const { return extra_; }
    uint64_t in_use() const { return head_ - tail_; }

    // Producer: room for `size` bytes owned by the command that will be
    // published with `ticket`. `completed()` returns the consumer's completed
    // count; `wait(t)` blocks until t commands are completed (false = the
    // consumer failed). Returns the storage or nullptr when the bytes cannot
    // fit (larger than everything not owned by `ticket` itself, or failure);
    // the caller then reads the range live.
    template <class Completed, class Wait>
    uint8_t* alloc(size_t size, uint64_t ticket, Completed&& completed, Wait&& wait,
                   uint64_t* offset) {
        if (size == 0 || size > capacity_) {
            ++stats_.overflow;
            return nullptr;
        }
        const uint64_t done = completed();
        while (count_ != 0 && front().ticket <= done) pop();
        bool waited = false;
        size_t pad = 0;
        for (;;) {
            const size_t pos = static_cast<size_t>(head_ % capacity_);
            pad = pos + size > capacity_ ? capacity_ - pos : 0;
            if (head_ + pad + size - tail_ <= capacity_) break;
            if (count_ == 0) {
                // nothing in flight: restart at the beginning of the storage
                head_ = tail_ = head_ + (capacity_ - pos);
                continue;
            }
            if (front().ticket >= ticket) {
                // only this command's own bytes are left: it cannot wait for
                // itself
                ++stats_.overflow;
                return nullptr;
            }
            if (!waited) {
                ++stats_.waits;
                waited = true;
            }
            if (!wait(front().ticket)) {
                ++stats_.overflow;
                return nullptr;
            }
            pop();
        }
        head_ += pad;
        const uint64_t start = head_ % capacity_;
        head_ += size;
        if (count_ != 0 && back().ticket == ticket) {
            back().end = head_;
        } else {
            push({head_, ticket});
        }
        stats_.bytes += size;
        ++stats_.ranges;
        *offset = start;
        return storage_.get() + start;
    }

    Stats take_stats() {
        const Stats out = stats_;
        stats_ = {};
        return out;
    }

private:
    struct Owner {
        uint64_t end{};     // monotonic byte position after the command's bytes
        uint64_t ticket{};  // the command's ticket
    };
    // FIFO of owners (producer only), grows by doubling.
    Owner& front() { return owners_[first_ & (owner_cap_ - 1)]; }
    Owner& back() { return owners_[(first_ + count_ - 1) & (owner_cap_ - 1)]; }
    void pop() {
        tail_ = front().end;
        ++first_;
        --count_;
    }
    void push(Owner owner) {
        if (count_ == owner_cap_) {
            const size_t next = owner_cap_ == 0 ? 256 : owner_cap_ * 2;
            auto grown = std::make_unique<Owner[]>(next);
            for (size_t i = 0; i < count_; ++i)
                grown[i] = owners_[(first_ + i) & (owner_cap_ - 1)];
            owners_ = std::move(grown);
            owner_cap_ = next;
            first_ = 0;
        }
        owners_[(first_ + count_) & (owner_cap_ - 1)] = owner;
        ++count_;
    }

    size_t capacity_;
    size_t extra_{};
    std::unique_ptr<uint8_t[]> storage_;
    uint64_t head_{};  // monotonic: next byte to hand out
    uint64_t tail_{};  // monotonic: first byte still owned
    std::unique_ptr<Owner[]> owners_;
    size_t owner_cap_{}, first_{}, count_{};
    Stats stats_;
};

// csrender stage 2e NWIIU_RENDER_THREAD_SNAP_DESC=1 (with SNAP=2, default
// off): texture / sampler / colour / depth descriptors (<= 0xB0 bytes) are
// copied once and shared by every later command whose bytes at queue time are
// equal, instead of one arena copy per command (~19 k per frame at the
// fountain, a few hundred distinct).
//
// Guest-write-safe rule. A command may reference a slot only if the slot's
// bytes equal the live guest bytes at the moment the command is queued
// (checked with memcmp on every use, or the slot was just filled from them).
// So a command sees exactly what a stage 2d copy taken at the same point would
// hold, whatever the guest wrote before. A guest rewrite of a descriptor in
// the middle of a frame makes the next use compare unequal: that use gets a
// NEW slot with the new bytes and the address maps to it; the old slot keeps
// its bytes for the commands already queued. A slot is written only when it
// is free, and it becomes free only when (a) no address maps to it any more
// (no new references) and (b) the consumer completed the last ticket that
// referenced it (tickets are monotonic, so no queued command still reads it).
// The ring's completed count is an acquire load after the consumer's release,
// and slot bytes are written before the command is committed (release), so
// the render thread never reads a slot while the guest writes it.
//
// Per frame (end_frame at the swap) addresses not used in that frame are
// unmapped, so the table holds what the current scene binds. Producer
// (guest thread) only; the render thread just reads slot bytes through its
// SnapView. Table full / no free slot -> miss (the caller copies as stage 2d).
class DescCache {
public:
    static constexpr uint32_t kStride = 0xB0;  // largest descriptor (GX2DepthBuffer 0xAC)
    static constexpr uint64_t kMiss = ~uint64_t{0};
    struct Stats {
        uint64_t hits{};      // equal bytes: shared slot
        uint64_t fills{};     // new address: slot filled
        uint64_t rewrites{};  // same address, different bytes: new slot
        uint64_t misses{};    // no slot / table full / too large: caller copies
    };

    // `storage` = slots * kStride bytes, `base_offset` = its offset from the
    // SnapView base (SnapArena::extra_offset()).
    DescCache(uint8_t* storage, uint64_t base_offset, uint32_t slots)
        : storage_(storage), base_offset_(base_offset), meta_(slots) {
        uint32_t cap = 16;
        while (cap < slots * 2u) cap *= 2;
        table_.assign(cap, Entry{});
        free_.reserve(slots);
        for (uint32_t i = slots; i-- > 0;) free_.push_back(i);
    }
    static size_t storage_bytes(uint32_t slots) { return size_t{slots} * kStride; }

    // Offset (from the view base) of a slot holding exactly `live[0, size)`
    // for guest `address`, referenced by the command with `ticket`, or kMiss.
    // `completed` = the consumer's completed count (read once per command).
    uint64_t get(uint32_t address, uint32_t size, const uint8_t* live, uint64_t ticket,
                 uint64_t completed) {
        if (size == 0 || size > kStride || address == 0) {
            ++stats_.misses;
            return kMiss;
        }
        const uint64_t key = (uint64_t{size} << 32) | address;
        Entry* e = find(key);
        if (e != nullptr && e->slot != kNone) {
            Meta& m = meta_[e->slot];
            if (std::memcmp(slot(e->slot), live, size) == 0) {
                m.last_ticket = ticket;
                m.frame = frame_;
                ++stats_.hits;
                return offset(e->slot);
            }
            // the guest rewrote it: queued commands keep the old slot
            retire(e->slot);
            e->slot = kNone;
            ++stats_.rewrites;
            const uint32_t n = take(completed);
            if (n == kNone) {
                ++stats_.misses;
                return kMiss;
            }
            fill(n, live, size, ticket);
            e->slot = n;
            return offset(n);
        }
        if (e == nullptr) {
            if ((used_ + 1) * 2 > table_.size()) {
                ++stats_.misses;
                return kMiss;
            }
            e = insert(key);
        }
        const uint32_t n = take(completed);
        if (n == kNone) {
            ++stats_.misses;
            return kMiss;
        }
        fill(n, live, size, ticket);
        e->slot = n;
        ++stats_.fills;
        return offset(n);
    }

    // Frame boundary: unmap addresses not used since the last call (their
    // slots free once their last command completes) and start a new frame.
    void end_frame() {
        std::vector<Entry> keep;
        keep.reserve(used_);
        for (auto& e : table_) {
            if (e.key == 0) continue;
            if (e.slot != kNone && meta_[e.slot].frame == frame_) {
                keep.push_back(e);
            } else if (e.slot != kNone) {
                retire(e.slot);
            }
            e = Entry{};
        }
        used_ = 0;
        for (const auto& e : keep) insert(e.key)->slot = e.slot;
        ++frame_;
    }

    const uint8_t* slot_bytes_at(uint64_t view_offset) const {
        return storage_ + (view_offset - base_offset_);
    }
    size_t mapped() const { return used_; }
    size_t free_slots() const { return free_.size(); }
    size_t retired_slots() const { return retired_.size(); }
    Stats take_stats() {
        const Stats out = stats_;
        stats_ = {};
        return out;
    }

private:
    static constexpr uint32_t kNone = ~uint32_t{0};
    struct Entry {
        uint64_t key{};  // 0 = empty (address 0 is never cached)
        uint32_t slot{kNone};
    };
    struct Meta {
        uint64_t last_ticket{};
        uint64_t frame{~uint64_t{0}};
    };
    uint8_t* slot(uint32_t i) { return storage_ + size_t{i} * kStride; }
    uint64_t offset(uint32_t i) const { return base_offset_ + uint64_t{i} * kStride; }
    static uint64_t mix(uint64_t k) {
        k ^= k >> 29;
        k *= 0xBF58476D1CE4E5B9ull;
        return k ^ (k >> 32);
    }
    Entry* find(uint64_t key) {
        const size_t mask = table_.size() - 1;
        for (size_t i = mix(key) & mask;; i = (i + 1) & mask) {
            if (table_[i].key == key) return &table_[i];
            if (table_[i].key == 0) return nullptr;
        }
    }
    Entry* insert(uint64_t key) {
        const size_t mask = table_.size() - 1;
        size_t i = mix(key) & mask;
        while (table_[i].key != 0) i = (i + 1) & mask;
        table_[i] = {key, kNone};
        ++used_;
        return &table_[i];
    }
    void fill(uint32_t n, const uint8_t* live, uint32_t size, uint64_t ticket) {
        std::memcpy(slot(n), live, size);
        meta_[n].last_ticket = ticket;
        meta_[n].frame = frame_;
    }
    void retire(uint32_t n) { retired_.push_back(n); }
    // a free slot: from the free list, else every retired slot whose last
    // command has completed
    uint32_t take(uint64_t completed) {
        if (free_.empty()) {
            for (size_t i = 0; i < retired_.size();) {
                if (meta_[retired_[i]].last_ticket <= completed) {
                    free_.push_back(retired_[i]);
                    retired_[i] = retired_.back();
                    retired_.pop_back();
                } else {
                    ++i;
                }
            }
        }
        if (free_.empty()) return kNone;
        const uint32_t n = free_.back();
        free_.pop_back();
        return n;
    }

    uint8_t* storage_;
    uint64_t base_offset_;
    std::vector<Meta> meta_;
    std::vector<Entry> table_;
    std::vector<uint32_t> free_, retired_;
    size_t used_{};
    uint64_t frame_{};
    Stats stats_;
};

// Render-thread view of one command's copies: guest range -> copied bytes.
// A read is served from a copy only when it lies wholly inside one range;
// anything else reads live memory (exactly as without the copy).
class SnapView {
public:
    // Sorted lookup entry (render-thread scratch, see the constructor).
    struct Sorted {
        uint64_t start{}, end{};  // [start, end) guest bytes
        uint64_t max_end{};       // largest end of this and every earlier entry
        uint32_t index{};
    };
    SnapView() = default;
    // With `scratch`, more than a few ranges are sorted by start so a read
    // outside every copy (shader words, live textures) is answered with one
    // binary search instead of a scan over every range of the draw.
    SnapView(const SnapRange* ranges, size_t count, const uint8_t* base,
             std::vector<Sorted>* scratch = nullptr)
        : ranges_(ranges), count_(count), base_(base) {
        if (scratch == nullptr || count <= 4) return;
        scratch->resize(count);
        for (size_t i = 0; i < count; ++i)
            (*scratch)[i] = {ranges[i].address, uint64_t{ranges[i].address} + ranges[i].size, 0,
                             static_cast<uint32_t>(i)};
        std::sort(scratch->begin(), scratch->end(),
                  [](const Sorted& a, const Sorted& b) { return a.start < b.start; });
        uint64_t max_end = 0;
        for (auto& e : *scratch) {
            max_end = std::max(max_end, e.end);
            e.max_end = max_end;
        }
        sorted_ = scratch->data();
    }
    bool empty() const { return count_ == 0; }
    // index of the range that served the last successful find()
    size_t last() const { return last_; }
    const uint8_t* find(uint32_t address, uint64_t size) const {
        if (count_ == 0) return nullptr;
        // sequential word reads hit the same range: try the last hit first
        if (const uint8_t* p = in(ranges_[last_], address, size)) return p;
        if (sorted_ != nullptr) {
            // last entry starting at or below the address, then back while
            // an earlier entry may still reach past it
            size_t lo = 0, hi = count_;
            while (lo < hi) {
                const size_t mid = (lo + hi) / 2;
                if (sorted_[mid].start <= address) lo = mid + 1; else hi = mid;
            }
            const uint64_t end = uint64_t{address} + size;
            for (size_t i = lo; i-- > 0;) {
                if (sorted_[i].max_end < end) return nullptr;
                if (sorted_[i].end >= end) {
                    last_ = sorted_[i].index;
                    return in(ranges_[last_], address, size);
                }
            }
            return nullptr;
        }
        for (size_t i = 0; i < count_; ++i) {
            if (const uint8_t* p = in(ranges_[i], address, size)) {
                last_ = i;
                return p;
            }
        }
        return nullptr;
    }

private:
    const uint8_t* in(const SnapRange& r, uint32_t address, uint64_t size) const {
        const uint32_t off = address - r.address;  // wraps when below
        if (off >= r.size || size > uint64_t{r.size} - off) return nullptr;
        return base_ + r.offset + off;
    }
    const SnapRange* ranges_{};
    size_t count_{};
    const uint8_t* base_{};
    const Sorted* sorted_{};
    mutable size_t last_{};
};

// NWIIU_RENDER_THREAD_SNAP: 0 off (default, anything unknown), 1 every bound
// range (stage 2c), 2 only what the shaders read (stage 2d, snap_plan.h).
inline uint32_t parse_snap(const char* value) {
    if (value == nullptr || value[0] == 0 || value[1] != 0) return 0;
    return value[0] == '1' ? 1 : value[0] == '2' ? 2 : 0;
}

// csrender stage 2d VERIFY (NWIIU_RENDER_THREAD_VERIFY=1 with SNAP=2): every
// renderer read of a queued draw is compared with a record-time copy of the
// draw's whole by-reference ranges (the stage 2c set, the "shadow"). A read
// lying inside a shadow range whose bytes differ = the render thread saw a
// byte the synchronous renderer would not have seen (counted per class). A
// read inside a shadow range not served by the narrowed copies = a coverage
// miss (the narrowing missed a range the renderer reads; harmless while the
// bytes are unchanged, but it means the copy plan is incomplete).
class ReadCheck {
public:
    static constexpr size_t kKinds = 5;
    // `shadow` ranges with one kind per range (SnapKind order).
    void begin(const SnapView* shadow, const uint8_t* kinds) {
        shadow_ = shadow;
        kinds_ = kinds;
        bad_ = 0;
        miss_ = 0;
        ++draws_;
    }
    void end() {
        for (size_t k = 0; k < kKinds; ++k) {
            bad_draws_[k] += (bad_ >> k) & 1u;
            miss_draws_[k] += (miss_ >> k) & 1u;
        }
        shadow_ = nullptr;
    }
    bool active() const { return shadow_ != nullptr; }
    // One renderer read: `bytes` are what it got, `from_copy` = served by the
    // command's narrowed copies.
    void read(uint32_t address, uint64_t size, const uint8_t* bytes, bool from_copy) {
        if (shadow_ == nullptr || size == 0) return;
        const uint8_t* want = shadow_->find(address, size);
        if (want == nullptr) return;  // not a by-reference range of the draw
        const uint32_t kind = kinds_[shadow_->last()];
        ++checked_;
        read_bytes_[kind] += size;
        if (!from_copy) miss_ |= 1u << kind;
        if (std::memcmp(want, bytes, static_cast<size_t>(size)) != 0) {
            bad_ |= 1u << kind;
            if (first_bad_ == 0) first_bad_ = address;
        }
    }
    uint64_t draws() const { return draws_; }
    uint64_t checked() const { return checked_; }
    uint64_t bad(size_t kind) const { return bad_draws_[kind]; }
    uint64_t miss(size_t kind) const { return miss_draws_[kind]; }
    // bytes the renderer read inside the class's ranges (repeats counted)
    uint64_t read_bytes(size_t kind) const { return read_bytes_[kind]; }
    uint32_t first_bad_address() const { return first_bad_; }
    void reset_counts() {
        draws_ = checked_ = 0;
        bad_draws_ = {};
        miss_draws_ = {};
        read_bytes_ = {};
    }

private:
    const SnapView* shadow_{};
    const uint8_t* kinds_{};
    uint32_t bad_{}, miss_{}, first_bad_{};
    uint64_t draws_{}, checked_{};
    std::array<uint64_t, kKinds> bad_draws_{}, miss_draws_{}, read_bytes_{};
};

// Positive decimal size with a fallback (NWIIU_RENDER_THREAD_SNAP_MB /
// _VTX_KB); clamped to [lo, hi].
inline size_t parse_size(const char* value, size_t fallback, size_t lo, size_t hi) {
    if (value == nullptr || *value == 0) return fallback;
    size_t n = 0;
    for (const char* c = value; *c != 0; ++c) {
        if (*c < '0' || *c > '9') return fallback;
        n = n * 10 + static_cast<size_t>(*c - '0');
        if (n > hi) return hi;
    }
    return n < lo ? lo : n;
}

// Fence kinds, for the RT-STATS line.
enum FenceKind : int {
    kFenceSerial = 0,
    kFenceDrawDone,
    kFenceSwap,
    kFenceSurface,
    kFenceListRerecord,
    kFenceBlockReuse,
    kFenceSnap,
    kFenceKinds,
};
inline const char* fence_name(int kind) {
    static constexpr const char* names[kFenceKinds] = {
        "serial", "drawdone", "swap", "surface", "rerecord", "blockreuse", "snap"};
    return kind >= 0 && kind < kFenceKinds ? names[kind] : "?";
}

} // namespace nwii::runtime::rthread

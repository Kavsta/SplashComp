#pragma once
// pmspeed2 NWIIU_SCAN_ASYNC: pure state machine for the fenced scan readback
// ring. The renderer submits the scan-buffer readback with a fence and keeps
// going; completed slots are resolved (encoded + uploaded) in submit order at
// the next scan copy, so the presented frame is one swap late and the CPU only
// blocks when every slot is still in flight.
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace nwii::runtime {

inline bool scan_async_enabled(const char* value) {
    return value != nullptr && value[0] != '\0' && value[0] != '0';
}
// tphd-perf: NWIIU_SCAN_ASYNC=2 also takes the plain RGBA8 TV copy (no
// transfer: the readback bytes are the presented bytes) through the ring.
// 0 = off, 1 = the sRGB-encoding float copies only (as before), 2 = both.
inline int scan_async_level(const char* value) {
    if (!scan_async_enabled(value)) return 0;
    return value[0] == '2' && value[1] == '\0' ? 2 : 1;
}

template <std::size_t N>
class ScanAsyncRing {
    static_assert(N >= 2, "ring needs at least two slots");

public:
    static constexpr std::size_t kSlots = N;

    // Slot for the next submit; nullopt when every slot is in flight (the
    // caller must resolve the oldest one first, blocking if needed).
    std::optional<std::size_t> free_slot() const {
        if (count_ == N) {
            return std::nullopt;
        }
        return (head_ + count_) % N;
    }
    // Marks the slot returned by free_slot() as submitted (sequence number
    // = number of submits so far).
    void submitted() {
        ++count_;
        ++submit_seq_;
    }
    // Oldest in-flight slot (the next one that may be resolved), if any.
    std::optional<std::size_t> oldest() const {
        if (count_ == 0) {
            return std::nullopt;
        }
        return head_;
    }
    // Newest in-flight slot (what a synchronous drain must wait for last).
    std::optional<std::size_t> newest() const {
        if (count_ == 0) {
            return std::nullopt;
        }
        return (head_ + count_ - 1) % N;
    }
    // The oldest slot has been resolved (or dropped).
    void resolved() {
        if (count_ != 0) {
            head_ = (head_ + 1) % N;
            --count_;
            ++resolve_seq_;
        }
    }
    std::size_t in_flight() const { return count_; }
    bool empty() const { return count_ == 0; }
    uint64_t submits() const { return submit_seq_; }
    uint64_t resolves() const { return resolve_seq_; }
    // Frames the displayed image lags behind the newest submit.
    uint64_t lag() const { return submit_seq_ - resolve_seq_; }

private:
    std::size_t head_{};
    std::size_t count_{};
    uint64_t submit_seq_{};
    uint64_t resolve_seq_{};
};

// pmharden: the renderer's policy around the ring, as pure functions over
// callbacks so it can be tested without a GPU.
//
// Whether a scan copy goes through the async ring at all: gate on, TV target,
// sRGB-encoding copy from a non-RGBA8 source. Everything else is the old sync
// path (which first drains the ring so older frames never overtake it).
constexpr bool scan_async_eligible(bool gate_on, uint32_t scan_target,
                                   bool encode_transfer, bool source_rgba8) {
    return gate_on && scan_target == 1 && encode_transfer && !source_rgba8;
}
// Level 2 (tphd-perf): also a TV copy without any transfer from an RGBA8
// source; the slot is resolved as a plain byte copy (scan_async_plain).
constexpr bool scan_async_plain(int level, uint32_t scan_target, bool any_transfer,
                                bool source_rgba8) {
    return level >= 2 && scan_target == 1 && !any_transfer && source_rgba8;
}

// Resolves the oldest in-flight slot: `ready(slot)` (only asked when !wait)
// says whether the GPU finished, `resolve(slot)` consumes it. false = nothing
// resolved (empty ring, or not ready and !wait).
template <std::size_t N, class Ready, class Resolve>
bool scan_async_resolve_oldest(ScanAsyncRing<N>& ring, bool wait, Ready&& ready,
                               Resolve&& resolve) {
    const auto index = ring.oldest();
    if (!index) {
        return false;
    }
    if (!wait && !ready(*index)) {
        return false;
    }
    resolve(*index);
    ring.resolved();
    return true;
}

// Waits for and resolves every in-flight slot, oldest first (frame dumps,
// shutdown, any synchronous scan writer).
template <std::size_t N, class Ready, class Resolve>
void scan_async_drain(ScanAsyncRing<N>& ring, Ready&& ready, Resolve&& resolve) {
    while (!ring.empty()) {
        scan_async_resolve_oldest(ring, true, ready, resolve);
    }
}

// Slot for the next submit: resolves what the GPU has already finished, and
// blocks on the oldest slot (counting it in `blocked`) only when every slot is
// still in flight. The caller fills the slot and calls ring.submitted().
template <std::size_t N, class Ready, class Resolve>
std::size_t scan_async_acquire(ScanAsyncRing<N>& ring, uint64_t& blocked,
                               Ready&& ready, Resolve&& resolve) {
    while (scan_async_resolve_oldest(ring, false, ready, resolve)) {
    }
    if (!ring.free_slot()) {
        ++blocked;
        scan_async_resolve_oldest(ring, true, ready, resolve);
    }
    return *ring.free_slot();
}

}  // namespace nwii::runtime

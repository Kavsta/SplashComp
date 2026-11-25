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

}  // namespace nwii::runtime

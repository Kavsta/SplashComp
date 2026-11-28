#pragma once
// H264DEC frame-callback argument blocks live in the decoder work buffer
// after a 256-byte header, 192 bytes each. They are reused round-robin:
// a movie longer than the pool must keep delivering frames (the old
// "exhausted" path dropped every callback after the pool filled, which
// stalls the guest movie loop waiting for its next frame).
#include <cstdint>

namespace nwii::runtime::h264 {

constexpr uint32_t kCallbackArgumentOffset = 256;
constexpr uint32_t kCallbackArgumentBytes = 192;

constexpr uint32_t callback_slot_count(uint32_t work_size) {
    return work_size > kCallbackArgumentOffset
               ? (work_size - kCallbackArgumentOffset) / kCallbackArgumentBytes
               : 0;
}

// Slot for the n-th delivered frame; slots must be non-zero.
constexpr uint32_t callback_slot(uint32_t frame_index, uint32_t slots) {
    return frame_index % slots;
}

constexpr uint32_t callback_argument(uint32_t work, uint32_t slot) {
    return work + kCallbackArgumentOffset + slot * kCallbackArgumentBytes;
}

}  // namespace nwii::runtime::h264

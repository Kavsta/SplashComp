#pragma once

#include <atomic>
#include <cstdint>

// H.264 session counters: how many VideoToolbox decompression sessions were
// created and how many run on the hardware decoder. Diagnostics only (tests and
// the one-line H264-SESSION log); they never change decode behaviour.
namespace nwii::runtime::h264_stats {
extern std::atomic<uint32_t> sessions;
extern std::atomic<uint32_t> hardware_sessions;
}  // namespace nwii::runtime::h264_stats

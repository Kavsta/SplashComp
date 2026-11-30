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

// NWIIU_H264_PREWARM=1 (default off): at decoder registration (boot), a host
// thread creates and drops one VideoToolbox decompression session from a
// built-in 1280x720 parameter set. The first session of a process costs about
// 34 ms on an M-series Mac, later ones about 5 ms (b2 2026-11-30), and the
// first real session is created inside the guest's H264DECExecute call, so
// it shows up as a frame spike when a movie starts. Decode output is unchanged.
namespace nwii::runtime::h264_prewarm {
// The gate, read from the environment on each call (registration only).
bool enabled();
// Creates and invalidates one session synchronously. Returns 0 on success,
// -1 where VideoToolbox is not available, else the VideoToolbox status.
// Not counted in h264_stats::sessions.
int run_once(double* ms = nullptr);
}  // namespace nwii::runtime::h264_prewarm

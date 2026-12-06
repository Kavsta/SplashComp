// Wall-clock vblank pacing for GX2 swaps (NWIIU_SWAP_PACE).
//
// The Wii U TV scans out at 59.94 Hz. GX2SetSwapInterval(n) flips a swapped
// buffer on every n-th vblank at the earliest. The recompiled runtime has no
// display, so without pacing the swap rate is bounded only by host speed
// (PM ran ~41 fps on a 30 fps title). The pacer models an absolute vblank
// grid t0 + k * period in host wall time:
//   * a swap flips at max(next vblank after "now", last flip + interval);
//   * a late frame flips at the next vblank and does NOT accumulate debt
//     (the grid is absolute, the minimum spacing is relative to the last
//     flip, so there is never a catch-up burst);
//   * GX2WaitForVsync waits for the next vblank on the same grid.
// Clock and sleep are injected so the policy is unit-testable with a fake
// clock. All times are nanoseconds on an arbitrary monotonic epoch.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <functional>

namespace nwii::runtime {

class SwapPacer {
public:
    using NowFn = std::function<int64_t()>;
    using SleepUntilFn = std::function<void(int64_t)>;

    static constexpr int64_t kNtscVblankNs = 16683350; // 1e9 / 59.94005994
    static constexpr double kNtscHz = 60000.0 / 1001.0;

    SwapPacer(NowFn now, SleepUntilFn sleep_until,
              int64_t period_ns = kNtscVblankNs, double fps_cap = 0.0)
        : now_(std::move(now)), sleep_until_(std::move(sleep_until)),
          period_ns_(period_ns > 0 ? period_ns : kNtscVblankNs),
          cap_period_ns_(fps_cap > 0.0
                             ? static_cast<int64_t>(1e9 / fps_cap)
                             : 0) {}

    // Vblank index of the latest vblank at or before `now` (0 before start).
    uint64_t vblank_at(int64_t now) {
        start(now);
        return now <= t0_ ? 0
                          : static_cast<uint64_t>((now - t0_) / period_ns_);
    }
    uint64_t vblank_now() { return vblank_at(now_()); }
    int64_t vblank_time(uint64_t index) const {
        return t0_ + static_cast<int64_t>(index) *
                         static_cast<int64_t>(period_ns_);
    }

    // GX2SwapScanBuffers. Like the hardware the swap is queued, not waited
    // for: the flip is scheduled at vblank F = max(next vblank, previous flip
    // + interval) and the guest keeps running. Queue depth is one: a swap
    // first blocks (sleeps) until the PREVIOUS flip's vblank has been
    // reached, which bounds the rate to one flip per `interval` vblanks and
    // spaces the presents on the grid. (Waiting for the new flip itself would
    // stack with the WaitForVsync the titles call every frame and quantize a
    // 27 ms frame to 50 ms.) Returns the flip vblank index.
    uint64_t swap(uint32_t interval) {
        int64_t now = now_();
        start(now);
        if (interval == 0) {
            // GX2SetSwapInterval(0): flip immediately, no vblank wait.
            last_flip_ns_ = now;
            last_flip_vblank_ = vblank_at(now);
            ++flips_;
            return last_flip_vblank_;
        }
        const uint64_t gap = interval;
        if (flips_ != 0) {
            const int64_t when = flip_due(interval);
            if (when > now) {
                sleep_until_(when);
                now = now_();
            }
        }
        last_present_ns_ = now;
        uint64_t target = vblank_at(now) + 1;
        if (flips_ != 0 && target < last_flip_vblank_ + gap) {
            target = last_flip_vblank_ + gap;
        }
        last_flip_vblank_ = target;
        last_flip_ns_ = vblank_time(target);
        ++flips_;
        return target;
    }

    // Nanoseconds swap(interval) would sleep right now (0 = it would not).
    // NWIIU_PACE_VSYNC_SLEEP blocks the swapping guest thread for this long
    // and retries the swap, instead of sleeping the host thread, which with
    // one host thread also froze every other guest core (loader threads).
    int64_t swap_wait_ns(uint32_t interval) {
        const int64_t now = now_();
        start(now);
        if (interval == 0 || flips_ == 0) return 0;
        const int64_t when = flip_due(interval);
        return when > now ? when - now : 0;
    }

    // NWIIU_VSYNC_GRACE_US (csperf, default 0 = off): a vsync wait that
    // arrives at most `ns` after the latest vblank counts that vblank as
    // reached and moves the grid so it falls on `now` (variable-refresh
    // style). A frame that misses its vblank by 1 ms then waits 0 ms instead
    // of a whole extra vblank (34 ms frame -> 34 ms, not 50 ms).
    void set_vsync_grace_ns(int64_t ns) { grace_ns_ = ns > 0 ? ns : 0; }
    int64_t vsync_grace_ns() const { return grace_ns_; }
    uint64_t grace_hits() const { return grace_hits_; }

    // GX2WaitForVsync: sleep to the next vblank, return its index.
    uint64_t wait_vsync() {
        const int64_t now = now_();
        start(now);
        if (take_grace(now)) return vblank_at(now);
        const uint64_t target = vblank_at(now) + 1;
        taken_ = static_cast<int64_t>(target);
        sleep_until_(vblank_time(target));
        return target;
    }

    // Nanoseconds from now to the next vblank on the grid (always > 0). Used
    // when a vsync wait blocks the guest thread instead of the host thread.
    int64_t ns_to_next_vblank() {
        const int64_t now = now_();
        start(now);
        if (take_grace(now)) return 1;
        const uint64_t target = vblank_at(now) + 1;
        taken_ = static_cast<int64_t>(target);
        return vblank_time(target) - now;
    }
    uint64_t flips() const { return flips_; }
    uint64_t last_flip_vblank() const { return last_flip_vblank_; }
    int64_t period_ns() const { return period_ns_; }

private:
    // Earliest time the next flip may be presented (queue depth one): the
    // previous flip's vblank, spaced >= interval vblanks minus half a vblank
    // from the last present (wake jitter must not accumulate into the grid),
    // and the optional fps cap.
    int64_t flip_due(uint32_t interval) const {
        int64_t when = vblank_time(last_flip_vblank_);
        const int64_t spaced = last_present_ns_ +
                               static_cast<int64_t>(interval) * period_ns_ -
                               period_ns_ / 2;
        if (when < spaced) when = spaced;
        if (cap_period_ns_ > 0 && when < last_present_ns_ + cap_period_ns_)
            when = last_present_ns_ + cap_period_ns_;
        return when;
    }
    // A vblank counts once: a wait that already returned (or slept to) it
    // leaves the next wait a whole vblank to wait, even inside the window,
    // so back-to-back waits and wait loops still block (and the grid does
    // not slide forward on every call).
    bool take_grace(int64_t now) {
        if (grace_ns_ <= 0 || now <= t0_) return false;
        const int64_t since = (now - t0_) % period_ns_;
        if (since == 0 || since > grace_ns_) return false;
        const int64_t index = (now - t0_) / period_ns_;
        if (index <= taken_) return false;
        t0_ += since;
        taken_ = index;
        ++grace_hits_;
        return true;
    }
    void start(int64_t now) {
        if (!started_) {
            started_ = true;
            t0_ = now;
        }
    }

    NowFn now_;
    SleepUntilFn sleep_until_;
    int64_t period_ns_;
    int64_t cap_period_ns_;
    bool started_{};
    int64_t t0_{};
    uint64_t flips_{};
    uint64_t last_flip_vblank_{};
    int64_t last_flip_ns_{};
    int64_t last_present_ns_{};
    int64_t grace_ns_{};
    uint64_t grace_hits_{};
    int64_t taken_{-1};  // last vblank index a vsync wait returned / slept to
};

// NWIIU_VSYNC_GRACE_US: 1..8000 us, anything else = off (0).
inline int64_t parse_vsync_grace_ns(const char* text) {
    if (text == nullptr || text[0] < '1' || text[0] > '9') return 0;
    char* end = nullptr;
    const unsigned long v = std::strtoul(text, &end, 10);
    if (end == text || *end != '\0' || v > 8000) return 0;
    return static_cast<int64_t>(v) * 1000;
}

// NWIIU_SKIP_UNPACED=1 with NWIIU_GPU_SKIP_TO_SWAP=<n> (test tooling): the
// skipped region (no draws) runs unpaced so a run reaches swap n in seconds
// instead of n / 30 s; pacing and the guest-clock tie start at swap n.
// Returns true while pacing should stay off.
inline bool pace_deferred_for_skip(uint64_t swap_count, const char* skip_to_swap,
                                   const char* skip_unpaced) {
    if (skip_unpaced == nullptr || skip_unpaced[0] != '1' || skip_to_swap == nullptr) {
        return false;
    }
    char* end = nullptr;
    const unsigned long long n = std::strtoull(skip_to_swap, &end, 10);
    return end != skip_to_swap && swap_count < n;
}

// Diagnostic: number of guest reads of OSGetTime / OSGetSystemTime /
// OSGetTick (NWIIU_SWAP_PACE_STATS prints reads/s to show whether a title
// derives its time step from the guest clock).
inline std::atomic<uint64_t> g_os_time_reads{0};

// Ties the virtual guest clock (1 tick per executed instruction plus idle
// jumps) to host wall time while pacing is on, so OSGetTime advances at the
// real Espresso timebase (bus clock / 4 = 62.15 MHz):
//   * flips / vsync waits raise guest time to at least the wall target
//     (a slow guest catches up; the clock only ever moves forward);
//   * idle jumps (all threads asleep, IDLE_SKIP) never run ahead of wall:
//     the host sleeps until wall time reaches the jump target;
//   * a guest that is AHEAD of wall at a flip gets no extra virtual time, the
//     pacer's wall sleep absorbs it.
class GuestClockTie {
public:
    using NowFn = SwapPacer::NowFn;
    using SleepUntilFn = SwapPacer::SleepUntilFn;
    static constexpr double kTimebaseHz = 248625000.0 / 4.0;

    GuestClockTie(NowFn now, SleepUntilFn sleep_until,
                  double timebase_hz = kTimebaseHz)
        : now_(std::move(now)), sleep_until_(std::move(sleep_until)),
          ticks_per_ns_(timebase_hz / 1e9) {}

    bool started() const { return started_; }
    int64_t idle_sleep_ns() const { return idle_sleep_ns_; }
    void start(uint64_t guest_ticks) {
        if (!started_) {
            started_ = true;
            wall0_ = now_();
            ticks0_ = guest_ticks;
        }
    }
    // Guest ticks the wall clock says should have elapsed.
    uint64_t target_ticks() const {
        const int64_t dt = now_() - wall0_;
        return ticks0_ + (dt > 0 ? static_cast<uint64_t>(
                                       static_cast<double>(dt) * ticks_per_ns_)
                                 : 0);
    }
    // Guest ticks for a wall-clock duration at the tied timebase.
    uint64_t ticks_for_ns(int64_t ns) const {
        return ns > 0 ? static_cast<uint64_t>(static_cast<double>(ns) * ticks_per_ns_) : 0;
    }
    // Flip / vsync: new guest time >= wall target, never backwards.
    uint64_t clamp_forward(uint64_t current) const {
        if (!started_) return current;
        const uint64_t t = target_ticks();
        return t > current ? t : current;
    }
    // Idle jump to `target`: wait (host sleep) until wall reaches it, so the
    // guest clock never leads wall by an idle skip. Returns the new time.
    uint64_t idle_to(uint64_t current, uint64_t target) {
        if (target <= current) return current;
        if (started_ && target > target_ticks()) {
            const double ns =
                static_cast<double>(target - ticks0_) / ticks_per_ns_;
            const int64_t before = now_();
            sleep_until_(wall0_ + static_cast<int64_t>(ns));
            idle_sleep_ns_ += now_() - before;
        }
        return target;
    }

private:
    NowFn now_;
    SleepUntilFn sleep_until_;
    double ticks_per_ns_;
    bool started_{};
    int64_t idle_sleep_ns_{};
    int64_t wall0_{};
    uint64_t ticks0_{};
};

} // namespace nwii::runtime

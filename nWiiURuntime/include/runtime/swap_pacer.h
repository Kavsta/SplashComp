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

    // GX2SwapScanBuffers: block (sleep) until the flip vblank, return its
    // index.
    uint64_t swap(uint32_t interval) {
        const int64_t now = now_();
        start(now);
        if (interval == 0) {
            // GX2SetSwapInterval(0): flip immediately, no vblank wait.
            last_flip_ns_ = now;
            last_flip_vblank_ = vblank_at(now);
            ++flips_;
            return last_flip_vblank_;
        }
        const uint64_t gap = interval;
        // The titles call DrawDone, WaitForVsync, then SwapScanBuffers. A swap
        // issued right after the vsync wait returned belongs to THAT vblank
        // (the hardware flips it immediately and the guest does not block);
        // waiting for yet another vblank would stack two waits per frame and
        // quantize a 27 ms frame to 50 ms. Otherwise the flip is the next
        // vblank.
        const bool after_wait =
            waited_ && now >= vblank_time(waited_vblank_) &&
            now - vblank_time(waited_vblank_) < period_ns_ / 2;
        waited_ = false;
        uint64_t target = vblank_at(now) + (after_wait ? 0 : 1);
        if (flips_ != 0 && target < last_flip_vblank_ + gap) {
            target = last_flip_vblank_ + gap;
        }
        int64_t when = vblank_time(target);
        if (cap_period_ns_ > 0 && flips_ != 0 &&
            when < last_flip_ns_ + cap_period_ns_) {
            when = last_flip_ns_ + cap_period_ns_;
        }
        if (when > now) {
            sleep_until_(when);
        }
        last_flip_vblank_ = target;
        last_flip_ns_ = when > now ? when : now;
        ++flips_;
        return target;
    }

    // GX2WaitForVsync: sleep to the next vblank, return its index.
    uint64_t wait_vsync() {
        const int64_t now = now_();
        start(now);
        const uint64_t target = vblank_at(now) + 1;
        sleep_until_(vblank_time(target));
        waited_ = true;
        waited_vblank_ = target;
        return target;
    }

    uint64_t flips() const { return flips_; }
    uint64_t last_flip_vblank() const { return last_flip_vblank_; }
    int64_t period_ns() const { return period_ns_; }

private:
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
    bool waited_{};
    uint64_t waited_vblank_{};
    int64_t t0_{};
    uint64_t flips_{};
    uint64_t last_flip_vblank_{};
    int64_t last_flip_ns_{};
};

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

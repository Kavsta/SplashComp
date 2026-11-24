#pragma once

// Shader-compile progress state (no SDL, no GPU: unit tested in
// tests/shader_cache_test.cpp). Design ported from the nativeps5 Kyty
// compileProgress.h / progressOverlay.h:
//  - relaxed atomic counters fed by the prewarm workers (replay work) and by
//    live compiles (a compile on the render thread that is not replay work);
//  - a pure state machine (`Overlay`) that, given the counters and a clock,
//    decides between Hidden / Card (full screen, prewarm in progress) and
//    Badge (small panel: a live compile stalled a frame by more than
//    kStallMs; shown at least kBadgeHoldMs after the stall).
// The drawing lives in compile_card.h (SDL_Renderer), this file only decides.
//
//   NWIIU_PROGRESS_CARD=0   turns the card/badge off (default on, always on
//                           when something compiles)

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace nwii::runtime::progress {

inline constexpr uint64_t kStallMs = 16;        // a live compile longer than this stalls a frame
inline constexpr uint64_t kBadgeHoldMs = 1200;  // minimum time the badge stays after a stall
inline constexpr uint64_t kCardHoldMs = 250;    // card lingers after the work ends
inline constexpr uint64_t kSpinnerMs = 900;     // one spinner revolution

struct Counters {
    // Prewarm (replay of the journal): done counts finished entries (built,
    // skipped or failed alike, so the card always completes).
    std::atomic<uint64_t> replay_total{0}, replay_done{0};
    // Live compiles (render thread, not replay work).
    std::atomic<int32_t> live{0};
    std::atomic<uint64_t> live_started{0}, live_finished{0};
    // Live compiles that exceeded kStallMs, and their summed milliseconds.
    std::atomic<uint64_t> stalls{0}, stall_ms{0};
    // Monotonic ms stamp of the end of the most recent stalling compile
    // (0 = none yet).
    std::atomic<uint64_t> last_stall_end_ms{0};
};

inline Counters& counters() {
    static Counters instance;
    return instance;
}

inline uint64_t now_ms() {
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch())
            .count());
}

// True on the prewarm worker threads: their compiles are not "live".
inline thread_local bool t_replay_thread = false;

inline bool card_enabled() {
    static const bool enabled = [] {
        const char* v = std::getenv("NWIIU_PROGRESS_CARD");
        return v == nullptr || v[0] != '0';
    }();
    return enabled;
}

// RAII: a compile in flight on a non-replay thread. If it takes longer than
// kStallMs it counts as a stall (stutter) and arms the badge.
class LiveScope {
public:
    explicit LiveScope(Counters& c = counters())
        : c_(c), counted_(!t_replay_thread), start_(now_ms()) {
        if (counted_) {
            c_.live_started.fetch_add(1, std::memory_order_relaxed);
            c_.live.fetch_add(1, std::memory_order_relaxed);
        }
    }
    ~LiveScope() {
        if (!counted_) {
            return;
        }
        const uint64_t end = now_ms();
        const uint64_t took = end - start_;
        if (took > kStallMs) {
            c_.stalls.fetch_add(1, std::memory_order_relaxed);
            c_.stall_ms.fetch_add(took, std::memory_order_relaxed);
            c_.last_stall_end_ms.store(end, std::memory_order_relaxed);
        }
        c_.live.fetch_sub(1, std::memory_order_relaxed);
        c_.live_finished.fetch_add(1, std::memory_order_relaxed);
    }
    LiveScope(const LiveScope&) = delete;
    LiveScope& operator=(const LiveScope&) = delete;

    uint64_t elapsed_ms() const { return now_ms() - start_; }

private:
    Counters& c_;
    bool counted_;
    uint64_t start_;
};

struct Snapshot {
    uint64_t replay_done = 0, replay_total = 0;
    int32_t live = 0;
    uint64_t stalls = 0, stall_ms = 0, last_stall_end_ms = 0;
};

inline Snapshot read(const Counters& c = counters()) {
    Snapshot s;
    s.replay_total = c.replay_total.load(std::memory_order_relaxed);
    s.replay_done =
        std::min(c.replay_done.load(std::memory_order_relaxed), s.replay_total);
    s.live = c.live.load(std::memory_order_relaxed);
    s.stalls = c.stalls.load(std::memory_order_relaxed);
    s.stall_ms = c.stall_ms.load(std::memory_order_relaxed);
    s.last_stall_end_ms = c.last_stall_end_ms.load(std::memory_order_relaxed);
    return s;
}

enum class Mode : uint8_t { Hidden, Card, Badge };

inline const char* mode_name(Mode m) {
    return m == Mode::Card ? "card" : m == Mode::Badge ? "badge" : "hidden";
}

// What the overlay shows. `fraction` is count based (no ETA): done / total.
struct View {
    Mode mode = Mode::Hidden;
    float fraction = 0.0f;
    uint64_t done = 0, total = 0;
    int32_t live = 0;
    uint64_t stalls = 0;
};

// Pure decision: Card while the prewarm replay has work left (or finished
// within kCardHoldMs), else Badge while a live compile is in flight past the
// stall threshold or within kBadgeHoldMs after the last stalling compile.
// `live_since_ms` is the start of the oldest in-flight live compile when
// known (0 = unknown, the badge then waits for the stall to end).
class Overlay {
public:
    View step(const Snapshot& s, uint64_t now) {
        View v;
        v.done = s.replay_done;
        v.total = s.replay_total;
        v.live = s.live;
        v.stalls = s.stalls;
        const bool replaying = s.replay_total != 0 && s.replay_done < s.replay_total;
        if (replaying) {
            card_until_ = now + kCardHoldMs;
        }
        if (replaying || now < card_until_) {
            v.mode = Mode::Card;
            v.fraction = s.replay_total == 0
                             ? 0.0f
                             : static_cast<float>(s.replay_done) /
                                   static_cast<float>(s.replay_total);
            return v;
        }
        if (s.last_stall_end_ms != 0 && s.last_stall_end_ms != seen_stall_end_) {
            seen_stall_end_ = s.last_stall_end_ms;
            badge_until_ = std::max(badge_until_, now + kBadgeHoldMs);
        }
        if (s.live > 0 || now < badge_until_) {
            v.mode = Mode::Badge;
        }
        return v;
    }

private:
    uint64_t card_until_ = 0, badge_until_ = 0, seen_stall_end_ = 0;
};

// "compiling shaders 312/510", "compiling shader (live) 3", "" when idle.
inline std::string format_status(const View& v) {
    if (v.mode == Mode::Card) {
        return "compiling shaders " + std::to_string(v.done) + "/" +
               std::to_string(v.total);
    }
    if (v.mode == Mode::Badge) {
        return "compiling shader (live) " + std::to_string(v.stalls);
    }
    return {};
}

}  // namespace nwii::runtime::progress

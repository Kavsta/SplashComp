#pragma once

// pmspike (2026-11-30) NWIIU_FRAME_COST=1: per-frame wall time spent in a few
// expensive categories, printed with each FRAME-SPIKE line (needs
// NWIIU_FRAME_TIMES=1). Scopes nest (texture/pipeline time is also inside
// draw); each category is the sum of its own scopes. Diagnostic only.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace nwii::runtime::framecost {

enum Cat : uint32_t { Draw, Texture, TexDecode, Pipeline, Translate, FsRead, Core0, Core1, Core2, XlateMiss, kCount };
inline constexpr std::array<const char*, kCount> kNames{
    "draw", "tex", "texdec", "pipe", "xlate", "fsread", "c0", "c1", "c2", "xmiss"};

struct Totals {
    std::array<std::atomic<uint64_t>, kCount> ns{};
    std::array<std::atomic<uint32_t>, kCount> n{};
    // Guest-thread slice time this frame (cooperative scheduler: one host
    // thread, so no locking). Small open table; overflow goes to slot 0.
    static constexpr size_t kThreads = 16;
    std::array<uint32_t, kThreads> thread{};
    std::array<uint64_t, kThreads> thread_ns{};
};
inline Totals& totals() {
    static Totals t;
    return t;
}
inline bool on() {
    static const bool v = [] {
        const char* e = std::getenv("NWIIU_FRAME_COST");
        return e != nullptr && e[0] != '\0' && e[0] != '0';
    }();
    return v;
}
inline uint64_t now_ns() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
inline void add(Cat c, uint64_t ns) {
    totals().ns[c].fetch_add(ns, std::memory_order_relaxed);
    totals().n[c].fetch_add(1, std::memory_order_relaxed);
}
// Core slice (c0..c2) plus per-guest-thread time; core >= 3 is ignored.
inline void add_slice(uint32_t core, uint32_t thread, uint64_t ns) {
    if (core < 3) add(static_cast<Cat>(Core0 + core), ns);
    auto& t = totals();
    size_t i = 0;
    for (; i < Totals::kThreads; ++i) {
        if (t.thread[i] == thread || t.thread[i] == 0) break;
    }
    if (i == Totals::kThreads) i = 0;
    t.thread[i] = thread;
    t.thread_ns[i] += ns;
}
struct Scope {
    Cat cat;
    uint64_t t0;
    explicit Scope(Cat c) : cat(c), t0(on() ? now_ns() : 0) {}
    ~Scope() {
        if (t0 != 0) add(cat, now_ns() - t0);
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};
// NWIIU_TEX_FAST_DECODE_VERIFY helper: differing bytes (a size mismatch
// counts every byte of the longer buffer past the shorter one).
inline uint64_t count_byte_diffs(const uint8_t* a, size_t na, const uint8_t* b, size_t nb) {
    const size_t n = na < nb ? na : nb;
    uint64_t d = (na > nb ? na - nb : nb - na);
    for (size_t i = 0; i < n; ++i) d += a[i] != b[i];
    return d;
}
// "draw=12.3ms/1500 tex=4.0ms/3 ..." for the frame so far; resets the totals.
inline std::string take_and_reset() {
    std::string out;
    char buf[64];
    for (uint32_t c = 0; c < kCount; ++c) {
        const uint64_t ns = totals().ns[c].exchange(0);
        const uint32_t n = totals().n[c].exchange(0);
        std::snprintf(buf, sizeof(buf), "%s%s=%.1fms/%u", c ? " " : "", kNames[c],
                      static_cast<double>(ns) / 1e6, n);
        out += buf;
    }
    // Top 3 guest threads by slice time this frame: " top=ADDR:ms,...".
    auto& t = totals();
    std::array<size_t, Totals::kThreads> order{};
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(),
              [&](size_t a, size_t b) { return t.thread_ns[a] > t.thread_ns[b]; });
    bool first = true;
    for (size_t k = 0; k < 3; ++k) {
        const size_t i = order[k];
        if (t.thread_ns[i] == 0) break;
        std::snprintf(buf, sizeof(buf), "%s%08X:%.1f", first ? " top=" : ",", t.thread[i],
                      static_cast<double>(t.thread_ns[i]) / 1e6);
        out += buf;
        first = false;
    }
    t.thread.fill(0);
    t.thread_ns.fill(0);
    return out;
}

}  // namespace nwii::runtime::framecost

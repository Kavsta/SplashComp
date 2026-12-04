#pragma once

// pmspike (2026-11-30) NWIIU_FRAME_COST=1: per-frame wall time spent in a few
// expensive categories, printed with each FRAME-SPIKE line (needs
// NWIIU_FRAME_TIMES=1). Scopes nest (texture/pipeline time is also inside
// draw); each category is the sum of its own scopes. Diagnostic only.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace nwii::runtime::framecost {

// xdisk (cspar 12-04): the part of xmiss spent in the shader cache / translator
// (disk load or a real translation); xmiss - xdisk = in-memory memo work.
enum Cat : uint32_t { Draw, Texture, TexDecode, Pipeline, Translate, FsRead, Core0, Core1, Core2, XlateMiss, XlateDisk, kCount };
inline constexpr std::array<const char*, kCount> kNames{
    "draw", "tex", "texdec", "pipe", "xlate", "fsread", "c0", "c1", "c2", "xmiss", "xdisk"};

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
// NWIIU_FRAME_TIMES mode: 0 off; 1 = FRAME-SPIKE lines (>50 ms) + FRAMETIMES
// summary; 2 = also one "FT swap=<n> ms=<x>" line per frame, so a route window
// (swap range) can be scored offline as p50/p95/p99 frame time. Logging only.
inline int frame_times_mode(const char* v) {
    if (v == nullptr) return 0;
    if (v[0] == '2' && v[1] == '\0') return 2;
    return v[0] == '1' ? 1 : 0;
}
inline uint64_t now_ns() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
// Monotonic draw-bucket total (never reset): the per-frame totals are reset at
// the swap, which can happen inside an import handler (gx2lean HLE census).
inline std::atomic<uint64_t>& draw_ns_monotonic() {
    static std::atomic<uint64_t> v{0};
    return v;
}
inline void add(Cat c, uint64_t ns) {
    if (c == Draw) draw_ns_monotonic().fetch_add(ns, std::memory_order_relaxed);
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
// NWIIU_IMPORT_CENSUS=<lo>-<hi> (hex guest addresses, inclusive): counts the
// import calls whose return address (lr) lies in [lo, hi], per call site, and
// appends " census=LR:n,..." to the frame's cost line. A cheap way to see how
// often a guest loop goes round (its lock / unlock / sleep calls) without a
// regenerated export. Diagnostic only; up to kSites call sites per run.
struct Census {
    static constexpr size_t kSites = 32;
    uint32_t lo = 0, hi = 0;
    std::array<std::atomic<uint32_t>, kSites> lr{};
    std::array<std::atomic<uint32_t>, kSites> n{};
};
// Parses "lo-hi"; false for anything else (census stays off).
inline bool parse_census_range(const char* text, uint32_t& lo, uint32_t& hi) {
    if (text == nullptr || text[0] == '\0') return false;
    char* end = nullptr;
    const unsigned long a = std::strtoul(text, &end, 16);
    if (end == text || *end != '-') return false;
    const char* rest = end + 1;
    const unsigned long b = std::strtoul(rest, &end, 16);
    if (end == rest || *end != '\0' || b < a || b > 0xFFFFFFFFul) return false;
    lo = static_cast<uint32_t>(a);
    hi = static_cast<uint32_t>(b);
    return true;
}
inline Census& census() {
    static Census c;
    static const bool parsed = [] {
        if (!parse_census_range(std::getenv("NWIIU_IMPORT_CENSUS"), c.lo, c.hi)) {
            c.lo = 1;
            c.hi = 0;  // empty range: off
        }
        return true;
    }();
    static_cast<void>(parsed);
    return c;
}
// Tests: replace the range read from the environment (clears the sites).
inline void set_census_range(uint32_t lo, uint32_t hi) {
    Census& c = census();
    c.lo = lo;
    c.hi = hi;
    for (size_t i = 0; i < Census::kSites; ++i) {
        c.lr[i] = 0;
        c.n[i] = 0;
    }
}
inline void census_hit(uint32_t lr) {
    Census& c = census();
    if (lr < c.lo || lr > c.hi) return;
    for (size_t i = 0; i < Census::kSites; ++i) {
        uint32_t seen = c.lr[i].load(std::memory_order_relaxed);
        if (seen == 0 && c.lr[i].compare_exchange_strong(seen, lr)) seen = lr;
        if (seen == lr) {
            c.n[i].fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
}
// " census=LR:n,..." in call-site order of first sight (sites with n = 0 this
// frame are skipped); the counts reset, the sites stay.
inline std::string take_census() {
    Census& c = census();
    std::string out;
    char buf[32];
    for (size_t i = 0; i < Census::kSites; ++i) {
        const uint32_t lr = c.lr[i].load(std::memory_order_relaxed);
        if (lr == 0) break;
        const uint32_t n = c.n[i].exchange(0);
        if (n == 0) continue;
        std::snprintf(buf, sizeof(buf), "%s%08X:%u", out.empty() ? " census=" : ",", lr, n);
        out += buf;
    }
    return out;
}

// NWIIU_PC_SAMPLE=<us>: sample owned snapshots published by the executor.
// Never dereference a live CPU from another host thread. A snapshot identifies
// the import/interpreter step or generated dispatcher entry currently running;
// chained blocks within that dispatcher are not individually sampled.
class PcSampler {
public:
    struct Target { uint32_t pc, lr, thread; };
    std::mutex mutex;
    std::map<std::pair<uint32_t, uint32_t>, std::pair<uint32_t, uint32_t>> hist;
    PcSampler() = default;
    PcSampler(const PcSampler&) = delete;
    PcSampler& operator=(const PcSampler&) = delete;
    ~PcSampler() {
        {
            std::lock_guard lock(mutex);
            stopping_ = true;
        }
        wake_.notify_all();
        if (worker_.joinable()) worker_.join();
    }
    void start(uint32_t us) {
        std::lock_guard lock(mutex);
        if (worker_.joinable() || us == 0) return;
        worker_ = std::thread([this, us] {
            std::unique_lock lock(mutex);
            while (!wake_.wait_for(lock, std::chrono::microseconds(us),
                                    [this] { return stopping_; })) {
                sample_locked();
            }
        });
    }
    void publish(uint32_t pc, uint32_t lr, uint32_t thread) {
        std::lock_guard lock(mutex);
        targets_[std::this_thread::get_id()] = {pc, lr, thread};
    }
    void clear() {
        std::lock_guard lock(mutex);
        targets_.erase(std::this_thread::get_id());
    }
    void sample_once() {
        std::lock_guard lock(mutex);
        sample_locked();
    }
    size_t target_count() {
        std::lock_guard lock(mutex);
        return targets_.size();
    }
private:
    void sample_locked() {
        for (const auto& [host, t] : targets_) {
            static_cast<void>(host);
            auto& slot = hist[{t.thread, t.pc}];
            ++slot.first;
            slot.second = t.lr;
        }
    }
    std::map<std::thread::id, Target> targets_;
    std::condition_variable wake_;
    std::thread worker_;
    bool stopping_{};
};
inline PcSampler& pc_sampler() {
    static PcSampler s;
    return s;
}
inline uint32_t pc_sample_us() {
    static const uint32_t v = [] {
        const char* e = std::getenv("NWIIU_PC_SAMPLE");
        return e == nullptr ? 0u : static_cast<uint32_t>(std::strtoul(e, nullptr, 10));
    }();
    return v;
}
inline void pc_sample_once() { pc_sampler().sample_once(); }
inline void pc_sample_target(uint32_t pc, uint32_t lr, uint32_t thread) {
    const uint32_t us = pc_sample_us();
    if (us == 0) return;
    auto& sampler = pc_sampler();
    sampler.start(us);
    sampler.publish(pc, lr, thread);
}
// A scope clears this host thread's target on every return or exception before
// the CPU can be destroyed. Sampling only owned values makes clear race-free.
struct PcSampleScope {
    bool enabled = pc_sample_us() != 0;
    ~PcSampleScope() { if (enabled) pc_sampler().clear(); }
};
// NWIIU_PC_SAMPLE_TOP=<n> (1..512, default 8): rows on each pcs= list.
inline size_t pc_sample_top() {
    static const size_t v = [] {
        const char* e = std::getenv("NWIIU_PC_SAMPLE_TOP");
        const unsigned long n = e == nullptr ? 8ul : std::strtoul(e, nullptr, 10);
        return static_cast<size_t>(n < 1 ? 8ul : (n > 512 ? 512ul : n));
    }();
    return v;
}
inline std::string take_pc_samples(size_t top = pc_sample_top()) {
    PcSampler& s = pc_sampler();
    std::vector<std::pair<std::pair<uint32_t, uint32_t>, std::pair<uint32_t, uint32_t>>> rows;
    {
        std::lock_guard lock(s.mutex);
        if (s.hist.empty()) return {};
        rows.assign(s.hist.begin(), s.hist.end());
        s.hist.clear();
    }
    std::stable_sort(rows.begin(), rows.end(),
                     [](const auto& a, const auto& b) { return a.second.first > b.second.first; });
    std::string out;
    char buf[48];
    for (size_t i = 0; i < rows.size() && i < top; ++i) {
        std::snprintf(buf, sizeof(buf), "%s%08X:%08X<%08X:%u", i == 0 ? " pcs=" : ",",
                      rows[i].first.first, rows[i].first.second, rows[i].second.second,
                      rows[i].second.first);
        out += buf;
    }
    return out;
}

// cshotspot NWIIU_GUEST_CENSUS=1 (diagnostic, with NWIIU_FRAME_COST=2): per
// guest thread, counts of what Executor::run_slice did: guest instructions,
// native dispatches (run_slice -> generated dispatcher entries), native
// fallbacks, HLE import calls, interpreter steps and slices. Printed as
// " gc=THREAD:ins/disp/fb/hle/interp/slices/gx2ms/hlems,..." (per frame) at the
// end of each FRAME-COST-WIN line; gx2ms / hlems = wall ms inside gx2 / other
// import handlers (two clock reads per import call while on, so thread slice
// time minus both = generated code + dispatch + interpreter). Flushed once per
// slice; off costs one cached bool.
struct GuestCounts {
    uint64_t ins = 0, disp = 0, fallback = 0, hle = 0, interp = 0, slices = 0;
    uint64_t gx2_ns = 0, hle_other_ns = 0;  // wall time inside gx2 / other import handlers
    void add(const GuestCounts& o) {
        ins += o.ins; disp += o.disp; fallback += o.fallback;
        hle += o.hle; interp += o.interp; slices += o.slices;
        gx2_ns += o.gx2_ns; hle_other_ns += o.hle_other_ns;
    }
};
inline bool guest_census_on() {
    static const bool v = [] {
        const char* e = std::getenv("NWIIU_GUEST_CENSUS");
        return e != nullptr && e[0] == '1' && e[1] == '\0';
    }();
    return v;
}
struct GuestCensus {
    std::mutex m;
    std::map<uint32_t, GuestCounts> threads;
    void add(uint32_t thread, const GuestCounts& c) {
        std::lock_guard<std::mutex> lock(m);
        threads[thread].add(c);
    }
    // Per-frame averages, threads sorted by instructions (at most 6); resets.
    std::string take(uint32_t frames) {
        std::vector<std::pair<uint32_t, GuestCounts>> v;
        {
            std::lock_guard<std::mutex> lock(m);
            v.assign(threads.begin(), threads.end());
            threads.clear();
        }
        std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) {
            return a.second.ins != b.second.ins ? a.second.ins > b.second.ins : a.first < b.first;
        });
        const uint64_t f = frames != 0 ? frames : 1;
        std::string out;
        char buf[160];
        for (size_t i = 0; i < v.size() && i < 6; ++i) {
            const GuestCounts& c = v[i].second;
            std::snprintf(buf, sizeof(buf), "%s%08X:%llu/%llu/%llu/%llu/%llu/%llu/%.2f/%.2f", i == 0 ? " gc=" : ",",
                          v[i].first, static_cast<unsigned long long>(c.ins / f),
                          static_cast<unsigned long long>(c.disp / f),
                          static_cast<unsigned long long>(c.fallback / f),
                          static_cast<unsigned long long>(c.hle / f),
                          static_cast<unsigned long long>(c.interp / f),
                          static_cast<unsigned long long>(c.slices / f),
                          static_cast<double>(c.gx2_ns) / 1e6 / static_cast<double>(f),
                          static_cast<double>(c.hle_other_ns) / 1e6 / static_cast<double>(f));
            out += buf;
        }
        return out;
    }
};
inline GuestCensus& guest_census() {
    static GuestCensus c;
    return c;
}

// gx2lean NWIIU_HLE_CENSUS=1 (diagnostic, default off): wall time per import
// handler (keyed by guest thread + import address) and the FRAME_COST draw
// bucket time that accrued inside it, so "wall - draw" is the handler's
// non-draw cost (state, display-list record / replay, scan copy). Two clock
// reads and two atomic loads per import call while on. Appended as
// " hc=NAME@THR:calls/wall/draw,..." (ms) to each FRAME-SPIKE line (that
// frame, top 8 by non-draw) and as " hcw=..." (ms per frame, top 16) to each
// FRAME-COST-WIN line, plus " hcsum=wall/draw" over all imports.
inline bool hle_census_on() {
    static const bool v = [] {
        const char* e = std::getenv("NWIIU_HLE_CENSUS");
        return e != nullptr && e[0] == '1' && e[1] == '\0';
    }();
    return v;
}
struct HleCensus {
    struct Entry {
        const char* name = "";
        uint64_t calls = 0, wall_ns = 0, draw_ns = 0;
    };
    // Cooperative scheduler: one host thread calls add(); the mutex covers
    // HOST_THREADS != 0 (several guest host threads).
    std::mutex m;
    std::map<uint64_t, Entry> frame, window;
    static uint64_t key(uint32_t thread, uint32_t pc) {
        return (static_cast<uint64_t>(thread) << 32) | pc;
    }
    void add(uint32_t thread, uint32_t pc, const char* name, uint64_t wall_ns,
             uint64_t draw_ns) {
        std::lock_guard<std::mutex> lock(m);
        for (auto* t : {&frame, &window}) {
            Entry& e = (*t)[key(thread, pc)];
            e.name = name;
            ++e.calls;
            e.wall_ns += wall_ns;
            e.draw_ns += draw_ns;
        }
    }
    // Top `top` entries by non-draw time (wall - draw), values divided by
    // `frames`; resets the table. Format " TAG=NAME@THR:calls/wall/draw,...
    // TAGsum=wall/draw" with THR the low 16 bits of the guest thread.
    static std::string format(std::map<uint64_t, Entry>& t, const char* tag,
                              size_t top, uint32_t frames) {
        std::vector<std::pair<uint64_t, Entry>> v(t.begin(), t.end());
        t.clear();
        const auto nondraw = [](const Entry& e) {
            return e.wall_ns > e.draw_ns ? e.wall_ns - e.draw_ns : 0;
        };
        std::sort(v.begin(), v.end(), [&](const auto& a, const auto& b) {
            return nondraw(a.second) != nondraw(b.second)
                       ? nondraw(a.second) > nondraw(b.second)
                       : a.first < b.first;
        });
        const double f = frames != 0 ? static_cast<double>(frames) : 1.0;
        std::string out;
        char buf[192];
        uint64_t wall = 0, draw = 0;
        for (const auto& [k, e] : v) {
            wall += e.wall_ns;
            draw += e.draw_ns;
        }
        for (size_t i = 0; i < v.size() && i < top; ++i) {
            const Entry& e = v[i].second;
            const unsigned thr = static_cast<unsigned>((v[i].first >> 32) & 0xFFFF);
            const double calls = static_cast<double>(e.calls) / f;
            const double wall_ms = static_cast<double>(e.wall_ns) / 1e6 / f;
            const double draw_ms = static_cast<double>(e.draw_ns) / 1e6 / f;
            if (i == 0)
                std::snprintf(buf, sizeof(buf), " %s=%s@%04X:%.1f/%.3f/%.3f", tag, e.name, thr,
                              calls, wall_ms, draw_ms);
            else
                std::snprintf(buf, sizeof(buf), ",%s@%04X:%.1f/%.3f/%.3f", e.name, thr, calls,
                              wall_ms, draw_ms);
            out += buf;
        }
        std::snprintf(buf, sizeof(buf), " %ssum=%.3f/%.3f", tag,
                      static_cast<double>(wall) / 1e6 / f,
                      static_cast<double>(draw) / 1e6 / f);
        out += buf;
        return out;
    }
    std::string take_frame() {
        std::lock_guard<std::mutex> lock(m);
        return format(frame, "hc", 8, 1);
    }
    std::string take_window(uint32_t frames) {
        std::lock_guard<std::mutex> lock(m);
        return format(window, "hcw", 16, frames);
    }
};
inline HleCensus& hle_census() {
    static HleCensus c;
    return c;
}
// Draw-bucket time so far (for "draw inside this handler" deltas).
inline uint64_t draw_ns_now() {
    return draw_ns_monotonic().load(std::memory_order_relaxed);
}

// "draw=12.3ms/1500 tex=4.0ms/3 ..." for the frame so far; resets the totals.
// cscemu NWIIU_FRAME_COST=2 (diagnostic): also average every bucket and
// every guest thread's slice time over windows of 30 frames, one
// "FRAME-COST-WIN swap=<n> frames=30 draw=<ms/f> ... thr=ADDR:<ms/f>,..."
// line per window (steady-state per-thread census; spikes still print).
inline bool window_on() {
    static const bool v = [] {
        const char* e = std::getenv("NWIIU_FRAME_COST");
        return e != nullptr && e[0] == '2' && e[1] == '\0';
    }();
    return v;
}
struct WindowAgg {
    static constexpr uint32_t kFrames = 30;
    uint32_t frames = 0;
    std::array<uint64_t, kCount> ns{};
    std::map<uint32_t, uint64_t> thread_ns;
    void add_frame(const std::array<uint64_t, kCount>& cat_ns,
                   const std::array<uint32_t, Totals::kThreads>& thread,
                   const std::array<uint64_t, Totals::kThreads>& tns) {
        ++frames;
        for (uint32_t c = 0; c < kCount; ++c) ns[c] += cat_ns[c];
        for (size_t i = 0; i < thread.size(); ++i)
            if (tns[i] != 0) thread_ns[thread[i]] += tns[i];
    }
    bool full() const { return frames >= kFrames; }
    // ms per frame; threads sorted by time, at most 12
    std::string report(uint32_t swap) const {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "FRAME-COST-WIN swap=%u frames=%u", swap, frames);
        std::string out = buf;
        const double f = frames != 0 ? static_cast<double>(frames) : 1.0;
        for (uint32_t c = 0; c < kCount; ++c) {
            std::snprintf(buf, sizeof(buf), " %s=%.2f", kNames[c], static_cast<double>(ns[c]) / 1e6 / f);
            out += buf;
        }
        std::vector<std::pair<uint64_t, uint32_t>> v;
        for (const auto& [t, n] : thread_ns) v.emplace_back(n, t);
        std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        for (size_t i = 0; i < v.size() && i < 12; ++i) {
            std::snprintf(buf, sizeof(buf), "%s%08X:%.2f", i == 0 ? " thr=" : ",", v[i].second,
                          static_cast<double>(v[i].first) / 1e6 / f);
            out += buf;
        }
        if (guest_census_on()) out += guest_census().take(frames);
        if (hle_census_on()) out += hle_census().take_window(frames);
        return out;
    }
    void clear() { *this = WindowAgg{}; }
};
inline WindowAgg& window() {
    static WindowAgg w;
    return w;
}

inline std::string take_and_reset() {
    std::string out;
    char buf[64];
    std::array<uint64_t, kCount> frame_ns{};
    for (uint32_t c = 0; c < kCount; ++c) {
        const uint64_t ns = totals().ns[c].exchange(0);
        frame_ns[c] = ns;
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
    if (window_on()) window().add_frame(frame_ns, t.thread, t.thread_ns);
    t.thread.fill(0);
    t.thread_ns.fill(0);
    out += take_census();
    if (hle_census_on()) out += hle_census().take_frame();
    out += take_pc_samples();
    return out;
}

}  // namespace nwii::runtime::framecost

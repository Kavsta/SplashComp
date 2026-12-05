#pragma once

// cscombo3 NWIIU_GPU_TIME (diagnostic, default off): GPU execution time per
// frame, to tell whether a frame is bounded by the CPU threads or by the GPU.
//
// Every Metal command buffer committed by the process (SDL_GPU, MetalFX, any
// other) gets a completed handler that records GPUStartTime / GPUEndTime
// (gpu_time_metal.cpp; one swizzle of -[MTLCommandBuffer commit], installed
// only when the env is set). Each buffer is tagged with the frame it belongs
// to: the swap that follows its commit, the same numbering as the FT lines
// (FT swap=N is the present-to-present time ending at swap N).
// Completions arrive late on a Metal thread, so a frame is reported kLag swaps
// after it ended; a completion for an already reported frame counts as late.
//
//   NWIIU_GPU_TIME=1  one "GPU-TIME-WIN" line per 30 reported frames:
//                     gpu_ms = sum of command-buffer GPU time per frame (mean,
//                     p95), busy_ms = union of the intervals (overlapping
//                     buffers counted once; mean, p95), cbs per frame, late.
//   NWIIU_GPU_TIME=2  also one "GT swap=<n> gpu_ms= busy_ms= cbs=" line per
//                     frame, so a scorer can use the FRAME-COST-WIN windows.
//
// The aggregation below is pure (no Metal) and unit-tested (gpu_time_test).

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "runtime/gpu_enc.h"

namespace nwii::runtime::gputime {

inline int parse_mode(const char* e) {
    if (e == nullptr || e[1] != '\0') return 0;
    return e[0] == '1' ? 1 : e[0] == '2' ? 2 : 0;
}
inline int mode() {
    static const int v = parse_mode(std::getenv("NWIIU_GPU_TIME"));
    return v;
}

// Union length of [start, end) intervals in seconds, returned in ms.
inline double union_ms(std::vector<std::pair<double, double>> iv) {
    std::sort(iv.begin(), iv.end());
    double total = 0.0;
    bool open = false;
    double cs = 0.0, ce = 0.0;
    for (const auto& [s, e] : iv) {
        if (!(e > s)) continue;
        if (!open) {
            cs = s;
            ce = e;
            open = true;
        } else if (s <= ce) {
            ce = std::max(ce, e);
        } else {
            total += ce - cs;
            cs = s;
            ce = e;
        }
    }
    if (open) total += ce - cs;
    return total * 1e3;
}

struct FrameGpu {
    uint32_t frame{};
    uint32_t cbs{};
    double sum_ms{};
    double busy_ms{};
};

class Agg {
public:
    // Any thread (Metal completion handlers).
    void add(uint32_t frame, double start_s, double end_s) {
        std::lock_guard<std::mutex> lock(m_);
        if (started_ && frame < next_) {
            ++late_;
            return;
        }
        pending_[frame].emplace_back(start_s, end_s);
    }
    // Reports every frame < limit not reported yet, in order; frames without
    // a command buffer report 0 (once reporting has started).
    std::vector<FrameGpu> drain_before(uint32_t limit) {
        std::lock_guard<std::mutex> lock(m_);
        std::vector<FrameGpu> out;
        if (!started_) {
            if (pending_.empty() || pending_.begin()->first >= limit) return out;
            next_ = pending_.begin()->first;
            started_ = true;
        }
        for (; next_ < limit; ++next_) {
            FrameGpu f;
            f.frame = next_;
            auto it = pending_.find(next_);
            if (it != pending_.end()) {
                f.cbs = static_cast<uint32_t>(it->second.size());
                double sum = 0.0;
                for (const auto& [s, e] : it->second)
                    if (e > s) sum += e - s;
                f.sum_ms = sum * 1e3;
                f.busy_ms = union_ms(std::move(it->second));
                pending_.erase(it);
            }
            out.push_back(f);
        }
        // tags older than the reported range (cannot normally happen)
        while (!pending_.empty() && pending_.begin()->first < next_) {
            late_ += pending_.begin()->second.size();
            pending_.erase(pending_.begin());
        }
        return out;
    }
    uint64_t late() const {
        std::lock_guard<std::mutex> lock(m_);
        return late_;
    }

private:
    mutable std::mutex m_;
    std::map<uint32_t, std::vector<std::pair<double, double>>> pending_;
    bool started_{};
    uint32_t next_{};
    uint64_t late_{};
};

// nearest-rank percentile, p in (0, 1]
inline double percentile(std::vector<double> v, double p) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    size_t rank = static_cast<size_t>(p * static_cast<double>(v.size()) + 0.999999);
    rank = std::clamp<size_t>(rank, 1, v.size());
    return v[rank - 1];
}

struct Window {
    static constexpr size_t kFrames = 30;
    std::vector<FrameGpu> frames;
    bool full() const { return frames.size() >= kFrames; }
    std::string report(uint64_t late) const {
        std::vector<double> sum, busy;
        double cbs = 0.0;
        for (const auto& f : frames) {
            sum.push_back(f.sum_ms);
            busy.push_back(f.busy_ms);
            cbs += f.cbs;
        }
        const double n = frames.empty() ? 1.0 : static_cast<double>(frames.size());
        double sm = 0.0, bm = 0.0;
        for (double x : sum) sm += x;
        for (double x : busy) bm += x;
        char buf[256];
        std::snprintf(buf, sizeof buf,
                      "GPU-TIME-WIN swap=%u frames=%zu gpu_ms=%.2f gpu_p95=%.2f busy_ms=%.2f "
                      "busy_p95=%.2f cbs=%.1f late=%llu",
                      frames.empty() ? 0u : frames.back().frame, frames.size(), sm / n,
                      percentile(sum, 0.95), bm / n, percentile(busy, 0.95), cbs / n,
                      static_cast<unsigned long long>(late));
        return buf;
    }
};

inline std::string gt_line(const FrameGpu& f) {
    char buf[96];
    std::snprintf(buf, sizeof buf, "GT swap=%u gpu_ms=%.3f busy_ms=%.3f cbs=%u", f.frame,
                  f.sum_ms, f.busy_ms, f.cbs);
    return buf;
}

inline Agg& agg() {
    static Agg a;
    return a;
}
// Frame tag for buffers committed now (set at each swap).
inline std::atomic<uint32_t>& commit_frame() {
    static std::atomic<uint32_t> f{0};
    return f;
}

constexpr uint32_t kLag = 6;

// Swap tick on the thread that presents (fps_tick): later commits belong to
// frame swap + 1; frames up to swap - kLag are reported.
inline void on_swap(uint32_t swap, int md) {
    commit_frame().store(swap + 1, std::memory_order_relaxed);
    if (swap <= kLag) return;
    static Window win;
    for (const auto& f : agg().drain_before(swap - kLag + 1)) {
        if (md == 2) std::fprintf(stderr, "%s\n", gt_line(f).c_str());
        if (gpuenc::on()) gpuenc::on_frame(f.frame);  // csgpu NWIIU_GPU_ENC
        win.frames.push_back(f);
        if (win.full()) {
            std::fprintf(stderr, "%s\n", win.report(agg().late()).c_str());
            win.frames.clear();
        }
    }
}

// gpu_time_metal.cpp (Apple): swizzles -[MTLCommandBuffer commit] once.
// Returns false where unsupported.
bool install_metal_hook();

}  // namespace nwii::runtime::gputime

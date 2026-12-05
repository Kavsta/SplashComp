#pragma once

// csgpu NWIIU_GPU_ENC=1 (diagnostic, default off; needs NWIIU_GPU_TIME=1|2):
// GPU time per Metal encoder (render / compute / blit pass) and an estimate per
// pipeline (guest VS/PS pair), to see where the GPU frame goes.
//
// gpu_time_metal.cpp adds a timestamp counter sample buffer (stage-boundary
// sampling, the only kind Apple GPUs offer) to every encoder the process
// creates (SDL_GPU, MetalFX): render passes get vertex start/end and fragment
// start/end, compute / blit passes start/end. It also counts the draws per
// pipeline inside each render pass (pipelines carry the "vs/ps" tag set by the
// renderer while it creates them). Completed command buffers hand their
// encoders to the aggregation below, tagged with the frame (same numbering as
// GT / FT lines).
//
// Output (stderr), per 30 reported frames:
//   GPU-ENC-WIN swap=<n> frames=30 enc=<per frame> span=<ms/f> vtx=<ms/f>
//     frag=<ms/f> top=<sig>:<ms/f>:<n/f>,...   (span = sum of encoder
//     start..end, overlapping encoders counted twice; grouped by signature)
//   GPU-PIPE-WIN swap=<n> frames=30 top=<tag>:<est ms/f>:<draws/f>:<solo ms/f>,...
//     est = each render pass's fragment time shared by its draws (a draw-count
//     split: an estimate, not a per-draw measurement); solo = fragment time of
//     passes that drew with this pipeline only (exact for that subset).
//   NWIIU_GPU_ENC_DETAIL=<lo>-<hi>: one "GE swap=<n> ..." line per frame in
//     range with the frame's encoders in GPU order (sig, vtx/frag ms, draws).
//
// The aggregation is pure C++ and unit-tested (gpu_enc_test).

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace nwii::runtime::gpuenc {

inline bool parse_on(const char* e) { return e != nullptr && e[0] == '1' && e[1] == '\0'; }
inline bool on() {
    static const bool v = parse_on(std::getenv("NWIIU_GPU_ENC"));
    return v;
}
// "lo-hi" (decimal swaps, inclusive); false for anything else.
inline bool parse_range(const char* text, uint32_t& lo, uint32_t& hi) {
    if (text == nullptr || text[0] == '\0') return false;
    char* end = nullptr;
    const unsigned long a = std::strtoul(text, &end, 10);
    if (end == text || *end != '-') return false;
    const char* rest = end + 1;
    const unsigned long b = std::strtoul(rest, &end, 10);
    if (end == rest || *end != '\0' || b < a) return false;
    lo = static_cast<uint32_t>(a);
    hi = static_cast<uint32_t>(b);
    return true;
}

// One encoder as completed. Times in ns on the GPU clock (0 = not sampled).
struct Enc {
    char kind{'R'};        // R render, C compute, B blit
    std::string sig;       // attachments / tag, groups equal passes
    uint64_t v0{}, v1{};   // vertex stage (render) or whole encoder (C/B)
    uint64_t f0{}, f1{};   // fragment stage (render only)
    uint32_t draws{};
    std::vector<std::pair<std::string, uint32_t>> pipes;  // tag, draws
    uint64_t start() const {
        uint64_t s = v0 != 0 ? v0 : f0;
        if (f0 != 0 && f0 < s) s = f0;
        return s;
    }
    uint64_t end() const { return std::max(v1, f1); }
    double span_ms() const {
        const uint64_t s = start(), e = end();
        return s != 0 && e > s ? static_cast<double>(e - s) / 1e6 : 0.0;
    }
    double vtx_ms() const { return v0 != 0 && v1 > v0 ? (v1 - v0) / 1e6 : 0.0; }
    double frag_ms() const { return f0 != 0 && f1 > f0 ? (f1 - f0) / 1e6 : 0.0; }
};

struct SigAgg {
    double ms{}, vtx{}, frag{};
    uint64_t n{};
};
struct PipeAgg {
    double est{}, solo{};
    uint64_t draws{};
};

// Window over reported frames (main thread only, after drain).
class Window {
public:
    static constexpr size_t kFrames = 30;
    void add_frame(const std::vector<Enc>& encs) {
        ++frames_;
        for (const auto& e : encs) {
            ++encs_;
            const double span = e.span_ms();
            span_ += span;
            vtx_ += e.vtx_ms();
            frag_ += e.frag_ms();
            auto& s = sigs_[std::string(1, e.kind) + ":" + e.sig];
            s.ms += span;
            s.vtx += e.vtx_ms();
            s.frag += e.frag_ms();
            ++s.n;
            if (e.kind != 'R' || e.draws == 0) continue;
            // fragment time (vertex if there was no fragment sample)
            const double t = e.frag_ms() > 0.0 ? e.frag_ms() : span;
            for (const auto& [tag, d] : e.pipes) {
                auto& p = pipes_[tag];
                p.est += t * d / e.draws;
                p.draws += d;
            }
            if (e.pipes.size() == 1) pipes_[e.pipes[0].first].solo += t;
        }
    }
    bool full() const { return frames_ >= kFrames; }
    std::string enc_report(uint32_t swap, size_t top = 12) const {
        const double n = frames_ == 0 ? 1.0 : static_cast<double>(frames_);
        char buf[256];
        std::snprintf(buf, sizeof buf,
                      "GPU-ENC-WIN swap=%u frames=%u enc=%.1f span=%.2f vtx=%.2f frag=%.2f top=",
                      swap, frames_, encs_ / n, span_ / n, vtx_ / n, frag_ / n);
        std::string out = buf;
        std::vector<std::pair<std::string, SigAgg>> v(sigs_.begin(), sigs_.end());
        std::sort(v.begin(), v.end(),
                  [](const auto& a, const auto& b) { return a.second.ms > b.second.ms; });
        for (size_t i = 0; i < v.size() && i < top; ++i) {
            std::snprintf(buf, sizeof buf, "%s%s:%.2f:%.2f/%.2f:%.1f", i ? "," : "",
                          v[i].first.c_str(), v[i].second.ms / n, v[i].second.vtx / n,
                          v[i].second.frag / n, static_cast<double>(v[i].second.n) / n);
            out += buf;
        }
        return out;
    }
    std::string pipe_report(uint32_t swap, size_t top = 20) const {
        const double n = frames_ == 0 ? 1.0 : static_cast<double>(frames_);
        char buf[160];
        std::snprintf(buf, sizeof buf, "GPU-PIPE-WIN swap=%u frames=%u pipes=%zu top=", swap,
                      frames_, pipes_.size());
        std::string out = buf;
        std::vector<std::pair<std::string, PipeAgg>> v(pipes_.begin(), pipes_.end());
        std::sort(v.begin(), v.end(),
                  [](const auto& a, const auto& b) { return a.second.est > b.second.est; });
        for (size_t i = 0; i < v.size() && i < top; ++i) {
            std::snprintf(buf, sizeof buf, "%s%s:%.3f:%.1f:%.3f", i ? "," : "",
                          v[i].first.c_str(), v[i].second.est / n,
                          static_cast<double>(v[i].second.draws) / n, v[i].second.solo / n);
            out += buf;
        }
        return out;
    }
    void clear() { *this = Window{}; }

private:
    uint32_t frames_{};
    uint64_t encs_{};
    double span_{}, vtx_{}, frag_{};
    std::map<std::string, SigAgg> sigs_;
    std::map<std::string, PipeAgg> pipes_;
};

inline std::string detail_line(uint32_t swap, std::vector<Enc> encs) {
    std::sort(encs.begin(), encs.end(),
              [](const Enc& a, const Enc& b) { return a.start() < b.start(); });
    char buf[200];
    std::snprintf(buf, sizeof buf, "GE swap=%u n=%zu", swap, encs.size());
    std::string out = buf;
    for (const auto& e : encs) {
        std::snprintf(buf, sizeof buf, " %c:%s:%.2f/%.2f:%u", e.kind, e.sig.c_str(), e.vtx_ms(),
                      e.frag_ms(), e.draws);
        out += buf;
    }
    return out;
}

// Frame-tagged store fed by completion handlers (any thread).
class Store {
public:
    void add(uint32_t frame, std::vector<Enc> encs) {
        std::lock_guard<std::mutex> lock(m_);
        auto& v = pending_[frame];
        for (auto& e : encs) v.push_back(std::move(e));
    }
    // Encoders of `frame` (removed); older leftovers are dropped.
    std::vector<Enc> take(uint32_t frame) {
        std::lock_guard<std::mutex> lock(m_);
        std::vector<Enc> out;
        auto it = pending_.find(frame);
        if (it != pending_.end()) {
            out = std::move(it->second);
            pending_.erase(it);
        }
        while (!pending_.empty() && pending_.begin()->first < frame) pending_.erase(pending_.begin());
        return out;
    }

private:
    std::mutex m_;
    std::map<uint32_t, std::vector<Enc>> pending_;
};

inline Store& store() {
    static Store s;
    return s;
}

// Called by gputime::on_swap for each reported frame (main/present thread).
inline void on_frame(uint32_t frame) {
    static Window win;
    static uint32_t lo = 0, hi = 0;
    static const bool detail = parse_range(std::getenv("NWIIU_GPU_ENC_DETAIL"), lo, hi);
    auto encs = store().take(frame);
    if (detail && frame >= lo && frame <= hi)
        std::fprintf(stderr, "%s\n", detail_line(frame, encs).c_str());
    win.add_frame(encs);
    if (win.full()) {
        std::fprintf(stderr, "%s\n%s\n", win.enc_report(frame).c_str(),
                     win.pipe_report(frame).c_str());
        win.clear();
    }
}

// Pipeline tag for pipelines created on this thread (renderer: "vs/ps").
inline std::string& thread_pipe_tag() {
    thread_local std::string t;
    return t;
}
// Encoder tag for encoders created on this thread while set (e.g. "mfx").
inline const char*& thread_enc_tag() {
    thread_local const char* t = nullptr;
    return t;
}
struct TagScope {
    const char* prev;
    explicit TagScope(const char* tag) : prev(thread_enc_tag()) { thread_enc_tag() = tag; }
    ~TagScope() { thread_enc_tag() = prev; }
    TagScope(const TagScope&) = delete;
    TagScope& operator=(const TagScope&) = delete;
};

}  // namespace nwii::runtime::gpuenc

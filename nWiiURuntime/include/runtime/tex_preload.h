#pragma once

// csplazapre (2026-12-05) NWIIU_TEX_PRELOAD: decode sampled textures before
// their first draw. Default off.
//
// GX2InitTextureRegs(GX2Texture*) is the guest telling GX2 that a texture is
// set up (Cemu/Decaf semantics: it packs the SQ_TEX_RESOURCE words from the
// GX2Texture). With the gate on, the HLE feeds the texture address here. At
// each swap the renderer drains the feed, snapshots the image bytes of
// plain 2D textures and decodes them on worker threads. Then, within a byte
// budget per swap, it creates and uploads the GPU texture under the same key
// and content signature as a first-use decode. A draw that later samples the
// texture finds it in the texture cache, and the normal signature check
// refreshes it if the guest changed the bytes in between.
//
//   NWIIU_TEX_PRELOAD=1        preload
//   NWIIU_TEX_PRELOAD=2        trace only: no decode, logs how many first uses
//                              were announced by an init and how many swaps
//                              ahead (to measure the hit rate)
//   NWIIU_TEX_PRELOAD_MB=<n>   decoded RGBA bytes adopted per swap (default 32)
//   NWIIU_TEX_PRELOAD_THREADS  decode threads (default 2, 1..8)
//   NWIIU_TEX_PRELOAD_LIST=<file>  content-keyed use list (like the shader
//                              pipeline journal): every first use appends the
//                              texture's content key (signature + surface
//                              parameters, no address); with a list set only
//                              listed textures are preloaded. A game announces
//                              its whole resource set, most of it never drawn
//                              in a scene, so without a list the preload decodes
//                              far more than it uses. Local data, never shipped.
//
// This header holds the policy parts (env, eligibility, feed, worker pool,
// budget, counters); the renderer holds the decode and GPU parts.

#include <array>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace nwii::runtime::texpreload {

inline int parse_mode(const char* v) {
    if (v == nullptr || v[0] == '\0' || v[1] != '\0') return 0;
    return v[0] == '1' ? 1 : v[0] == '2' ? 2 : 0;
}
inline int mode() {
    static const int m = parse_mode(std::getenv("NWIIU_TEX_PRELOAD"));
    return m;
}
inline uint64_t parse_budget_bytes(const char* v) {
    constexpr uint64_t kDefault = uint64_t{32} << 20;
    if (v == nullptr || v[0] == '\0') return kDefault;
    char* end = nullptr;
    const unsigned long mb = std::strtoul(v, &end, 10);
    if (end == v || *end != '\0' || mb < 1 || mb > 1024) return kDefault;
    return uint64_t{mb} << 20;
}
inline uint64_t budget_bytes() {
    static const uint64_t b = parse_budget_bytes(std::getenv("NWIIU_TEX_PRELOAD_MB"));
    return b;
}
inline uint32_t parse_threads(const char* v) {
    if (v == nullptr || v[0] == '\0') return 2;
    char* end = nullptr;
    const unsigned long n = std::strtoul(v, &end, 10);
    if (end == v || *end != '\0' || n < 1 || n > 8) return 2;
    return static_cast<uint32_t>(n);
}

// The GX2Surface fields eligibility looks at (WUT gx2/surface.h layout).
struct SurfaceDesc {
    uint32_t dim{}, width{}, height{}, depth{}, aa{}, use{}, format{}, image{}, image_size{};
};
// GX2SurfaceDim TEXTURE_2D = 1; GX2SurfaceUse TEXTURE = 1, COLOR_BUFFER = 2,
// DEPTH_BUFFER = 4, SCAN_BUFFER = 8. Only single-sample 2D textures that are
// not render targets, in a format the renderer decodes on the CPU from one
// bulk copy (R8, RGBA8 (+sRGB), BC1, BC3, BC4, BC5), with sane sizes.
inline bool decodable_format(uint32_t format) {
    switch (format & 0x3Fu) {
    case 0x01: case 0x19: case 0x1A: case 0x31: case 0x33: case 0x34: case 0x35: return true;
    default: return false;
    }
}
inline bool is_bc(uint32_t format) {
    const uint32_t hw = format & 0x3Fu;
    return hw == 0x31 || hw == 0x33 || hw == 0x34 || hw == 0x35;
}
inline bool eligible(const SurfaceDesc& s) {
    constexpr uint32_t kMaxDim = 8192;
    constexpr uint32_t kMaxBytes = 64u << 20;
    return s.dim == 1 && s.depth <= 1 && s.aa == 0 && (s.use & 0xEu) == 0 &&
           s.width >= 1 && s.width <= kMaxDim && s.height >= 1 && s.height <= kMaxDim &&
           s.image != 0 && s.image_size != 0 && s.image_size <= kMaxBytes &&
           decodable_format(s.format);
}

// GX2InitTextureRegs -> renderer. Pushed from the HLE (GX2 calls run on the
// host main thread, but the lock keeps it safe either way); drained at swap.
class InitFeed {
public:
    static constexpr size_t kCap = 8192;
    void push(uint32_t texture) {
        std::lock_guard lock(mutex_);
        if (items_.size() < kCap) {
            items_.push_back(texture);
        } else {
            ++dropped_;
        }
    }
    std::vector<uint32_t> drain() {
        std::lock_guard lock(mutex_);
        std::vector<uint32_t> out;
        out.swap(items_);
        return out;
    }
    uint64_t dropped() const {
        std::lock_guard lock(mutex_);
        return dropped_;
    }
private:
    mutable std::mutex mutex_;
    std::vector<uint32_t> items_;
    uint64_t dropped_{};
};
inline InitFeed& feed() {
    static InitFeed f;
    return f;
}

// Fixed worker pool: jobs run in submit order on any worker; finished
// results are collected by take_ready() (completion order).
template <class Result>
class Pool {
public:
    explicit Pool(uint32_t threads) {
        for (uint32_t i = 0; i < threads; ++i) workers_.emplace_back([this] { loop(); });
    }
    ~Pool() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        for (auto& w : workers_) w.join();
    }
    Pool(const Pool&) = delete;
    Pool& operator=(const Pool&) = delete;
    void submit(std::function<Result()> job) {
        {
            std::lock_guard lock(mutex_);
            queue_.push_back(std::move(job));
            ++pending_;
        }
        wake_.notify_one();
    }
    std::vector<Result> take_ready() {
        std::lock_guard lock(mutex_);
        std::vector<Result> out;
        out.swap(ready_);
        return out;
    }
    size_t pending() const {
        std::lock_guard lock(mutex_);
        return pending_;
    }
    // tests: block until every submitted job finished
    void wait_idle() {
        std::unique_lock lock(mutex_);
        idle_.wait(lock, [this] { return pending_ == 0; });
    }
private:
    void loop() {
        for (;;) {
            std::function<Result()> job;
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [this] { return stop_ || !queue_.empty(); });
                if (queue_.empty()) return;  // stop_ and drained
                job = std::move(queue_.front());
                queue_.pop_front();
            }
            Result r = job();
            {
                std::lock_guard lock(mutex_);
                ready_.push_back(std::move(r));
                --pending_;
            }
            idle_.notify_all();
        }
    }
    mutable std::mutex mutex_;
    std::condition_variable wake_, idle_;
    std::deque<std::function<Result()>> queue_;
    std::vector<Result> ready_;
    size_t pending_{};
    bool stop_{};
    std::vector<std::thread> workers_;
};

// Moves ready items (FIFO) into `out` while their bytes fit the budget; the
// first item is always taken so one big texture cannot stall the queue.
template <class T, class BytesOf>
uint64_t take_within_budget(std::deque<T>& ready, uint64_t budget, BytesOf bytes_of,
                            std::vector<T>& out) {
    uint64_t used = 0;
    while (!ready.empty()) {
        const uint64_t b = bytes_of(ready.front());
        if (!out.empty() && used + b > budget) break;
        used += b;
        out.push_back(std::move(ready.front()));
        ready.pop_front();
        if (used >= budget) break;
    }
    return used;
}

// Content key of a texture: its content signature plus every surface
// parameter that changes the decode, but not the guest address (heap
// placement differs between runs). FNV-1a style 64-bit mix.
inline uint64_t content_key(uint64_t sig, uint32_t width, uint32_t height, uint32_t format,
                            uint32_t image_size, uint32_t mode, uint32_t swizzle, uint32_t pitch,
                            uint32_t component_map) {
    uint64_t h = 0xcbf29ce484222325ull ^ sig;
    for (const uint32_t v : {width, height, format, image_size, mode, swizzle, pitch, component_map}) {
        h = (h ^ v) * 0x100000001b3ull;
        h ^= h >> 29;
    }
    return h;
}

// The use list: one 16-digit hex key per line; unreadable lines are skipped.
class UseList {
public:
    explicit UseList(std::string path = {}) : path_(std::move(path)) { load(); }
    bool enabled() const { return !path_.empty(); }
    bool contains(uint64_t key) const { return keys_.count(key) != 0; }
    size_t size() const { return keys_.size(); }
    // Adds a key; appends it to the file when new. Returns true if new.
    bool add(uint64_t key) {
        if (!enabled() || !keys_.insert(key).second) return false;
        if (FILE* f = std::fopen(path_.c_str(), "a")) {
            std::fprintf(f, "%016llx\n", static_cast<unsigned long long>(key));
            std::fclose(f);
        }
        return true;
    }
private:
    void load() {
        if (path_.empty()) return;
        FILE* f = std::fopen(path_.c_str(), "r");
        if (f == nullptr) return;
        char line[64];
        while (std::fgets(line, sizeof(line), f) != nullptr) {
            char* end = nullptr;
            const unsigned long long k = std::strtoull(line, &end, 16);
            if (end - line == 16 && (*end == '\n' || *end == '\0' || *end == '\r')) keys_.insert(k);
        }
        std::fclose(f);
    }
    std::string path_;
    std::set<uint64_t> keys_;
};

// Swaps between an init and the first use, bucketed: 0, 1-2, 3-10, 11-60, >60.
inline size_t lead_bucket(uint64_t lead) {
    return lead == 0 ? 0 : lead <= 2 ? 1 : lead <= 10 ? 2 : lead <= 60 ? 3 : 4;
}

struct Stats {
    uint64_t inits{}, ineligible{}, known{}, unlisted{}, queued{}, failed{}, adopted{},
        adopted_bytes{}, late{}, moved{}, stale{}, hits{}, miss_announced{}, miss_unknown{};
    std::array<uint64_t, 5> lead{};
    // "TEX-PRELOAD swap=.. inits=.. ..." (one line, stable field order)
    std::string line(uint64_t swap, size_t pending, size_t unused, size_t list = 0) const {
        char buf[512];
        std::snprintf(buf, sizeof(buf),
                      "TEX-PRELOAD swap=%llu inits=%llu inelig=%llu known=%llu unlisted=%llu queued=%llu "
                      "failed=%llu adopted=%llu adopted_mb=%.1f late=%llu moved=%llu stale=%llu "
                      "hits=%llu miss_announced=%llu miss_unknown=%llu lead=%llu/%llu/%llu/%llu/%llu "
                      "pending=%zu unused=%zu list=%zu",
                      static_cast<unsigned long long>(swap), static_cast<unsigned long long>(inits),
                      static_cast<unsigned long long>(ineligible), static_cast<unsigned long long>(known),
                      static_cast<unsigned long long>(unlisted),
                      static_cast<unsigned long long>(queued), static_cast<unsigned long long>(failed),
                      static_cast<unsigned long long>(adopted),
                      static_cast<double>(adopted_bytes) / (1 << 20),
                      static_cast<unsigned long long>(late), static_cast<unsigned long long>(moved),
                      static_cast<unsigned long long>(stale), static_cast<unsigned long long>(hits),
                      static_cast<unsigned long long>(miss_announced),
                      static_cast<unsigned long long>(miss_unknown),
                      static_cast<unsigned long long>(lead[0]), static_cast<unsigned long long>(lead[1]),
                      static_cast<unsigned long long>(lead[2]), static_cast<unsigned long long>(lead[3]),
                      static_cast<unsigned long long>(lead[4]), pending, unused, list);
        return buf;
    }
    bool operator==(const Stats&) const = default;
};

}  // namespace nwii::runtime::texpreload

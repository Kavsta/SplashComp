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
//   NWIIU_TEX_PRELOAD_MB=<n>   decoded RGBA bytes adopted per swap (default 32).
//                              Also sizes the memory caps: raw snapshots in
//                              flight + decoded results waiting stay under
//                              max(4x this, 192 MB), adopted-but-unsampled
//                              textures under max(8x, 384 MB); announcements past a cap fall back to the
//                              normal first-use decode.
//   NWIIU_TEX_PRELOAD_THREADS  decode threads (default 2, 1..8)
//   NWIIU_TEX_PRELOAD_LIST=<file>  content-keyed use list (like the shader
//                              pipeline journal): every first use appends the
//                              texture's content key (signature + surface
//                              parameters, no address); only listed textures
//                              are preloaded. A game announces its whole
//                              resource set, most of it never drawn in a
//                              scene, so without a list the preload decodes
//                              far more than it uses. Local data, never shipped.
//                              Default (hitches 12-06): <shader cache dir>/
//                              textures.nwtl, recorded on first play; see UseList.
//
// This header holds the policy parts (env, eligibility, feed, worker pool,
// budget, counters); the renderer holds the decode and GPU parts.

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <filesystem>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <unistd.h>
#include <utility>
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
// NWIIU_TEX_PRELOAD_PREFILTER=0 turns the shape prefilter and the unlisted
// cache off (A/B and diagnosis); default on with the preload.
inline bool prefilter_on() {
    static const bool on = [] {
        const char* v = std::getenv("NWIIU_TEX_PRELOAD_PREFILTER");
        return !(v != nullptr && v[0] == '0' && v[1] == '\0');
    }();
    return on;
}
// NWIIU_TEX_PRELOAD_US=<n>: wall-clock budget (microseconds) of the swap-time
// work (announcement scan + checks + uploads) per swap, default 400. The
// preload runs after the flip on the paced path, so any time it spends adds to
// that frame (texpre 12-06: 1-3 ms swaps showed up as 34-36 ms frames). Work
// past the budget stays queued for the next swaps; 0 = unlimited (old behaviour).
inline int64_t parse_budget_ns(const char* v) {
    constexpr int64_t kDefault = 400 * 1000;
    if (v == nullptr || v[0] == '\0') return kDefault;
    char* end = nullptr;
    const unsigned long us = std::strtoul(v, &end, 10);
    if (end == v || *end != '\0' || us > 1000000) return kDefault;
    return static_cast<int64_t>(us) * 1000;
}
inline int64_t budget_ns() {
    static const int64_t b = parse_budget_ns(std::getenv("NWIIU_TEX_PRELOAD_US"));
    return b;
}
// A started clock with a limit; limit 0 never runs out. now() is injectable (tests).
class TimeBudget {
public:
    using Now = std::function<int64_t()>;
    TimeBudget(int64_t limit_ns, Now now) : limit_(limit_ns), now_(std::move(now)), start_(now_()) {}
    int64_t used() const { return now_() - start_; }
    bool exhausted() const { return limit_ > 0 && used() >= limit_; }
private:
    int64_t limit_;
    Now now_;
    int64_t start_;
};
inline int64_t steady_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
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
    // The announcements a swap did not get to (time budget): back at the front, in order.
    void requeue_front(const uint32_t* first, const uint32_t* last) {
        std::lock_guard lock(mutex_);
        const size_t room = kCap > items_.size() ? kCap - items_.size() : 0;
        const size_t n = static_cast<size_t>(last - first);
        const size_t keep = std::min(n, room);
        dropped_ += n - keep;
        items_.insert(items_.begin(), first, first + keep);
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

// texpre-fix (2026-12-06): memory held by the preload. `held` = raw snapshots
// queued + decoded results waiting; one job may always go in so a big texture
// cannot be starved by the cap.
// The per-swap budget of the shipped profile is small (8 MB: adoption is
// paced by the time budget), so the caps have floors; a pure 4x/8x of 8 MB
// starved the preload (route: 620 skipped, first-use ms 17 -> 45).
inline constexpr uint64_t kQueueCapFloor = uint64_t{192} << 20;
inline constexpr uint64_t kUnusedCapFloor = uint64_t{384} << 20;
inline uint64_t queue_cap_bytes(uint64_t budget) { return std::max(budget * 4, kQueueCapFloor); }
inline uint64_t unused_cap_bytes(uint64_t budget) { return std::max(budget * 8, kUnusedCapFloor); }
inline bool within_cap(uint64_t held, uint64_t add, uint64_t cap) {
    return held == 0 || held + add <= cap;
}

// push18: a queued job holds the raw snapshot until its decode finishes and
// the decoded RGBA while it waits to be adopted; admit and track it at the
// larger of the two (BC1/BC4 decode to 8x, BC3/BC5/R8 4x the raw size).
inline uint64_t job_cost(uint64_t image_size, uint32_t width, uint32_t height) {
    return std::max<uint64_t>(image_size, uint64_t{width} * height * 4);
}

// push18: adopted-but-unsampled entries older than max_age swaps are dropped so
// the unused-bytes count cannot grow for the whole session (keys carry guest
// addresses; scenes free and reload). `release(key, entry)` must free the GPU
// texture and its cache entries exactly like the stale path and subtract the
// bytes; the entry is then erased. max_age 0 = never. Returns entries dropped.
inline constexpr uint64_t kAdoptedMaxAgeSwaps = 3600;
inline constexpr uint64_t kAdoptedSweepEvery = 64;
inline uint64_t parse_adopted_age(const char* v) {
    if (v == nullptr || *v == 0) return kAdoptedMaxAgeSwaps;
    char* end = nullptr;
    const unsigned long long n = std::strtoull(v, &end, 10);
    return (end != v && *end == 0) ? n : kAdoptedMaxAgeSwaps;
}
template <class Map, class Release>
size_t age_out_adopted(Map& adopted, uint64_t now_swap, uint64_t max_age, Release&& release) {
    if (max_age == 0) return 0;
    size_t n = 0;
    for (auto it = adopted.begin(); it != adopted.end();) {
        if (now_swap > it->second.swap && now_swap - it->second.swap > max_age) {
            release(it->first, it->second);
            it = adopted.erase(it);
            ++n;
        } else {
            ++it;
        }
    }
    return n;
}

// Full-content hash (every byte), for the first-draw staleness check: the
// content signature samples at most 4096 words, so a guest write between the
// scan and the first draw could miss every sampled word. Each step is a
// bijection of the state, so one changed word always changes the hash.
inline uint64_t full_hash(const uint8_t* p, size_t n) {
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        std::memcpy(&w, p + i, 8);
        h = (h ^ w) * 0x100000001b3ull;
        h ^= h >> 32;
    }
    for (; i < n; ++i) {
        h = (h ^ p[i]) * 0x100000001b3ull;
        h ^= h >> 32;
    }
    return h;
}

// The announcement scan of one swap, as a pure loop: handle(addr) for each
// announced texture in order; once the time budget is out the rest goes to
// requeue(first, last) (same order, at the front of the feed) - but at least
// one announcement is handled per swap, so the feed always drains.
struct ScanResult {
    size_t handled{};
    bool deferred{};
};
template <class Handle, class Requeue>
ScanResult scan_budgeted(const std::vector<uint32_t>& announced, const TimeBudget& budget,
                         Handle&& handle, Requeue&& requeue) {
    ScanResult r;
    for (size_t i = 0; i < announced.size(); ++i) {
        if (i != 0 && budget.exhausted()) {
            requeue(announced.data() + i, announced.data() + announced.size());
            r.deferred = true;
            break;
        }
        handle(announced[i]);
        ++r.handled;
    }
    return r;
}

// What the adoption checks found for a decoded job.
enum class Verdict { adopt, failed, moved, stale, mips };
struct AdoptTally {
    uint64_t late{}, failed{}, moved{}, stale{}, mips{}, adopted{}, adopted_bytes{};
    bool deferred{};  // time budget ended the pass with jobs left
};

// The adoption pass of one swap over the decoded results (FIFO), as a pure
// loop. A late job (is_late: the draw won, or the key is gone) is dropped
// without costing budget bytes or time. Of the others, bytes_of(job) counts
// against the byte budget and validate(job) decides; Verdict::adopt calls
// adopt(job). At least one live job is processed per pass. A job that does
// not fit the byte or time budget stays at the front of `ready` in order.
template <class Job, class BytesOf, class IsLate, class Validate, class Adopt>
AdoptTally adopt_budgeted(std::deque<Job>& ready, uint64_t byte_budget, const TimeBudget& time,
                          BytesOf&& bytes_of, IsLate&& is_late, Validate&& validate,
                          Adopt&& adopt) {
    AdoptTally t;
    uint64_t used = 0;
    size_t processed = 0;
    while (!ready.empty()) {
        if (is_late(ready.front())) {
            ++t.late;
            ready.pop_front();
            continue;
        }
        const uint64_t b = bytes_of(ready.front());
        if (processed != 0) {
            if (time.exhausted()) {
                t.deferred = true;
                break;
            }
            if (used + b > byte_budget) break;
        }
        Job job = std::move(ready.front());
        ready.pop_front();
        ++processed;
        used += b;
        switch (validate(job)) {
        case Verdict::failed: ++t.failed; break;
        case Verdict::moved: ++t.moved; break;
        case Verdict::stale: ++t.stale; break;
        case Verdict::mips: ++t.mips; break;
        case Verdict::adopt:
            adopt(job);
            ++t.adopted;
            t.adopted_bytes += b;
            break;
        }
        if (used >= byte_budget) break;
    }
    return t;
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

// Shape of a texture: every field of the content key except the signature.
// Cheap (no guest memory read): the swap-time check asks the use list whether
// any listed texture has this shape before it pays for the content signature.
inline uint64_t shape_key(uint32_t width, uint32_t height, uint32_t format, uint32_t image_size,
                          uint32_t mode, uint32_t swizzle, uint32_t pitch, uint32_t component_map) {
    uint64_t h = 0x84222325cbf29ce4ull;
    for (const uint32_t v : {width, height, format, image_size, mode, swizzle, pitch, component_map}) {
        h = (h ^ v) * 0x100000001b3ull;
        h ^= h >> 29;
    }
    return h == 0 ? 1 : h;  // 0 = "shape unknown" in the journal
}

// Texpre (2026-12-06): announced textures that failed the check once are not
// checked again for kTtlSwaps swaps (same address + shape). Exact: a preload
// only moves work earlier; a texture skipped here is decoded at first use
// with the normal content-signature check, so it is never served stale.
class UnlistedCache {
public:
    static constexpr uint64_t kTtlSwaps = 300;
    static constexpr size_t kCap = 1u << 16;
    static uint64_t id(uint32_t image, uint64_t shape) {
        return (shape ^ (uint64_t{image} * 0x9E3779B97F4A7C15ull)) * 0x100000001b3ull;
    }
    bool recent(uint64_t id, uint64_t swap) const {
        const auto it = seen_.find(id);
        return it != seen_.end() && swap >= it->second && swap - it->second < kTtlSwaps;
    }
    void note(uint64_t id, uint64_t swap) {
        if (seen_.size() >= kCap) seen_.clear();
        seen_[id] = swap;
    }
    size_t size() const { return seen_.size(); }
private:
    std::unordered_map<uint64_t, uint64_t> seen_;
};

// The use list: one 16-digit hex key per line (optionally followed by a space
// and the 16-digit shape, texpre); unreadable lines are skipped.
//
// hitches (2026-12-06): the list is a journal, like the shader pipeline
// journal. NWIIU_TEX_PRELOAD=1 without NWIIU_TEX_PRELOAD_LIST keeps it next to
// the pipeline journal (<shader cache dir>/textures.nwtl, so per title
// profile): the first session records the textures it draws and preloads
// nothing, later sessions preload what earlier ones drew (each new first use
// is still appended). New keys are buffered and appended once per swap (no
// file open per texture inside a scene-load frame). The file starts with a
// version header; a header of another version (content key or signature
// changed) starts a new list, a list without a header (12-05 format) is read
// as is. A write cut mid-line costs that line only. At most kListCap keys.
//   NWIIU_TEX_PRELOAD_LIST=<file>  another journal file
//   NWIIU_TEX_PRELOAD_LIST=all     no list: preload every eligible announced
//                                  texture (diagnostic; ~1.9 GB of RGBA on the
//                                  plaza route for ~870 textures drawn)
//   NWIIU_TEX_PRELOAD_LIST=0       no list, nothing preloaded or recorded
// With no shader cache directory (and no list named) nothing is preloaded.
inline constexpr const char* kListFileName = "textures.nwtl";
inline constexpr uint32_t kListVersion = 1;  // bump when content_key or the signature changes
inline constexpr size_t kListCap = 65536;
enum class ListMode { none, journal, all };
struct ListChoice {
    ListMode mode = ListMode::none;
    std::string path;
};
inline ListChoice choose_list(const char* env, const std::string& cache_dir) {
    if (env != nullptr && env[0] != '\0') {
        const std::string v(env);
        if (v == "all") return {ListMode::all, {}};
        if (v == "0") return {ListMode::none, {}};
        return {ListMode::journal, v};
    }
    if (cache_dir.empty()) return {ListMode::none, {}};
    return {ListMode::journal, (std::filesystem::path(cache_dir) / kListFileName).string()};
}
inline std::string list_header(uint32_t version = kListVersion) {
    return "# nwtl v" + std::to_string(version) +
           " texture use list (content keys, local data, never shipped)";
}

class UseList {
public:
    UseList() = default;
    explicit UseList(std::string path)
        : UseList(ListChoice{path.empty() ? ListMode::none : ListMode::journal, std::move(path)}) {}
    explicit UseList(ListChoice choice) : mode_(choice.mode), path_(std::move(choice.path)) {
        if (mode_ == ListMode::journal && path_.empty()) mode_ = ListMode::none;
        load();
    }
    ~UseList() { flush(); }
    UseList(const UseList&) = delete;
    UseList& operator=(const UseList&) = delete;
    ListMode mode() const { return mode_; }
    const std::string& path() const { return path_; }
    // journal: recording on, preload only listed keys
    bool enabled() const { return mode_ == ListMode::journal; }
    // Should a texture with this key be preloaded?
    bool preload(uint64_t key) const {
        return mode_ == ListMode::all || (mode_ == ListMode::journal && contains(key));
    }
    bool contains(uint64_t key) const { return keys_.count(key) != 0; }
    // texpre prefilter: can a texture of this shape be listed? A list with any
    // key recorded before shapes existed answers yes to everything.
    bool shape_may_match(uint64_t shape) const {
        if (mode_ != ListMode::journal || shapes_incomplete_) return true;
        return shapes_.count(shape) != 0;
    }
    size_t size() const { return keys_.size(); }
    size_t pending() const { return pending_.size(); }
    bool stale_dropped() const { return stale_; }
    // Adds a key (buffered until flush()). Returns true if new. shape 0 =
    // unknown (the prefilter then stays off for this list).
    bool add(uint64_t key, uint64_t shape = 0) {
        if (!enabled() || keys_.size() >= kListCap || !keys_.insert(key).second) return false;
        if (shape == 0) shapes_incomplete_ = true; else shapes_.insert(shape);
        pending_.emplace_back(key, shape);
        return true;
    }
    // Appends the buffered keys: the text is built in memory and written with
    // one write() on an O_APPEND file (like the pipeline journal), so a crash
    // or a second process cannot leave half a record in the middle. Returns
    // the keys written; 0 with failed_flushes() counted if the file could not
    // be opened or written (the buffer is dropped either way: bounded memory).
    size_t flush() {
        if (pending_.empty() || !enabled()) return 0;
        const size_t n = pending_.size();
        std::string out;
        if (fresh_) out += list_header() + "\n";
        if (cut_line_) out += '\n';
        char line[40];
        for (const auto& [k, shape] : pending_) {
            const int len = shape != 0
                ? std::snprintf(line, sizeof(line), "%016llx %016llx\n",
                                static_cast<unsigned long long>(k),
                                static_cast<unsigned long long>(shape))
                : std::snprintf(line, sizeof(line), "%016llx\n",
                                static_cast<unsigned long long>(k));
            out.append(line, static_cast<size_t>(len));
        }
        pending_.clear();
        const int fd = ::open(path_.c_str(), O_WRONLY | O_CREAT | (fresh_ ? O_TRUNC : O_APPEND), 0600);
        if (fd < 0) {
            ++failed_flushes_;
            return 0;
        }
        const bool ok = ::write(fd, out.data(), out.size()) == static_cast<ssize_t>(out.size());
        ::close(fd);
        if (!ok) {
            ++failed_flushes_;
            cut_line_ = true;  // a short write may have left a partial line
            return 0;
        }
        fresh_ = false;
        cut_line_ = false;
        return n;
    }
    uint64_t failed_flushes() const { return failed_flushes_; }
private:
    void load() {
        if (mode_ != ListMode::journal) return;
        FILE* f = std::fopen(path_.c_str(), "rb");
        if (f == nullptr) return;  // fresh_: header on the first flush
        std::string text;
        char buf[4096];
        size_t got = 0;
        while ((got = std::fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, got);
        std::fclose(f);
        if (text.empty()) return;
        size_t pos = 0;
        if (text.rfind("# nwtl v", 0) == 0) {
            const unsigned long v = std::strtoul(text.c_str() + 8, nullptr, 10);
            if (v != kListVersion) {
                stale_ = true;  // keys of another key version: start a new list
                return;
            }
            pos = text.find('\n');
            pos = pos == std::string::npos ? text.size() : pos + 1;
        }
        while (pos < text.size()) {
            const size_t end = text.find('\n', pos);
            // texpre-fix: an unterminated last line is a cut write (a cut
            // 33-char line can be exactly 16 chars, which would read as a
            // shape-less key and turn the prefilter off): skip it.
            if (end == std::string::npos) break;
            std::string line = text.substr(pos, end - pos);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            char* stop = nullptr;
            const unsigned long long k = std::strtoull(line.c_str(), &stop, 16);
            const size_t used = static_cast<size_t>(stop - line.c_str());
            if (used == 16 && keys_.size() < kListCap) {
                if (line.size() == 16) {
                    keys_.insert(k);
                    shapes_incomplete_ = true;  // recorded before shapes existed
                } else if (line.size() == 33 && line[16] == ' ') {
                    const unsigned long long sh = std::strtoull(line.c_str() + 17, &stop, 16);
                    if (static_cast<size_t>(stop - line.c_str()) == 33 && sh != 0) {
                        keys_.insert(k);
                        shapes_.insert(sh);
                    }
                }
            }
            pos = end + 1;
        }
        fresh_ = false;
        cut_line_ = text.back() != '\n';
    }
    ListMode mode_ = ListMode::none;
    std::string path_;
    std::set<uint64_t> keys_;
    std::unordered_set<uint64_t> shapes_;
    bool shapes_incomplete_ = false;  // a key without a shape: prefilter off
    std::vector<std::pair<uint64_t, uint64_t>> pending_;
    bool fresh_ = true;     // no usable file yet: write (truncate) with a header
    bool cut_line_ = false; // the file ends inside a line (a cut write)
    bool stale_ = false;
    uint64_t failed_flushes_ = 0;
};

// Swaps between an init and the first use, bucketed: 0, 1-2, 3-10, 11-60, >60.
inline size_t lead_bucket(uint64_t lead) {
    return lead == 0 ? 0 : lead <= 2 ? 1 : lead <= 10 ? 2 : lead <= 60 ? 3 : 4;
}

struct Stats {
    uint64_t inits{}, ineligible{}, known{}, unlisted{}, prefiltered{}, queued{}, failed{}, adopted{},
        adopted_bytes{}, ns_scan{}, ns_adopt{}, slow_swaps{}, deferred_scans{}, deferred_adopts{}, late{}, moved{}, stale{}, mips{}, capped{}, stale_full{}, aged{}, hits{}, miss_announced{}, miss_unknown{};
    std::array<uint64_t, 5> lead{};
    // "TEX-PRELOAD swap=.. inits=.. ..." (one line, stable field order)
    std::string line(uint64_t swap, size_t pending, size_t unused, size_t list = 0, uint64_t flush_failed = 0) const {
        char buf[800];
        std::snprintf(buf, sizeof(buf),
                      "TEX-PRELOAD swap=%llu inits=%llu inelig=%llu known=%llu unlisted=%llu prefiltered=%llu queued=%llu "
                      "failed=%llu adopted=%llu adopted_mb=%.1f late=%llu moved=%llu stale=%llu mips=%llu capped=%llu stale_full=%llu "
                      "hits=%llu miss_announced=%llu miss_unknown=%llu lead=%llu/%llu/%llu/%llu/%llu "
                      "pending=%zu unused=%zu list=%zu scan_ms=%.1f adopt_ms=%.1f slow_swaps=%llu deferred=%llu/%llu flush_failed=%llu aged=%llu",
                      static_cast<unsigned long long>(swap), static_cast<unsigned long long>(inits),
                      static_cast<unsigned long long>(ineligible), static_cast<unsigned long long>(known),
                      static_cast<unsigned long long>(unlisted),
                      static_cast<unsigned long long>(prefiltered),
                      static_cast<unsigned long long>(queued), static_cast<unsigned long long>(failed),
                      static_cast<unsigned long long>(adopted),
                      static_cast<double>(adopted_bytes) / (1 << 20),
                      static_cast<unsigned long long>(late), static_cast<unsigned long long>(moved),
                      static_cast<unsigned long long>(stale), static_cast<unsigned long long>(mips),
                      static_cast<unsigned long long>(capped), static_cast<unsigned long long>(stale_full),
                      static_cast<unsigned long long>(hits),
                      static_cast<unsigned long long>(miss_announced),
                      static_cast<unsigned long long>(miss_unknown),
                      static_cast<unsigned long long>(lead[0]), static_cast<unsigned long long>(lead[1]),
                      static_cast<unsigned long long>(lead[2]), static_cast<unsigned long long>(lead[3]),
                      static_cast<unsigned long long>(lead[4]), pending, unused, list,
                      static_cast<double>(ns_scan) / 1e6, static_cast<double>(ns_adopt) / 1e6,
                      static_cast<unsigned long long>(slow_swaps),
                      static_cast<unsigned long long>(deferred_scans),
                      static_cast<unsigned long long>(deferred_adopts),
                      static_cast<unsigned long long>(flush_failed), static_cast<unsigned long long>(aged));
        return buf;
    }
    bool operator==(const Stats&) const = default;
    // The periodic log line prints only when something besides the timing
    // fields moved (those change every swap).
    bool same_counts(const Stats& o) const {
        Stats a = *this, b = o;
        a.ns_scan = b.ns_scan = a.ns_adopt = b.ns_adopt = a.slow_swaps = b.slow_swaps = 0;
        return a == b;
    }
};

}  // namespace nwii::runtime::texpreload

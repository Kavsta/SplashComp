#pragma once
// pmasync: Cemu-style asynchronous shader/pipeline builds.
//
// With NWIIU_SHADER_ASYNC=1 a draw whose pipeline (or shader translation) is
// not in memory is not compiled in-line: its build is queued on a small
// worker pool and the draw is skipped; once the build publishes its result
// later draws find it in the normal cache. A key may be skipped for at most
// NWIIU_SHADER_ASYNC_MAX_SKIP_MS, after which the caller builds in-line (the
// pre-async behaviour) so a stuck worker can never hide geometry for good.
//
// This header holds only the scheduling logic (in-flight set, pool, skip cap,
// counters); it knows nothing about SDL or Latte, so it is unit-testable with
// synthetic jobs. With the gate off nothing here is ever called.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

namespace nwii::runtime::shader_async {

// kind (1 = pipeline, 2 = translation) + up to four payload words.
using Key = std::array<uint64_t, 5>;
inline constexpr uint64_t kKindPipeline = 1;
inline constexpr uint64_t kKindTranslate = 2;

struct Config {
    unsigned threads{2};
    uint64_t max_skip_ms{2000};
    bool log{true};
};

struct Stats {
    uint64_t queued{0};          // jobs accepted into the queue
    uint64_t built{0};           // jobs that finished (pipelines + translations)
    uint64_t translates{0};      // subset of built that were translations
    uint64_t failed{0};          // jobs that threw
    uint64_t skipped_draws{0};   // draws dropped because the build was pending
    uint64_t inline_fallback{0}; // requests that hit the skip cap / failed key
    uint64_t max_queue{0};       // high-water mark of jobs waiting
    uint64_t build_ms{0};        // summed worker build time
    uint64_t disk_hits{0};       // wwhd3: translations adopted in-line from the disk cache
};

enum class Verdict {
    skip,          // build pending: drop this draw
    inline_build,  // caller must build in-line now (cap hit or failed key)
    ready,         // the probe says the result is already published
};

inline uint64_t steady_ms() {
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch())
            .count());
}

inline bool& on_worker_flag() {
    static thread_local bool flag = false;
    return flag;
}

class Queue {
public:
    using Clock = std::function<uint64_t()>;

    explicit Queue(Config config, Clock clock = steady_ms)
        : config_(config), clock_(std::move(clock)) {
        const unsigned n = std::max(1u, config_.threads);
        for (unsigned i = 0; i < n; ++i) {
            workers_.emplace_back([this] { run(); });
        }
    }
    ~Queue() { shutdown(); }
    Queue(const Queue&) = delete;
    Queue& operator=(const Queue&) = delete;

    // A draw needs `key`. `job` builds it and must publish the result before
    // returning. `probe` (optional) re-checks the published cache under the
    // queue lock so a build that finished between the caller's lookup and
    // this call is not queued twice.
    Verdict request(const Key& key, std::function<void()> job,
                    const std::function<bool()>& probe = {}) {
        std::unique_lock lock(m_);
        if (probe && probe()) {
            return Verdict::ready;
        }
        if (failed_.count(key) != 0) {
            ++stats_.inline_fallback;
            return Verdict::inline_build;
        }
        const uint64_t now = clock_();
        const auto found = entries_.find(key);
        if (found != entries_.end()) {
            Entry& e = found->second;
            if (e.first_skip == 0) {
                e.first_skip = now;  // external (prewarm) entry: clock starts now
            } else if (now - e.first_skip >= config_.max_skip_ms) {
                ++stats_.inline_fallback;
                e.cancelled = !e.started && !e.external;  // spare the worker
                return Verdict::inline_build;
            }
            ++stats_.skipped_draws;
            return Verdict::skip;
        }
        Entry e;
        e.first_skip = now ? now : 1;
        entries_.emplace(key, e);
        jobs_.push_back({key, std::move(job)});
        ++stats_.queued;
        ++stats_.skipped_draws;
        stats_.max_queue = std::max<uint64_t>(stats_.max_queue, jobs_.size());
        cv_.notify_one();
        return Verdict::skip;
    }

    // A synchronous builder (prewarm worker, in-line fallback) is building
    // `key` outside the queue: draws that miss meanwhile skip instead of
    // queueing a duplicate. Returns false when the key was already in flight.
    bool begin_external(const Key& key) {
        std::lock_guard lock(m_);
        Entry e;
        e.external = true;
        e.started = true;
        e.first_skip = 0;
        return entries_.emplace(key, e).second;
    }
    void end_external(const Key& key) {
        std::lock_guard lock(m_);
        const auto found = entries_.find(key);
        if (found != entries_.end() && found->second.external) {
            entries_.erase(found);
        }
    }

    bool in_flight(const Key& key) {
        std::lock_guard lock(m_);
        return entries_.count(key) != 0;
    }

    // Block until no job is queued or running (tests / shutdown).
    void drain() {
        std::unique_lock lock(m_);
        idle_cv_.wait(lock, [this] { return jobs_.empty() && running_ == 0; });
    }

    void shutdown() {
        {
            std::lock_guard lock(m_);
            if (stop_) {
                return;
            }
            stop_ = true;
            jobs_.clear();
        }
        cv_.notify_all();
        for (auto& t : workers_) {
            if (t.joinable()) {
                t.join();
            }
        }
        if (config_.log) {
            log_summary("final");
        }
    }

    Stats stats() {
        std::lock_guard lock(m_);
        return stats_;
    }
    // wwhd3 NWIIU_SHADER_ASYNC_DISK_HIT: a translation the caller loaded in-line
    // from the disk cache instead of queueing it (no draw skipped).
    void note_disk_hit() {
        std::lock_guard lock(m_);
        ++stats_.disk_hits;
    }
    const Config& config() const { return config_; }

    std::string summary_line(const char* tag) {
        const Stats s = stats();
        char buf[256];
        std::snprintf(
            buf, sizeof(buf),
            "SHADER-ASYNC %s queued=%llu built=%llu translates=%llu "
            "failed=%llu skipped_draws=%llu inline_fallback=%llu "
            "max_queue=%llu build_ms=%llu",
            tag, static_cast<unsigned long long>(s.queued),
            static_cast<unsigned long long>(s.built),
            static_cast<unsigned long long>(s.translates),
            static_cast<unsigned long long>(s.failed),
            static_cast<unsigned long long>(s.skipped_draws),
            static_cast<unsigned long long>(s.inline_fallback),
            static_cast<unsigned long long>(s.max_queue),
            static_cast<unsigned long long>(s.build_ms));
        if (s.disk_hits != 0) {  // only with NWIIU_SHADER_ASYNC_DISK_HIT: the old line otherwise
            const size_t used = std::strlen(buf);
            std::snprintf(buf + used, sizeof(buf) - used, " disk_hits=%llu",
                          static_cast<unsigned long long>(s.disk_hits));
        }
        return buf;
    }
    void log_summary(const char* tag) {
        std::fprintf(stderr, "%s\n", summary_line(tag).c_str());
    }

private:
    struct Entry {
        uint64_t first_skip{0};
        bool started{false};
        bool cancelled{false};
        bool external{false};
    };
    struct Job {
        Key key;
        std::function<void()> fn;
    };

    void run() {
        on_worker_flag() = true;
        for (;;) {
            Job job;
            {
                std::unique_lock lock(m_);
                cv_.wait(lock, [this] { return stop_ || !jobs_.empty(); });
                if (stop_) {
                    return;
                }
                job = std::move(jobs_.front());
                jobs_.pop_front();
                Entry& e = entries_[job.key];
                if (e.cancelled) {
                    entries_.erase(job.key);
                    idle_cv_.notify_all();
                    continue;
                }
                e.started = true;
                ++running_;
            }
            const uint64_t t0 = steady_ms();
            bool ok = true;
            try {
                job.fn();
            } catch (...) {
                ok = false;
            }
            const uint64_t took = steady_ms() - t0;
            bool summarize = false;
            {
                std::lock_guard lock(m_);
                // Publish happened inside fn(), so erasing the entry now
                // cannot expose a window where the key is neither in the
                // cache nor in flight.
                entries_.erase(job.key);
                if (ok) {
                    ++stats_.built;
                    if (job.key[0] == kKindTranslate) {
                        ++stats_.translates;
                    }
                    stats_.build_ms += took;
                } else {
                    ++stats_.failed;
                    failed_.insert(job.key);
                }
                --running_;
                const uint64_t now = steady_ms();
                if (config_.log && now - last_log_ms_ >= 5000) {
                    last_log_ms_ = now;
                    summarize = true;
                }
                idle_cv_.notify_all();
            }
            if (summarize) {
                log_summary("progress");
            }
        }
    }

    Config config_;
    Clock clock_;
    std::mutex m_;
    std::condition_variable cv_, idle_cv_;
    std::deque<Job> jobs_;
    std::map<Key, Entry> entries_;
    std::set<Key> failed_;
    std::vector<std::thread> workers_;
    unsigned running_{0};
    bool stop_{false};
    uint64_t last_log_ms_{0};
    Stats stats_;
};

// Process-wide queue, created on first use from the environment. Only
// reached when enabled() is true.
inline bool enabled() {
    static const bool on = [] {
        const char* v = std::getenv("NWIIU_SHADER_ASYNC");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return on;
}

// wwhd3 NWIIU_SHADER_ASYNC_DISK_HIT (default off): with the async gate on, a
// translation miss whose translation is already in the disk cache (tr/ hit,
// ~0.1 ms) is loaded in-line and the draw goes ahead, instead of queueing a
// worker job and skipping the draw until the job is adopted (one skipped draw
// per new shader on every warm run). At most `budget` in-line loads per swap,
// the rest takes the queue as before. Value: unset / 0 = off, 1 = 64 per swap,
// n > 1 = n per swap (max 4096).
inline uint32_t disk_hit_budget(const char* v) {
    if (v == nullptr || v[0] == '\0' || v[0] == '0') {
        return 0;
    }
    const long n = std::strtol(v, nullptr, 10);
    if (n <= 1) {
        return 64;
    }
    return static_cast<uint32_t>(std::min<long>(n, 4096));
}
// Per-swap allowance: take() is true at most `cap` times per swap number.
struct SwapBudget {
    uint64_t swap = ~uint64_t{0};
    uint32_t used = 0;
    bool take(uint64_t now_swap, uint32_t cap) {
        if (now_swap != swap) {
            swap = now_swap;
            used = 0;
        }
        if (used >= cap) {
            return false;
        }
        ++used;
        return true;
    }
};

inline Config config_from_env() {
    Config c;
    if (const char* v = std::getenv("NWIIU_SHADER_ASYNC_THREADS");
        v != nullptr && v[0] != '\0') {
        c.threads = static_cast<unsigned>(
            std::clamp<long>(std::strtol(v, nullptr, 10), 1, 8));
    }
    if (const char* v = std::getenv("NWIIU_SHADER_ASYNC_MAX_SKIP_MS");
        v != nullptr && v[0] != '\0') {
        c.max_skip_ms = std::strtoull(v, nullptr, 10);
    }
    return c;
}

inline Queue& queue() {
    static Queue* q = new Queue(config_from_env());  // joined by shutdown_global()
    return *q;
}
inline void shutdown_global() {
    if (enabled()) {
        queue().shutdown();
    }
}

}  // namespace nwii::runtime::shader_async

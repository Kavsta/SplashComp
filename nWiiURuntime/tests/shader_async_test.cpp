// pmasync: NWIIU_SHADER_ASYNC scheduling tests (synthetic jobs only, no GPU,
// no game data).
#include "runtime/shader_async.h"
#include "runtime/shader_cache.h"
#include "test_support.h"

#include <atomic>
#include <future>
#include <set>

namespace {
using namespace nwii::runtime;
using namespace nwii::runtime::shader_async;

constexpr Key kA{kKindPipeline, 1, 2, 3, 4};
constexpr Key kB{kKindPipeline, 9, 2, 3, 4};
constexpr Key kT{kKindTranslate, 1, 2, 3, 0};

Config cfg(unsigned threads = 2, uint64_t max_skip = 2000) {
    Config c;
    c.threads = threads;
    c.max_skip_ms = max_skip;
    c.log = false;
    return c;
}

// A tiny stand-in for the pipeline cache: publish map + probe.
struct Cache {
    std::mutex m;
    std::set<Key> done;
    bool has(const Key& k) {
        std::lock_guard l(m);
        return done.count(k) != 0;
    }
    void publish(const Key& k) {
        std::lock_guard l(m);
        done.insert(k);
    }
};

void test_inflight_dedupe() {
    Queue q(cfg(3));
    Cache cache;
    std::atomic<int> runs{0};
    std::promise<void> release;
    auto gate = release.get_future().share();
    auto job = [&] {
        gate.wait();
        ++runs;
        cache.publish(kA);
    };
    int skipped = 0;
    for (int i = 0; i < 50; ++i) {
        const auto v = q.request(kA, job, [&] { return cache.has(kA); });
        skipped += v == Verdict::skip;
    }
    test::require(skipped == 50, "every request while pending is skipped");
    release.set_value();
    q.drain();
    test::require(runs == 1, "one build per key no matter how many draws asked");
    const auto st = q.stats();
    test::require(st.queued == 1 && st.built == 1 && st.skipped_draws == 50,
                  "counters: queued 1, built 1, skipped 50");
    test::require(q.request(kA, job, [&] { return cache.has(kA); }) == Verdict::ready,
                  "after publish the probe reports ready, nothing queued");
    test::require(q.stats().queued == 1, "ready request does not queue");
}

void test_publish_before_unflight() {
    Queue q(cfg(1));
    Cache cache;
    std::promise<void> in_job, release;
    auto gate = release.get_future().share();
    q.request(kA, [&] {
        in_job.set_value();
        gate.wait();
        cache.publish(kA);
    }, [&] { return cache.has(kA); });
    in_job.get_future().wait();
    test::require(q.in_flight(kA) && !cache.has(kA),
                  "while building: in flight, not yet published");
    release.set_value();
    q.drain();
    test::require(!q.in_flight(kA) && cache.has(kA),
                  "entry leaves the in-flight set only after the result is published");
    // never a window where the key is in neither: probe-then-request sees ready
    test::require(q.request(kA, [] {}, [&] { return cache.has(kA); }) == Verdict::ready,
                  "no re-queue after publish");
}

void test_parallel_keys_and_max_queue() {
    Queue q(cfg(1));
    std::promise<void> release;
    auto gate = release.get_future().share();
    Cache cache;
    for (uint64_t i = 0; i < 6; ++i) {
        const Key k{kKindPipeline, i, 0, 0, 0};
        q.request(k, [&, k] { gate.wait(); cache.publish(k); });
    }
    release.set_value();
    q.drain();
    const auto st = q.stats();
    test::require(st.queued == 6 && st.built == 6 && cache.done.size() == 6,
                  "six distinct keys all built");
    test::require(st.max_queue >= 4 && st.max_queue <= 6, "max_queue high-water recorded");
}

void test_skip_cap_fallback() {
    uint64_t now = 1000;
    Queue q(cfg(1, 500), [&] { return now; });
    std::promise<void> release;
    auto gate = release.get_future().share();
    std::promise<void> started;
    q.request(kA, [&] { started.set_value(); gate.wait(); });
    started.get_future().wait();
    now += 499;
    test::require(q.request(kA, [] {}) == Verdict::skip, "below the cap: still skipped");
    now += 1;
    test::require(q.request(kA, [] {}) == Verdict::inline_build,
                  "at the cap: caller must build in-line");
    test::require(q.stats().inline_fallback == 1, "fallback counted");
    release.set_value();
    q.drain();
}

void test_cap_cancels_unstarted_job() {
    uint64_t now = 1;
    Queue q(cfg(1, 100), [&] { return now; });
    std::promise<void> release;
    auto gate = release.get_future().share();
    std::promise<void> started;
    q.request(kA, [&] { started.set_value(); gate.wait(); });
    started.get_future().wait();            // the single worker is busy
    std::atomic<int> ran_b{0};
    q.request(kB, [&] { ++ran_b; });        // queued behind it
    now += 200;
    test::require(q.request(kB, [] {}) == Verdict::inline_build, "capped key builds in-line");
    release.set_value();
    q.drain();
    test::require(ran_b == 0, "an un-started job for a capped key is dropped, no twin build");
    test::require(!q.in_flight(kB), "entry cleaned up");
}

void test_failed_job_falls_back() {
    Queue q(cfg(1));
    q.request(kA, [] { throw std::runtime_error("driver rejected"); });
    q.drain();
    test::require(q.stats().failed == 1 && !q.in_flight(kA), "failure counted, entry freed");
    test::require(q.request(kA, [] {}) == Verdict::inline_build,
                  "a failed key is built in-line (and fails visibly there)");
}

void test_external_builds_block_twins() {
    Queue q(cfg(1));
    test::require(q.begin_external(kA), "prewarm claims the key");
    test::require(!q.begin_external(kA), "second claim refused");
    std::atomic<int> ran{0};
    test::require(q.request(kA, [&] { ++ran; }) == Verdict::skip,
                  "a draw missing a key prewarm is building skips, no queue");
    q.drain();
    test::require(ran == 0 && q.stats().queued == 0, "no duplicate job queued");
    q.end_external(kA);
    test::require(!q.in_flight(kA), "external claim released");
}

void test_external_skip_clock_starts_at_first_skip() {
    uint64_t now = 10;
    Queue q(cfg(1, 100), [&] { return now; });
    q.begin_external(kA);
    now += 5000;  // long prewarm build before any draw asked
    test::require(q.request(kA, [] {}) == Verdict::skip, "first draw is skipped, clock starts");
    now += 100;
    test::require(q.request(kA, [] {}) == Verdict::inline_build, "then the cap applies");
    q.end_external(kA);
}

void test_kinds_are_distinct_and_counted() {
    Queue q(cfg(2));
    Cache cache;
    q.request(kT, [&] { cache.publish(kT); });
    q.request(kA, [&] { cache.publish(kA); });
    q.drain();
    const auto st = q.stats();
    test::require(st.built == 2 && st.translates == 1, "translate jobs counted separately");
    const auto line = q.summary_line("t");
    test::require(line.find("queued=2") != std::string::npos &&
                      line.find("skipped_draws=2") != std::string::npos &&
                      line.find("max_queue=") != std::string::npos &&
                      line.find("build_ms=") != std::string::npos,
                  "summary line carries the required counters");
}

void test_shutdown_drops_pending() {
    std::promise<void> release;
    auto gate = release.get_future().share();
    std::promise<void> started;
    std::atomic<int> ran{0};
    {
        Queue q(cfg(1));
        q.request(kA, [&] { started.set_value(); gate.wait(); ++ran; });
        started.get_future().wait();
        q.request(kB, [&] { ++ran; });
        release.set_value();
        q.shutdown();  // joins; queued-but-unstarted work is dropped
    }
    test::require(ran >= 1 && ran <= 2, "shutdown joins cleanly");
}

void test_journal_from_worker() {
    // The pipeline journal is written by the build job on a worker thread.
    test::TempDir tmp;
    shcache::ShaderCache cache(tmp.path(), "s", +[](const LatteShaderInput& in) {
        LatteTranslation t;
        t.vertex_spirv = {1, static_cast<uint32_t>(in.vs_program.size())};
        t.fragment_spirv = {2, static_cast<uint32_t>(in.ps_program.size())};
        return t;
    });
    std::vector<uint32_t> regs{1, 2};
    std::vector<uint8_t> vs{1, 2, 3, 4}, ps{5, 6, 7, 8}, fs{9};
    const auto t = cache.translate({regs, vs, regs, ps, fs});
    Queue q(cfg(2));
    for (uint64_t i = 0; i < 8; ++i) {
        const Key k{kKindPipeline, i, 0, 0, 0};
        q.request(k, [&, i] {
            const shcache::StreamDesc s{0, 30, 8};
            cache.note_pipeline_ext(t, 100 + i, 5, std::span(&s, 1), 0x41, i);
        });
    }
    q.drain();
    test::require(cache.journal_ext().read().size() == 8,
                  "every async-built pipeline is journalled for the next boot");
}

void test_gate_off_default() {
    // The process env of the test has no NWIIU_SHADER_ASYNC: the gate is off,
    // so callers take the unchanged synchronous path and never touch queue().
    test::require(!enabled(), "gate off by default");
    const auto c = config_from_env();
    test::require(c.threads == 2 && c.max_skip_ms == 2000, "defaults: 2 threads, 2000 ms cap");
}

// wwhd3 NWIIU_SHADER_ASYNC_DISK_HIT: value parse, per-swap budget, summary line.
void test_disk_hit_budget() {
    test::require(disk_hit_budget(nullptr) == 0 && disk_hit_budget("") == 0 &&
                      disk_hit_budget("0") == 0,
                  "unset / empty / 0 = off");
    test::require(disk_hit_budget("1") == 64 && disk_hit_budget("8") == 8 &&
                      disk_hit_budget("100000") == 4096,
                  "1 = default 64, n = n, capped at 4096");
    SwapBudget b;
    test::require(b.take(7, 2) && b.take(7, 2) && !b.take(7, 2), "two per swap, the third waits");
    test::require(b.take(8, 2), "a new swap refills the allowance");
    test::require(!b.take(9, 0), "cap 0 never allows");
    Queue q(Config{1, 2000, false});
    const std::string before = q.summary_line("t");
    test::require(before.find("disk_hits") == std::string::npos,
                  "no disk hits: the summary line is the old one");
    q.note_disk_hit();
    q.note_disk_hit();
    test::require(q.stats().disk_hits == 2 &&
                      q.summary_line("t") == before + " disk_hits=2",
                  "disk hits are counted and appended to the summary");
}

}  // namespace

int main() {
    test_disk_hit_budget();
    test_gate_off_default();
    test_inflight_dedupe();
    test_publish_before_unflight();
    test_parallel_keys_and_max_queue();
    test_skip_cap_fallback();
    test_cap_cancels_unstarted_job();
    test_failed_job_falls_back();
    test_external_builds_block_twins();
    test_external_skip_clock_starts_at_first_skip();
    test_kinds_are_distinct_and_counted();
    test_shutdown_drops_pending();
    test_journal_from_worker();
    std::puts("shader_async_test ok");
    return 0;
}

#include "runtime/scan_async.h"
#include "test_support.h"

#include <cstdint>
#include <deque>
#include <algorithm>
#include <random>
#include <vector>

namespace {
using namespace nwii::runtime;

void test_parse() {
    test::require(!scan_async_enabled(nullptr), "!scan_async_enabled(nullptr)");
    test::require(!scan_async_enabled(""), "!scan_async_enabled(\"\")");
    test::require(!scan_async_enabled("0"), "!scan_async_enabled(\"0\")");
    test::require(scan_async_enabled("1"), "scan_async_enabled(\"1\")");
}

void test_fill_and_resolve_in_order() {
    ScanAsyncRing<3> ring;
    test::require(ring.empty(), "ring.empty()");
    test::require(!ring.oldest().has_value(), "!ring.oldest().has_value()");
    for (std::size_t i = 0; i < 3; ++i) {
        const auto slot = ring.free_slot();
        test::require(slot.has_value() && *slot == i, "slot.has_value() && *slot == i");
        ring.submitted();
    }
    test::require(!ring.free_slot().has_value(), "!ring.free_slot().has_value()");  // full: caller must resolve
    test::require(*ring.oldest() == 0 && *ring.newest() == 2, "*ring.oldest() == 0 && *ring.newest() == 2");
    ring.resolved();
    test::require(*ring.oldest() == 1, "*ring.oldest() == 1");
    test::require(*ring.free_slot() == 0, "*ring.free_slot() == 0");  // wraps onto the resolved slot
    ring.submitted();
    test::require(*ring.newest() == 0 && ring.in_flight() == 3, "*ring.newest() == 0 && ring.in_flight() == 3");
    test::require(ring.lag() == 3 + 1 - 1, "ring.lag() == 3 + 1 - 1");
}

void test_random_matches_queue_model() {
    ScanAsyncRing<4> ring;
    std::deque<uint64_t> model;
    std::mt19937 rng(7);
    uint64_t next = 0;
    std::size_t slot_of[1024]{};
    for (int step = 0; step < 5000; ++step) {
        if (rng() % 2 == 0) {
            if (const auto slot = ring.free_slot()) {
                slot_of[next % 1024] = *slot;
                ring.submitted();
                model.push_back(next++);
            } else {
                test::require(model.size() == 4, "model.size() == 4");
            }
        } else if (!model.empty()) {
            test::require(*ring.oldest() == slot_of[model.front() % 1024], "*ring.oldest() == slot_of[model.front() % 1024]");
            test::require(*ring.newest() == slot_of[model.back() % 1024], "*ring.newest() == slot_of[model.back() % 1024]");
            ring.resolved();
            model.pop_front();
        }
        test::require(ring.in_flight() == model.size(), "ring.in_flight() == model.size()");
        test::require(ring.lag() == model.size(), "ring.lag() == model.size()");
    }
    while (!ring.empty()) {
        ring.resolved();
    }
    test::require(ring.submits() == ring.resolves(), "ring.submits() == ring.resolves()");
}

// ---- pmharden: policy around the ring ----
struct Model {
    ScanAsyncRing<3> ring;
    std::vector<bool> ready = std::vector<bool>(3, false);
    std::vector<uint64_t> frame_in_slot = std::vector<uint64_t>(3, 0);
    std::vector<uint64_t> presented;  // frames in the order they reached the screen
    uint64_t blocked = 0, next = 1;
    auto ready_fn() { return [this](std::size_t i) { return ready[i]; }; }
    auto resolve_fn() {
        return [this](std::size_t i) { presented.push_back(frame_in_slot[i]); ready[i] = false; };
    }
    void submit(bool first_frame_sync) {
        const auto slot = scan_async_acquire(ring, blocked, ready_fn(), resolve_fn());
        frame_in_slot[slot] = next++;
        ring.submitted();
        if (first_frame_sync) scan_async_drain(ring, ready_fn(), resolve_fn());
    }
};

void test_eligibility() {
    test::require(scan_async_eligible(true, 1, true, false), "TV encode non-rgba8 goes async");
    test::require(!scan_async_eligible(false, 1, true, false), "gate off = legacy sync path");
    test::require(!scan_async_eligible(true, 4, true, false), "GamePad target stays sync");
    test::require(!scan_async_eligible(true, 0, true, false), "other scan targets stay sync");
    test::require(!scan_async_eligible(true, 1, false, false), "no sRGB encode = sync");
    test::require(!scan_async_eligible(true, 1, true, true), "rgba8 source = sync");
}

// tphd-perf NWIIU_SCAN_ASYNC=2: level parsing, and the plain RGBA8 TV copy
// (no transfer) joins the ring only at level 2.
void test_level_two_plain_rgba8() {
    test::require(scan_async_level(nullptr) == 0 && scan_async_level("") == 0 &&
                      scan_async_level("0") == 0,
                  "unset / empty / 0 = level 0");
    test::require(scan_async_level("1") == 1 && scan_async_level("yes") == 1 &&
                      scan_async_level("22") == 1,
                  "any other on value keeps level 1 (the existing meaning)");
    test::require(scan_async_level("2") == 2, "2 = level 2");
    test::require(scan_async_plain(2, 1, false, true), "level 2: plain RGBA8 TV copy goes async");
    test::require(!scan_async_plain(1, 1, false, true), "level 1 keeps plain copies sync");
    test::require(!scan_async_plain(0, 1, false, true), "off keeps plain copies sync");
    test::require(!scan_async_plain(2, 4, false, true), "GamePad target stays sync");
    test::require(!scan_async_plain(2, 1, true, true), "a copy with a transfer is not plain");
    test::require(!scan_async_plain(2, 1, false, false), "a non-RGBA8 source is not plain");
}

void test_first_frame_is_synchronous() {
    Model m;
    m.submit(true);  // nothing to show yet: the renderer drains right away
    test::require(m.ring.empty() && m.presented == std::vector<uint64_t>{1}, "first frame drained on submit");
    test::require(m.blocked == 0, "draining the first frame is not a ring-full block");
}

void test_ring_full_blocks_and_keeps_order() {
    Model m;
    for (int i = 0; i < 3; ++i) m.submit(false);  // GPU never finishes: ring fills
    test::require(m.ring.in_flight() == 3 && m.presented.empty() && m.blocked == 0, "three in flight, no block yet");
    m.submit(false);  // fourth: must wait for the oldest
    test::require(m.blocked == 1 && m.presented == std::vector<uint64_t>{1}, "ring full blocks once, oldest first");
    test::require(m.ring.in_flight() == 3, "still three in flight afterwards");
    // GPU catches up on everything: non-blocking acquire resolves in order and never blocks
    std::fill(m.ready.begin(), m.ready.end(), true);
    m.submit(false);
    test::require(m.blocked == 1, "ready slots resolve without blocking");
    test::require((m.presented == std::vector<uint64_t>{1, 2, 3, 4}), "frames reach the screen in submit order");
}

void test_not_ready_stops_at_oldest() {
    Model m;
    for (int i = 0; i < 3; ++i) m.submit(false);
    m.ready[1] = m.ready[2] = true;  // newer ones done, oldest not
    test::require(!scan_async_resolve_oldest(m.ring, false, m.ready_fn(), m.resolve_fn()),
                  "an unfinished oldest slot holds back newer finished ones");
    test::require(m.presented.empty(), "nothing overtakes the oldest");
    test::require(scan_async_resolve_oldest(m.ring, true, m.ready_fn(), m.resolve_fn()) && m.presented.size() == 1,
                  "wait=true resolves regardless of readiness");
}

void test_dump_and_sync_writer_drain() {
    Model m;
    for (int i = 0; i < 3; ++i) m.submit(false);
    scan_async_drain(m.ring, m.ready_fn(), m.resolve_fn());  // frame dump / shutdown / sync scan writer
    test::require(m.ring.empty() && m.ring.lag() == 0, "drain leaves nothing in flight (dump shows the current swap)");
    test::require((m.presented == std::vector<uint64_t>{1, 2, 3}), "drain resolves oldest to newest");
    scan_async_drain(m.ring, m.ready_fn(), m.resolve_fn());
    test::require(m.presented.size() == 3, "draining an empty ring is a no-op");
    test::require(!scan_async_resolve_oldest(m.ring, true, m.ready_fn(), m.resolve_fn()), "resolve on empty ring = false");
}

void test_malformed_gate_values() {
    for (const char* v : {"", "0", "00", "0x1"}) test::require(!scan_async_enabled(v), "off value");
    for (const char* v : {"1", "2", "yes", " 1", "-1"}) test::require(scan_async_enabled(v), "on value");
}
}  // namespace

int main() {
    test_parse();
    test_fill_and_resolve_in_order();
    test_random_matches_queue_model();
    test_eligibility();
    test_level_two_plain_rgba8();
    test_first_frame_is_synchronous();
    test_ring_full_blocks_and_keeps_order();
    test_not_ready_stops_at_oldest();
    test_dump_and_sync_writer_drain();
    test_malformed_gate_values();
    return 0;
}

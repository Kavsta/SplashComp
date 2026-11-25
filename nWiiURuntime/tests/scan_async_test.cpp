#include "runtime/scan_async.h"
#include "test_support.h"

#include <cstdint>
#include <deque>
#include <random>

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
}  // namespace

int main() {
    test_parse();
    test_fill_and_resolve_in_order();
    test_random_matches_queue_model();
    return 0;
}

#include "runtime/gpu_submit.h"
#include "test_support.h"

namespace {
using namespace nwii::runtime;

void test_arena_alignment_and_reset() {
    StageArena a;
    test::require(a.alloc(10) == 0, "first alloc at 0");
    test::require(a.used() == 10, "used after first");
    test::require(a.alloc(4) == 16, "second aligned to 16");
    test::require(a.alloc(0) == 32, "zero-size alloc still aligned");
    test::require(a.alloc(16) == 32, "zero-size alloc did not advance");
    test::require(a.used() == 48, "used after four");
    a.reset();
    test::require(a.alloc(1) == 0 && a.used() == 1, "reset restarts at 0");
}

void test_ring_capacity() {
    test::require(ring_capacity(0, 4096) == 4096, "minimum");
    test::require(ring_capacity(4096, 4096) == 4096, "exact fit");
    test::require(ring_capacity(4097, 4096) == 8192, "next power of two");
    test::require(ring_capacity(5u << 20, 4u << 20) == (8u << 20), "grows");
}

void test_batch_full() {
    BatchLimits l{1000, 4};
    test::require(!batch_full(999, 3, l), "below limits");
    test::require(batch_full(1000, 0, l), "bytes limit");
    test::require(batch_full(0, 4, l), "record limit");
}

void test_pass_and_bind_rules() {
    test::require(same_render_pass(7, 7), "same target merges");
    test::require(!same_render_pass(7, 8), "target change breaks the pass");
    test::require(needs_bind(true, 3, 3), "fresh pass always binds");
    test::require(!needs_bind(false, 3, 3), "same pipeline skips bind");
    test::require(needs_bind(false, 3, 4), "different pipeline binds");
}

// pmharden: BATCH_FLUSH policy. The flush happens exactly when the recorded
// stream reaches the limit; default limit is the legacy 2048.
void test_batch_flush_points() {
    test::require(BatchLimits{}.max_records == 2048, "legacy flush limit is 2048 entries");
    const BatchLimits l{24u << 20, 128};
    size_t pending = 0, flushes = 0;
    for (int i = 0; i < 1000; ++i) {
        ++pending;
        if (batch_full(0, pending, l)) {
            ++flushes;
            test::require(pending == 128, "flush at exactly the limit");
            pending = 0;
        }
    }
    test::require(flushes == 7 && pending == 1000 - 7 * 128, "1000 entries / 128 = 7 flushes");
    test::require(!batch_full(0, 127, l) && batch_full(0, 128, l) && batch_full(0, 129, l), "boundary");
    test::require(batch_full(24u << 20, 0, l) && !batch_full((24u << 20) - 1, 0, l), "byte limit independent of the entry limit");
    // limit 0 would flush every entry; env parser never produces it (>= 8 enforced)
    test::require(batch_full(0, 0, BatchLimits{1, 0}), "degenerate limit flushes immediately");
}
}  // namespace

int main() {
    test_arena_alignment_and_reset();
    test_ring_capacity();
    test_batch_full();
    test_pass_and_bind_rules();
    test_batch_flush_points();
    return 0;
}

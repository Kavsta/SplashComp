#include "runtime/gpu_submit.h"
#include "runtime/resident_geometry.h"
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

void test_immutable_vertex_staging() {
    StageArena arena;
    VertexStageCache cache;
    std::vector<uint8_t> uploaded;
    const auto stage = [&](const auto& owner, bool reuse) {
        return cache.stage(owner, reuse, [&] {
            const auto offset = arena.alloc(owner ? owner->size() : 0);
            uploaded.resize(arena.used());
            if (owner) std::copy(owner->begin(), owner->end(), uploaded.begin()+offset);
            return static_cast<uint32_t>(offset);
        });
    };
    auto owner = std::make_shared<const std::vector<uint8_t>>(64, 17);
    test::require(stage(owner, false)==0 && stage(owner, false)==64 &&
                      cache.stats.repeated==64 && cache.stats.saved==0,
                  "baseline stages duplicates and measures potential savings only");
    cache.clear();cache.stats={};arena.reset();uploaded.clear();
    const auto first=stage(owner, true);
    test::require(first==0 && stage(owner, true)==first && arena.used()==64 &&
                      cache.stats.requested==128 && cache.stats.saved==64,
                  "same immutable vertex owner reuses one aligned staged copy");
    auto same_bytes=std::make_shared<const std::vector<uint8_t>>(64, 17);
    test::require(stage(same_bytes,true)==64,
                  "different vertex owners do not alias by size or contents");
    std::weak_ptr<const std::vector<uint8_t>> pending=owner;owner.reset();
    test::require(!pending.expired(), "staging retains owner identity until batch flush");
    auto changed=std::make_shared<const std::vector<uint8_t>>(4096, 99);
    const auto next=stage(changed,true);
    test::require(next==128 && uploaded[first]==17 && uploaded[first+63]==17 &&
                      uploaded[next]==99 && uploaded[next+4095]==99,
                  "new vertex data and staging growth preserve earlier queued bytes");
    const auto previous_batch=uploaded;
    cache.clear();arena.reset();uploaded.clear();
    test::require(pending.expired() && stage(changed,true)==0 &&
                      previous_batch[first]==17 && uploaded[0]==99,
                  "flush releases identities and resets offsets without changing prior upload");
    cache.clear();arena.reset();uploaded.clear();
    std::vector<std::shared_ptr<const std::vector<uint8_t>>> many;
    for(size_t i=0;i<256;++i) {
        many.push_back(std::make_shared<const std::vector<uint8_t>>(16, static_cast<uint8_t>(i)));
        stage(many.back(),true);
    }
    auto overflow=std::make_shared<const std::vector<uint8_t>>(16, 77);
    const auto a=stage(overflow,true),b=stage(overflow,true);
    test::require(a!=b && stage(many.front(),true)==0,
                  "bounded cache falls back to copying overflow without invalidating earlier entries");
    std::weak_ptr<const std::vector<uint8_t>> uncached=overflow;overflow.reset();
    test::require(uncached.expired(), "overflow owner is not retained beyond staging");
    std::shared_ptr<const std::vector<uint8_t>> empty;
    stage(empty,true);stage(empty,true);
}

void test_ring_capacity() {
    test::require(ring_capacity(0, 4096) == 4096, "minimum");
    test::require(ring_capacity(4096, 4096) == 4096, "exact fit");
    test::require(ring_capacity(4097, 4096) == 8192, "next power of two");
    test::require(ring_capacity(5u << 20, 4u << 20) == (8u << 20), "grows");
}

void test_residency_control_overrides_profile() {
    for (const bool profile : {false, true}) {
        test::require(!resident_geometry_enabled(profile, true, false),
                      "live baseline disables residency even when the profile enables it");
        test::require(resident_geometry_enabled(profile, true, true),
                      "live resident experiment enables residency regardless of the profile");
        for (const bool experiment : {false, true}) {
            test::require(resident_geometry_enabled(profile, false, experiment) == profile,
                          "without live control the explicit environment setting wins");
        }
    }
}

void test_resident_geometry_lifetime_and_bounds() {
    using Resource = std::shared_ptr<const std::vector<uint8_t>>;
    ResidentGeometryCache<Resource> cache(128, 2);
    const auto owner = [](uint8_t value, size_t n = 64) {
        return std::make_shared<const std::vector<uint8_t>>(n, value);
    };
    auto a = owner(11), b = owner(22), c = owner(33);
    unsigned uploads = 0;
    const auto get = [&](const auto& bytes) {
        return cache.get(bytes, [&] {
            ++uploads;
            return std::make_shared<const std::vector<uint8_t>>(*bytes);
        });
    };
    auto pending_a = get(a);
    std::weak_ptr<const std::vector<uint8_t>> buffer_a = pending_a->resource;
    test::require(get(a) == pending_a && uploads == 1 && cache.stats.saved == 64,
                  "resident data is uploaded once across independent batches");
    auto pending_b = get(b);
    test::require(!get(c) && uploads == 2 && cache.bytes() == 128,
                  "all pinned resident entries fall back without exceeding bounds");
    pending_b.reset();
    auto pending_c = get(c);
    test::require(pending_c && uploads == 3 && cache.size() == 2 &&
                      !buffer_a.expired() && (*pending_a->resource)[0] == 11,
                  "LRU evicts unpinned buffers while keeping earlier queued draws intact");
    cache.clear();
    test::require(cache.size() == 0 && cache.bytes() == 0 && !buffer_a.expired(),
                  "disabling residency preserves references held by pending commands");
    pending_a.reset();
    test::require(buffer_a.expired(), "last submission reference releases the resource");
    auto new_a = get(a);
    test::require(new_a && new_a->resource != a && uploads == 4,
                  "reset does not reuse stale GPU bindings");
    pending_c.reset();new_a.reset();cache.clear();
    auto equal_a = owner(11);
    test::require(get(a) != get(equal_a) && uploads == 6,
                  "distinct immutable owners remain distinct even with matching contents");
    const auto before = uploads;
    test::require(!get(owner(0, 129)) && !get(owner(0, 0)) && uploads == before,
                  "oversized and empty streams use fallback without a GPU allocation");
    cache.clear();
    test::require(!cache.get(a, [] { return Resource{}; }) && cache.size() == 0 &&
                      cache.bytes() == 0 && get(a),
                  "failed resource creation is not cached and can be retried");

    ResidentGeometryCache<Resource> lru(192, 2);
    const auto access = [&](const auto& bytes) { return lru.get(bytes, [&] { return bytes; }); };
    access(a);access(b);access(a);access(c);
    test::require(lru.stats.evictions == 1 && lru.stats.hits == 1 &&
                      lru.stats.misses == 3 && lru.bytes() == 128,
                  "resident entry count is bounded and hits update recency");
    const auto misses = lru.stats.misses;
    access(a);
    test::require(lru.stats.misses == misses, "most recently reused owner survives eviction");
    std::weak_ptr<const std::vector<uint8_t>> retained = a;
    a.reset();cache.clear();
    test::require(!retained.expired(), "resident cache retains immutable source identity");
    lru.clear();
    test::require(retained.expired(), "clearing both caches releases source identity");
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
    test::require(nwii::runtime::resident_geometry_gate("1") &&
                      !nwii::runtime::resident_geometry_gate(nullptr) &&
                      !nwii::runtime::resident_geometry_gate("0") &&
                      !nwii::runtime::resident_geometry_gate("11"),
                  "NWIIU_RESIDENT_GEOMETRY is exactly 1");
    test_arena_alignment_and_reset();
    test_immutable_vertex_staging();
    test_residency_control_overrides_profile();
    test_resident_geometry_lifetime_and_bounds();
    test_ring_capacity();
    test_batch_full();
    test_pass_and_bind_rules();
    test_batch_flush_points();
    return 0;
}

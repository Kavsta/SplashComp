// pm30 NWIIU_RESIDENT_SLAB: slab allocator for resident vertex data
// (resident_slab.h). Synthetic data only.
#include "runtime/resident_geometry.h"
#include "runtime/resident_slab.h"
#include "test_support.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <vector>

using namespace nwii::runtime;
using rslab::Allocator;
using rslab::Config;
using rslab::Region;

namespace {

Config small(size_t slabs_cap = 8, uint32_t spare = 1) {
    Config c;
    c.on = true;
    c.slab_bytes = 4096;
    c.align = 256;
    c.max_item = 1024;
    c.max_total = slabs_cap * 4096;
    c.spare = spare;
    return c;
}

void test_parse() {
    test::require(!rslab::parse(nullptr).on && !rslab::parse("").on && !rslab::parse("0").on,
                  "NWIIU_RESIDENT_SLAB unset / empty / 0 = off");
    test::require(rslab::parse("1").on, "NWIIU_RESIDENT_SLAB=1 = on");
    test::require(!rslab::parse("11").on && !rslab::parse("2").on && !rslab::parse("on").on &&
                      !rslab::parse("1 ").on,
                  "anything else stays off");
    const auto d = rslab::parse("1");
    test::require(d.slab_bytes == 4u << 20 && d.align == 256 && d.max_item == 1u << 20 &&
                      d.max_total == 96u << 20 && d.spare == 1,
                  "defaults: 4 MB slabs, 256-byte offsets, items <= 1 MB, 96 MB cap, 1 spare");
}

void test_alignment() {
    Allocator a(small());
    for (const size_t n : {1u, 4u, 255u, 256u, 257u, 1000u, 1024u}) {
        bool created = false;
        const auto r = a.alloc(n, &created);
        test::require(r.has_value(), "small item fits a slab");
        test::require(r->offset % 256 == 0, "offset is 256-byte aligned");
        test::require(r->bytes == rslab::align_up(n, 256) && r->bytes >= n,
                      "reserved size is the aligned size");
        test::require(r->offset + r->bytes <= 4096, "region inside its slab");
    }
    test::require(a.stats.slabs_created == 1 && a.used_bytes() == 3584,
                  "7 items (3.5 KB aligned) share one 4 KB slab");
    test::require(!a.alloc(1025).has_value() && a.stats.too_large == 1,
                  "items above max_item keep a dedicated buffer");
    Config big = small();
    big.max_item = 1u << 30;  // clamped to the slab size
    Allocator b(big);
    test::require(b.config().max_item == 4096 && !b.alloc(4097).has_value() && b.alloc(4096),
                  "max_item never exceeds the slab size");
}

void test_first_fit_and_merge() {
    Allocator a(small());
    const auto r0 = *a.alloc(256), r1 = *a.alloc(512), r2 = *a.alloc(256), r3 = *a.alloc(256);
    test::require(r0.slab == 0 && r1.slab == 0 && r2.slab == 0 && r3.slab == 0, "one slab");
    test::require(r0.offset == 0 && r1.offset == 256 && r2.offset == 768 && r3.offset == 1024,
                  "first fit packs from offset 0");
    test::require(!a.free(r1), "slab not empty");
    test::require(a.free_blocks(0) == 2, "hole + tail");
    const auto r4 = *a.alloc(200);
    test::require(r4.slab == 0 && r4.offset == 256, "first fit reuses the lowest hole");
    test::require(!a.free(r2), "still used");
    test::require(a.free_blocks(0) == 2, "freed 768..1024 merged with the 512..768 hole");
    test::require(!a.free(r4), "still used");
    test::require(a.free_blocks(0) == 2, "freed 256..512 merged into 256..1024");
    const auto r5 = *a.alloc(768);
    test::require(r5.offset == 256, "merged hole fits the larger item");
    a.free(r5);
    a.free(r0);
    test::require(a.free_blocks(0) == 2, "0..1024 merged, tail separate");
    test::require(a.free(r3) == false, "the last empty slab stays as the spare");
    test::require(a.free_blocks(0) == 1 && a.used_bytes() == 0 && a.live_slabs() == 1,
                  "fully freed slab is one block");
}

void test_cap_and_release() {
    Allocator a(small(2, 1));
    std::vector<Region> r;
    for (int i = 0; i < 32; ++i) r.push_back(*a.alloc(256));
    test::require(a.live_slabs() == 2 && a.live_bytes() == 8192, "two full slabs");
    test::require(!a.alloc(256).has_value() && a.stats.over_cap == 1,
                  "a third slab would pass max_total: dedicated fallback");
    // empty slab 1 (items 16..31): it stays as the one spare
    bool released = false;
    for (int i = 16; i < 32; ++i) released |= a.free(r[i]);
    test::require(!released && a.live_slabs() == 2, "one empty slab is kept as the spare");
    // empty slab 0 too: now two empty slabs, one goes
    for (int i = 0; i < 15; ++i) test::require(!a.free(r[i]), "slab 0 not yet empty");
    test::require(a.free(r[15]) && a.live_slabs() == 1 && a.stats.slabs_released == 1,
                  "second empty slab is released");
    test::require(!a.live(0) && a.live(1), "slab 0 released, 1 kept");
    bool created = true;
    const auto x = *a.alloc(256, &created);
    test::require(!created && x.slab == 1, "the spare slab serves before a new one");
    for (int i = 0; i < 15; ++i) test::require(a.alloc(256)->slab == 1, "fill the spare");
    created = false;
    const auto y = *a.alloc(256, &created);
    test::require(created && y.slab == 0, "a new slab reuses the released index");
    test::require(!a.free(Region{}) && !a.free(Region{7, 0, 256}), "invalid regions are ignored");
}

// Random alloc/free against a reference: live regions never overlap, stay in
// their slab, and the counters match. Every live vector's bytes read back
// unchanged from its (slab, offset) after other vectors were freed and their
// ranges reused (the CPU stands in for the GPU buffers).
void test_random_model_byte_identical() {
    Config c = small(64, 1);
    c.slab_bytes = 64 << 10;
    c.max_item = 16 << 10;
    c.max_total = 64u * (64 << 10);
    Allocator a(c);
    std::vector<std::vector<uint8_t>> memory;  // slab index -> bytes
    struct Live { Region r; std::vector<uint8_t> data; };
    std::vector<Live> live;
    std::mt19937 rng(30);
    size_t fallbacks = 0, reuses = 0;
    std::set<std::pair<uint32_t, uint32_t>> ever;
    const auto check_all = [&] {
        std::map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>> by_slab;
        size_t used = 0;
        for (const auto& l : live) {
            test::require(a.live(l.r.slab), "live region in a live slab");
            test::require(l.r.offset % c.align == 0 && l.r.offset + l.r.bytes <= c.slab_bytes,
                          "aligned and inside the slab");
            by_slab[l.r.slab].push_back({l.r.offset, l.r.offset + l.r.bytes});
            used += l.r.bytes;
            test::require(std::memcmp(memory[l.r.slab].data() + l.r.offset, l.data.data(),
                                      l.data.size()) == 0,
                          "bytes read at the region offset equal the uploaded vector");
        }
        for (auto& [s, v] : by_slab) {
            std::sort(v.begin(), v.end());
            for (size_t i = 1; i < v.size(); ++i)
                test::require(v[i - 1].second <= v[i].first, "live regions never overlap");
        }
        test::require(a.used_bytes() == used, "used bytes = sum of live reservations");
    };
    for (int step = 0; step < 20000; ++step) {
        const bool do_alloc = live.empty() || (rng() % 100) < (step < 10000 ? 60 : 40);
        if (do_alloc) {
            const size_t n = 4 * (1 + rng() % ((c.max_item + 1024) / 4));
            bool created = false;
            const auto r = a.alloc(n, &created);
            if (!r) { ++fallbacks; continue; }
            if (memory.size() <= r->slab) memory.resize(r->slab + 1);
            if (created) memory[r->slab].assign(c.slab_bytes, 0xCD);  // fresh buffer
            std::vector<uint8_t> data(n);
            for (auto& b : data) b = static_cast<uint8_t>(rng());
            std::memcpy(memory[r->slab].data() + r->offset, data.data(), n);  // upload
            if (!ever.insert({r->slab, r->offset}).second) ++reuses;
            live.push_back({*r, std::move(data)});
        } else {
            const size_t i = rng() % live.size();
            const auto r = live[i].r;
            live[i] = std::move(live.back());
            live.pop_back();
            if (a.free(r)) {
                memory[r.slab].assign(c.slab_bytes, 0xEE);  // released buffer is gone
            } else {
                std::fill_n(memory[r.slab].data() + r.offset, r.bytes, 0xEE);  // stale
            }
        }
        if (step % 97 == 0) check_all();
    }
    check_all();
    test::require(reuses > 1000, "freed ranges are reused (in-place uploads)");
    test::require(fallbacks > 0 && a.stats.too_large > 0 && a.stats.over_cap > 0,
                  "oversized items and the slab cap fell back to dedicated buffers");
    for (const auto& l : live) a.free(l.r);
    live.clear();
    test::require(a.used_bytes() == 0 && a.live_slabs() <= c.spare,
                  "everything freed: only the spare slab stays");
    test::require(a.stats.slabs_released + a.live_slabs() == a.stats.slabs_created,
                  "every created slab was released except the spare");
}

// The cost this removes, as a model of SDL 3.4's Metal TRACK_RESOURCE: every
// changed vertex-buffer slot bind scans the command buffer's used-buffer list
// from the start; a buffer not in the list is appended after a full scan.
struct TrackModel {
    std::vector<const void*> used;
    std::array<std::pair<const void*, uint32_t>, 4> slot{};
    uint64_t compares = 0;
    void bind(uint32_t s, const void* buffer, uint32_t offset) {
        if (slot[s].first == buffer && slot[s].second == offset) return;
        slot[s] = {buffer, offset};
        for (const auto* u : used) {
            ++compares;
            if (u == buffer) return;
        }
        used.push_back(buffer);
    }
};

void test_track_cost_model() {
    // One scene pass: 1000 draws x 3 streams, each stream its own decoded
    // vector (the fountain has ~4280 resident stream binds per frame).
    constexpr int draws = 1000, streams = 3;
    std::vector<std::unique_ptr<int>> per_entry;
    for (int i = 0; i < draws * streams; ++i) per_entry.push_back(std::make_unique<int>(i));
    TrackModel old_path;
    for (int d = 0; d < draws; ++d)
        for (int s = 0; s < streams; ++s)
            old_path.bind(s, per_entry[d * streams + s].get(), 0);

    Allocator a(rslab::parse("1"));
    std::vector<int> slab_ids(16);
    TrackModel slab_path;
    for (int d = 0; d < draws; ++d)
        for (int s = 0; s < streams; ++s) {
            const auto r = *a.alloc(6000);  // ~ the average resident vector
            slab_path.bind(s, &slab_ids.at(r.slab), r.offset);
        }
    test::require(old_path.used.size() == size_t{draws} * streams,
                  "one tracked buffer per resident vector");
    test::require(old_path.compares >= uint64_t{draws} * streams * (draws * streams - 1) / 2,
                  "per-vector buffers: quadratic scan");
    test::require(slab_path.used.size() <= 5 && a.live_slabs() <= 5,
                  "3000 x 6 KB vectors live in 5 slabs");
    test::require(slab_path.compares * 100 < old_path.compares,
                  "slab bindings scan > 100x less");
}

// The slab resource keeps the cache's lifetime rules: a pinned entry is never
// evicted, so its region is never returned while a pending batch binds it.
void test_cache_with_slab_regions() {
    struct Pool {
        Allocator a{small(8, 1)};
        int frees = 0;
    };
    auto pool = std::make_shared<Pool>();
    struct Hold {
        std::shared_ptr<Pool> pool;
        Region r;
        ~Hold() { pool->a.free(r); ++pool->frees; }
    };
    struct Res {
        std::shared_ptr<Hold> keep;
        uint32_t offset{};
        explicit operator bool() const { return keep != nullptr; }
    };
    ResidentGeometryCache<Res> cache(3 * 1024, 3);
    auto make = [&](size_t n) {
        return [&pool, n] {
            const auto r = pool->a.alloc(n);
            return r ? Res{std::shared_ptr<Hold>(new Hold{pool, *r}), r->offset} : Res{};
        };
    };
    std::vector<std::shared_ptr<const std::vector<uint8_t>>> owners;
    for (int i = 0; i < 6; ++i)
        owners.push_back(std::make_shared<const std::vector<uint8_t>>(1000, uint8_t(i)));
    auto pinned = cache.get(owners[0], make(1000));
    test::require(pinned && pinned->resource, "admitted to a slab region");
    for (int i = 1; i < 6; ++i) {
        auto e = cache.get(owners[i], make(1000));
        test::require(e != nullptr, "admitted after evicting unpinned entries");
    }
    test::require(cache.size() == 3 && pool->frees == 3,
                  "three unpinned entries were evicted and their regions returned");
    test::require(cache.get(owners[0], make(1000)) == pinned,
                  "the pinned entry survived eviction with the same region");
    const uint32_t pinned_offset = pinned->resource.offset;
    pinned.reset();
    cache.clear();
    test::require(pool->frees == 6 && pool->a.used_bytes() == 0,
                  "clearing the cache returns every region");
    test::require(pinned_offset == 0, "the first region starts at offset 0");
}

}  // namespace

int main() {
    test_parse();
    test_alignment();
    test_first_fit_and_merge();
    test_cap_and_release();
    test_random_model_byte_identical();
    test_track_cost_model();
    test_cache_with_slab_regions();
    std::puts("PASS: resident_slab_test");
    return 0;
}

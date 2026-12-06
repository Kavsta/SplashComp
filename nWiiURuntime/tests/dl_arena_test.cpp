// hitch2: NWIIU_DL_ARENA_FAST free-block store and bound-range scan, checked
// against brute-force models on synthetic data (no guest memory).
#include "runtime/display_list_arena.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

namespace da = nwii::runtime::dlarena;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

// Reference: a flat vector of free blocks, merged by a full sort (what the old
// stop-the-frame pass computed), best fit = smallest capacity, lowest address.
struct Model {
    std::vector<da::FreeArena::Block> blocks;
    void add(uint32_t a, uint32_t c) { blocks.push_back({a, c}); merge(); }
    void merge() {
        std::sort(blocks.begin(), blocks.end(),
                  [](auto& x, auto& y) { return x.address < y.address; });
        std::vector<da::FreeArena::Block> out;
        for (auto b : blocks) {
            if (!out.empty() && uint64_t{out.back().address} + out.back().capacity == b.address)
                out.back().capacity += b.capacity;
            else
                out.push_back(b);
        }
        blocks = out;
    }
    bool take(uint32_t required, uint32_t& address) {
        int best = -1;
        for (size_t i = 0; i < blocks.size(); ++i) {
            if (blocks[i].capacity < required) continue;
            if (best < 0 || blocks[i].capacity < blocks[best].capacity ||
                (blocks[i].capacity == blocks[best].capacity &&
                 blocks[i].address < blocks[best].address))
                best = static_cast<int>(i);
        }
        if (best < 0) return false;
        address = blocks[best].address;
        const uint32_t cap = blocks[best].capacity;
        blocks.erase(blocks.begin() + best);
        if (cap > required) blocks.push_back({address + required, cap - required});
        merge();
        return true;
    }
};

static void test_merge_basic() {
    da::FreeArena a;
    a.add(0x1000, 0x100);
    a.add(0x1200, 0x100);
    CHECK(a.size() == 2 && a.check());
    a.add(0x1100, 0x100);          // bridges both
    CHECK(a.size() == 1 && a.check());
    CHECK(a.largest() == 0x300 && a.bytes() == 0x300);
    a.add(0x0F00, 0x100);          // touches the front
    CHECK(a.size() == 1 && a.largest() == 0x400 && a.check());
    a.add(0x2000, 0);              // empty ignored
    CHECK(a.size() == 1);
}

static void test_take_split_and_tail() {
    da::FreeArena a;
    a.add(0x4000, 0x400);
    a.add(0x8000, 0x100);
    uint32_t at = 0;
    CHECK(a.take(0x80, at) && at == 0x8000);       // best fit = the small one
    CHECK(a.check());
    CHECK(a.take(0x100, at) && at == 0x4000);      // the rest of 0x8000 is 0x80: too small
    CHECK(a.check());
    CHECK(!a.take(0x400, at));                     // only 0x300 + 0x80 left
    // tail trim lowers a bump cursor
    da::FreeArena t;
    t.add(0x9000, 0x1000);
    t.add(0x8000, 0x800);                          // 0x8000..0x8800, then a gap
    CHECK(t.trim_tail(0xA000) == 0x9000);          // the 0x9000 block ends at the cursor
    CHECK(t.size() == 1);
    CHECK(t.trim_tail(0x8800) == 0x8000);
    CHECK(t.empty());
    CHECK(t.trim_tail(0x1234) == 0x1234);
}

static void test_random_against_model() {
    std::mt19937 rng(12345);
    for (int round = 0; round < 40; ++round) {
        da::FreeArena a;
        Model m;
        // 128 units of 64 bytes; is_free tracks exactly which units the store holds
        std::vector<bool> is_free(128, false);
        for (int step = 0; step < 400; ++step) {
            if (rng() % 3 != 0) {
                const uint32_t start = rng() % 128;
                const uint32_t len = 1 + rng() % 6;
                bool ok = start + len <= 128;
                for (uint32_t i = start; ok && i < start + len; ++i) ok = !is_free[i];
                if (!ok) continue;                       // only an allocated run can be returned
                for (uint32_t i = start; i < start + len; ++i) is_free[i] = true;
                a.add(0x10000 + start * 64, len * 64);
                m.add(0x10000 + start * 64, len * 64);
            } else {
                const uint32_t req = (1 + rng() % 6) * 64;
                uint32_t x = 0, y = 0;
                const bool ra = a.take(req, x);
                const bool rb = m.take(req, y);
                CHECK(ra == rb);
                if (ra && rb) {
                    CHECK(x == y);
                    for (uint32_t u = (x - 0x10000) / 64; u < (x - 0x10000 + req) / 64; ++u)
                        is_free[u] = false;
                }
            }
            CHECK(a.check());
            CHECK(a.size() == m.blocks.size());
            if (a.size() != m.blocks.size()) return;
            uint64_t bytes = 0;
            for (auto& b : m.blocks) bytes += b.capacity;
            CHECK(a.bytes() == bytes);
        }
    }
}

static void test_bulk_equals_single() {
    std::mt19937 rng(7);
    for (int round = 0; round < 50; ++round) {
        std::vector<da::FreeArena::Block> blocks;
        for (uint32_t u = 0; u < 200; ++u)
            if (rng() % 2) blocks.push_back({0x20000 + u * 64, 64});
        std::shuffle(blocks.begin(), blocks.end(), rng);
        da::FreeArena one, bulk;
        for (auto b : blocks) one.add(b.address, b.capacity);
        auto copy = blocks;
        // pre-existing neighbour
        one.add(0x1F000, 0x1000); bulk.add(0x1F000, 0x1000);
        bulk.add_bulk(copy);
        CHECK(one.check() && bulk.check());
        CHECK(one.size() == bulk.size() && one.bytes() == bulk.bytes() &&
              one.largest() == bulk.largest());
    }
}

static void test_bound_ranges_match_naive() {
    std::mt19937 rng(99);
    constexpr uint32_t kExtent = 0x1000;
    for (int round = 0; round < 200; ++round) {
        da::BoundRanges r(kExtent);
        std::vector<uint32_t> ptrs;
        const int n = rng() % 6;
        for (int i = 0; i < n; ++i) {
            const uint32_t p = rng() % 4 == 0 ? 0 : 0x30000 + (rng() % 64) * 0x400;
            ptrs.push_back(p);
            r.add(p);
        }
        for (int q = 0; q < 50; ++q) {
            const uint32_t address = 0x2F000 + (rng() % 80) * 0x400;
            const uint32_t capacity = rng() % 5 == 0 ? 0 : (1 + rng() % 8) * 0x200;
            bool naive = false;
            for (uint32_t p : ptrs)
                naive |= capacity != 0 && p != 0 && uint64_t{p} < uint64_t{address} + capacity &&
                         uint64_t{address} < uint64_t{p} + kExtent;
            CHECK(r.bound(address, capacity) == naive);
        }
    }
    da::BoundRanges empty(kExtent);
    CHECK(!empty.bound(0x1000, 0x100));
    da::BoundRanges high(kExtent);
    high.add(0xFFFFF000u);
    CHECK(high.bound(0xFFFFE800u, 0x1000));   // 64-bit arithmetic near 4 GiB
    CHECK(!high.bound(0x1000, 0x100));
}

int main() {
    test_merge_basic();
    test_take_split_and_tail();
    test_random_against_model();
    test_bulk_equals_single();
    test_bound_ranges_match_naive();
    if (g_fail == 0) std::printf("dl_arena_test OK\n");
    return g_fail == 0 ? 0 : 1;
}

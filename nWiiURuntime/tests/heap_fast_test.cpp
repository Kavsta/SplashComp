// heapscan NWIIU_HEAP_FAST: the chunked expanded-heap allocator must give the
// reference allocator's results exactly: returned addresses, resize results,
// faults, allocatable / total-free queries and the guest heap image byte for
// byte (block headers, list heads, free-list order), in every mirror mode.
// Synthetic heaps and randomized operation sequences only.
#include "runtime/cafe_abi.h"
#include "runtime/cafe_coreinit.h"
#include "runtime/execution_image.h"
#include "runtime/heap_chunks.h"
#include "test_support.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <vector>

namespace nwii::runtime {
// Internal state the reference and the fast allocator must share exactly: the
// header shadow (decides skipped writes later) and the pending dirty set.
struct CafeCoreinitTestAccess {
    static std::vector<std::pair<uint32_t, std::array<uint32_t, 5>>> shadow(
        const CafeCoreinit& c, uint32_t heap) {
        std::vector<std::pair<uint32_t, std::array<uint32_t, 5>>> out;
        const auto& h = c.expanded_heaps_.at(heap);
        for (const auto& [k, r] : h.mirror_shadow)
            out.push_back({k, {r.attribs, r.data_size, r.prev, r.next, r.tag}});
        std::sort(out.begin(), out.end());
        return out;
    }
    static size_t dirty(const CafeCoreinit& c, uint32_t heap) {
        return c.expanded_heaps_.at(heap).mirror_dirty.size();
    }
    static bool fast(const CafeCoreinit& c, uint32_t heap) {
        return c.expanded_heaps_.at(heap).fast != nullptr;
    }
};
} // namespace nwii::runtime

namespace {
using nwii::runtime::CafeCoreinitTestAccess;
using nwii::runtime::CafeCoreinit;
using nwii::runtime::ExecutionImage;
namespace abi = nwii::runtime::abi;

constexpr uint32_t kPc = 0x02000000;
constexpr uint32_t kTop = 0xFFFF0000;  // a heap near the top of the address space

std::unique_ptr<ExecutionImage> make_image() {
    auto image = std::make_unique<ExecutionImage>();
    image->stack_base = 0x4FF00000;
    image->stack_top = 0x50000000;
    constexpr std::array<uint8_t, 4> nop{0x60, 0, 0, 0};
    image->memory.map(kPc, nop.size(), {true, false, true}, nop);
    image->memory.map(kTop, 0x10000, {true, true, false});
    return image;
}

struct Side {
    std::unique_ptr<ExecutionImage> image;
    std::unique_ptr<CafeCoreinit> core;
    int fast;
};

Side make_side(int fast) {
    Side s{make_image(), nullptr, fast};
    CafeCoreinit::set_heap_fast(fast);
    s.core = std::make_unique<CafeCoreinit>(*s.image);
    return s;
}

std::vector<uint8_t> image_bytes(Side& s, uint32_t from, uint32_t size) {
    std::vector<uint8_t> out(size);
    s.image->memory.read_bytes(from, std::span<uint8_t>(out.data(), size), kPc);
    return out;
}

// Runs fn on both sides (each under its own mode); returns {result, faulted}.
template <typename Fn>
std::array<std::pair<uint32_t, bool>, 2> both(Side& a, Side& b, Fn fn) {
    std::array<std::pair<uint32_t, bool>, 2> out{};
    Side* sides[2] = {&a, &b};
    for (int i = 0; i < 2; ++i) {
        CafeCoreinit::set_heap_fast(sides[i]->fast);
        try {
            out[i] = {fn(*sides[i]->core), false};
        } catch (const std::exception&) {
            out[i] = {0, true};
        }
    }
    return out;
}

struct Config {
    uint32_t base;
    uint32_t size;
    int delta;        // NWIIU_HEAP_MIRROR_DELTA
    bool incremental; // !NWIIU_HEAP_MIRROR_FULL
    uint32_t ops;
    uint32_t seed;
};

void run_sequence(const Config& cfg) {
    CafeCoreinit::set_delta_mirror(cfg.delta);
    CafeCoreinit::set_incremental_mirror(cfg.incremental);
    Side ref = make_side(0);
    Side fast = make_side(1);
    std::mt19937 rng(cfg.seed);
    const std::string what = "seed " + std::to_string(cfg.seed) + " delta " +
                             std::to_string(cfg.delta) + " incremental " +
                             std::to_string(cfg.incremental) + ": ";

    auto created = both(ref, fast, [&](CafeCoreinit& c) {
        return c.create_expanded_heap(cfg.base, cfg.size, 0, kPc);
    });
    test::require(created[0] == created[1] && created[0].first != 0,
                  what + "create gives the same handle");
    const uint32_t heap = created[0].first;
    test::require(!CafeCoreinitTestAccess::fast(*ref.core, heap) &&
                      CafeCoreinitTestAccess::fast(*fast.core, heap),
                  what + "reference heap on the old lists, fast heap on chunks");
    std::vector<uint32_t> live;
    const int32_t aligns[] = {4, 8, 16, 32, 64, 256, 2048, -4, -8, -64, -256, 0, 0x2000, -0x1000};
    uint64_t allocs = 0, frees = 0, resizes = 0, nulls = 0;
    for (uint32_t op = 0; op < cfg.ops; ++op) {
        const uint32_t kind = rng() % 100;
        if (kind < 55 || live.empty()) {
            // Mostly small blocks, some large, some zero; size classes keep
            // the free list fragmented like a game heap.
            uint32_t size;
            const uint32_t r = rng() % 100;
            if (r < 60) size = 1 + rng() % 96;
            else if (r < 85) size = 96 + rng() % 1024;
            else if (r < 97) size = 1024 + rng() % (cfg.size / 16);
            else size = r == 97 ? 0 : cfg.size;  // zero / impossible
            const int32_t align = aligns[rng() % std::size(aligns)];
            auto res = both(ref, fast, [&](CafeCoreinit& c) {
                return c.allocate_expanded(heap, size, align, kPc);
            });
            test::require(res[0] == res[1],
                          what + "alloc returns the same address (op " +
                              std::to_string(op) + ")");
            if (!res[0].second && res[0].first != 0) {
                live.push_back(res[0].first);
                ++allocs;
            } else {
                ++nulls;
            }
        } else if (kind < 92) {
            const size_t i = rng() % live.size();
            const uint32_t address = live[i];
            auto res = both(ref, fast, [&](CafeCoreinit& c) {
                c.free_expanded(heap, address, kPc);
                return 0u;
            });
            test::require(res[0] == res[1], what + "free behaves the same");
            live[i] = live.back();
            live.pop_back();
            ++frees;
        } else if (kind < 98) {
            const size_t i = rng() % live.size();
            const uint32_t address = live[i];
            const uint32_t new_size = rng() % 3 == 0 ? rng() % 8 : 1 + rng() % 2048;
            auto res = both(ref, fast, [&](CafeCoreinit& c) {
                return c.resize_expanded(heap, address, new_size, kPc);
            });
            test::require(res[0] == res[1], what + "resize returns the same size");
            ++resizes;
        } else {
            // Invalid free (not an allocation start): both fault.
            const uint32_t address = live.empty() ? heap : live[rng() % live.size()] + 4;
            auto res = both(ref, fast, [&](CafeCoreinit& c) {
                c.free_expanded(heap, address, kPc);
                return 0u;
            });
            test::require(res[0] == res[1] && res[0].second,
                          what + "invalid free faults on both");
        }
        if (op % 61 == 0) {
            for (int32_t a : {4, 64, -4, 4096}) {
                auto q = both(ref, fast, [&](CafeCoreinit& c) {
                    return c.expanded_allocatable(heap, a, kPc);
                });
                test::require(q[0] == q[1], what + "allocatable matches");
            }
            auto t = both(ref, fast, [&](CafeCoreinit& c) {
                return c.expanded_total_free(heap, kPc);
            });
            test::require(t[0] == t[1], what + "total free matches");
        }
        if (op % 13 == 0) {
            test::require(CafeCoreinitTestAccess::shadow(*ref.core, heap) ==
                                  CafeCoreinitTestAccess::shadow(*fast.core, heap) &&
                              CafeCoreinitTestAccess::dirty(*ref.core, heap) ==
                                  CafeCoreinitTestAccess::dirty(*fast.core, heap),
                          what + "header shadow and dirty set identical (op " +
                              std::to_string(op) + ")");
        }
        if (op % 97 == 0 || op + 1 == cfg.ops) {
            test::require(image_bytes(ref, heap, cfg.size - (heap - cfg.base)) ==
                              image_bytes(fast, heap, cfg.size - (heap - cfg.base)),
                          what + "guest heap image identical (op " +
                              std::to_string(op) + ")");
        }
    }
    test::require(allocs > cfg.ops / 4 && frees > cfg.ops / 8 && resizes > 0 && nulls > 0,
                  what + "sequence exercised alloc, free, resize and failures");
    auto d = both(ref, fast, [&](CafeCoreinit& c) { return c.destroy_expanded_heap(heap, kPc); });
    test::require(d[0] == d[1], what + "destroy matches");
    test::require(image_bytes(ref, cfg.base, cfg.size) == image_bytes(fast, cfg.base, cfg.size),
                  what + "image identical after destroy");
}

// Guest scribbles over a header between operations: the shadow rule (skip a
// header write that equals the last one written) must act the same.
void test_guest_scribble() {
    CafeCoreinit::set_delta_mirror(1);
    CafeCoreinit::set_incremental_mirror(true);
    Side ref = make_side(0);
    Side fast = make_side(1);
    const uint32_t base = 0x20000000;
    auto h = both(ref, fast, [&](CafeCoreinit& c) { return c.create_expanded_heap(base, 0x10000, 0, kPc); });
    const uint32_t heap = h[0].first;
    std::vector<uint32_t> blocks;
    for (int i = 0; i < 12; ++i) {
        auto r = both(ref, fast, [&](CafeCoreinit& c) { return c.allocate_expanded(heap, 0x40, 4, kPc); });
        test::require(r[0] == r[1], "scribble: alloc");
        blocks.push_back(r[0].first);
    }
    for (int round = 0; round < 6; ++round) {
        // Corrupt the data-size field of every block header on both sides.
        for (uint32_t b : blocks) {
            ref.image->memory.write32(b - abi::kExpandedBlockSize + 4, 0xDEAD0000u + round, kPc);
            fast.image->memory.write32(b - abi::kExpandedBlockSize + 4, 0xDEAD0000u + round, kPc);
        }
        const uint32_t victim = blocks[(round * 5) % blocks.size()];
        auto r = both(ref, fast, [&](CafeCoreinit& c) {
            c.free_expanded(heap, victim, kPc);
            return c.allocate_expanded(heap, 0x40, round % 2 ? -4 : 4, kPc);
        });
        test::require(r[0] == r[1], "scribble: free + alloc");
        blocks[(round * 5) % blocks.size()] = r[0].first;
        test::require(image_bytes(ref, base, 0x10000) == image_bytes(fast, base, 0x10000),
                      "scribble: identical image incl. skipped header writes");
    }
}

// A heap ending at the top of the address space: the reference faults in
// align_up while scanning; the chunk skip must not hide that.
void test_top_of_address_space() {
    for (int delta : {0, 1}) {
        CafeCoreinit::set_delta_mirror(delta);
        CafeCoreinit::set_incremental_mirror(true);
        Side ref = make_side(0);
        Side fast = make_side(1);
        auto h = both(ref, fast, [&](CafeCoreinit& c) {
            return c.create_expanded_heap(kTop, 0xFFFC, 0, kPc);
        });
        test::require(h[0] == h[1] && h[0].first != 0, "top heap created");
        const uint32_t heap = h[0].first;
        std::mt19937 rng(77 + delta);
        std::vector<uint32_t> live;
        uint32_t faults = 0;
        for (int op = 0; op < 3000; ++op) {
            if (rng() % 3 != 0 || live.empty()) {
                const uint32_t size = 1 + rng() % 200;
                const int32_t align = (rng() % 4 == 0) ? 0x10000 : (rng() % 2 ? 16 : -16);
                auto r = both(ref, fast, [&](CafeCoreinit& c) {
                    return c.allocate_expanded(heap, size, align, kPc);
                });
                test::require(r[0] == r[1], "top heap: same result or same fault");
                faults += r[0].second;
                if (!r[0].second && r[0].first) live.push_back(r[0].first);
            } else {
                const size_t i = rng() % live.size();
                auto r = both(ref, fast, [&](CafeCoreinit& c) {
                    c.free_expanded(heap, live[i], kPc);
                    return 0u;
                });
                test::require(r[0] == r[1], "top heap: free");
                live[i] = live.back();
                live.pop_back();
            }
        }
        test::require(faults > 0, "top heap: the overflow fault was exercised");
        test::require(image_bytes(ref, kTop, 0xFFFC) == image_bytes(fast, kTop, 0xFFFC),
                      "top heap: identical image");
    }
}

struct IntTraits {
    static uint32_t key(const std::pair<uint32_t, uint32_t>& p) { return p.first; }
    static uint32_t size(const std::pair<uint32_t, uint32_t>& p) { return p.second; }
};

// The container on its own: random inserts / erases / replaces against a
// sorted vector; invariants (order, cached first key, chunk maximum) and the
// scans' first / last fit.
void test_sorted_chunks() {
    using Chunks = nwii::runtime::SortedChunks<std::pair<uint32_t, uint32_t>, IntTraits, true, 32>;
    Chunks c;
    std::vector<std::pair<uint32_t, uint32_t>> v;
    std::mt19937 rng(5);
    auto pos_of = [&](size_t index) {
        auto p = c.first();
        for (size_t i = 0; i < index; ++i) c.next(p);
        return p;
    };
    for (int op = 0; op < 20000; ++op) {
        const uint32_t r = rng() % 10;
        if (r < 5 || v.empty()) {
            const uint32_t key = rng() % 100000;
            auto it = std::lower_bound(v.begin(), v.end(), key,
                                       [](const auto& e, uint32_t k) { return e.first < k; });
            if (it != v.end() && it->first == key) continue;
            const uint32_t size = rng() % 1000;
            const size_t index = static_cast<size_t>(it - v.begin());
            v.insert(it, {key, size});
            auto p = c.lower_bound(key);
            const auto placed = c.insert(p, {key, size});
            test::require(c.at(placed).first == key, "insert returns the new element");
            test::require(c.at(pos_of(index)).first == key, "insert keeps order");
        } else if (r < 8) {
            const size_t index = rng() % v.size();
            c.erase(c.find(v[index].first));
            v.erase(v.begin() + static_cast<std::ptrdiff_t>(index));
        } else {
            const size_t index = rng() % v.size();
            v[index].second = rng() % 1000;
            c.replace(c.find(v[index].first), v[index]);
        }
        test::require(c.check() && c.size() == v.size(), "chunk invariants hold");
        if (op % 50 == 0) {
            const uint32_t need = rng() % 1000;
            auto fwd = c.scan_forward(need, [](uint32_t) { return false; },
                                      [&](const auto& e) { return e.second >= need; });
            auto bwd = c.scan_backward(need, [&](const auto& e) { return e.second >= need; });
            auto f = std::find_if(v.begin(), v.end(), [&](const auto& e) { return e.second >= need; });
            auto b = std::find_if(v.rbegin(), v.rend(), [&](const auto& e) { return e.second >= need; });
            test::require(f == v.end() ? c.is_end(fwd) : c.at(fwd) == *f, "forward first fit");
            test::require(b == v.rend() ? c.is_end(bwd) : c.at(bwd) == *b, "backward last fit");
            // Ascending exact finds with a cursor, hits and misses.
            Chunks::Pos cur{};
            bool have = false;
            uint32_t k = 0;
            for (int i = 0; i < 40; ++i) {
                k += rng() % 5000;
                const auto p = c.find_ascending(cur, have, k);
                const bool hit = std::binary_search(v.begin(), v.end(), std::pair<uint32_t, uint32_t>{k, 0},
                                                    [](const auto& x, const auto& y) { return x.first < y.first; });
                test::require(hit ? (!c.is_end(p) && c.at(p).first == k) : c.is_end(p),
                              "find_ascending exact");
            }
        }
    }
}
} // namespace

int main() {
    test_sorted_chunks();
    uint32_t seed = 1;
    for (int delta : {1, 0}) {
        for (bool incremental : {true, false}) {
            run_sequence({0x20000000, 0x40000, delta, incremental, 4000, seed++});
            run_sequence({0x20100003, 0x200000, delta, incremental, 6000, seed++});
        }
    }
    // Longer fragmented run in the profile's mode (delta + incremental).
    run_sequence({0x21000000, 0x800000, 1, true, 30000, 99});
    test_guest_scribble();
    test_top_of_address_space();
    // hitch2 NWIIU_HEAP_FREE_FAST: the single-search free path against the
    // reference (results + guest heap image, same sequences, other seeds).
    CafeCoreinit::set_heap_free_fast(1);
    for (int delta : {1, 0}) {
        for (bool incremental : {true, false}) {
            run_sequence({0x20000000, 0x40000, delta, incremental, 4000, seed++});
            run_sequence({0x20100003, 0x200000, delta, incremental, 6000, seed++});
        }
    }
    run_sequence({0x21000000, 0x800000, 1, true, 30000, 199});
    run_sequence({0x21000000, 0x10000, 1, true, 30000, 201});  // tiny heap: constant merging
    test_guest_scribble();
    CafeCoreinit::set_heap_free_fast(-1);
    CafeCoreinit::set_heap_fast(-1);
    CafeCoreinit::set_delta_mirror(-1);
    std::puts("heap_fast_test OK");
    return 0;
}

// pm22 NWIIU_HEAP_MIRROR_DEFER: a run of MEMFreeToExpHeap writes the free-block
// headers once at the end of the run. Against the same fast allocator with the
// mirror per free (defer off): every result, both lists and the used-block
// headers / allocation bytes stay identical at every step; at every flush point
// (alloc / resize / destroy / a free in a later swap / a mode change / a fault /
// an explicit flush) the whole guest heap image and the header shadow are
// identical; between the frees of a run the only differing bytes are inside
// free blocks. Mutants: a pending header consumed by a later alloc, a guest
// read of a pending free header, interleaved alloc / free, guest scribbles,
// swap changes, invalid frees. Synthetic heaps only.
#include "runtime/cafe_abi.h"
#include "runtime/cafe_coreinit.h"
#include "runtime/execution_image.h"
#include "runtime/heap_oplog.h"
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
struct CafeCoreinitTestAccess {
    static std::vector<std::pair<uint32_t, std::array<uint32_t, 5>>> shadow(
        const CafeCoreinit& c, uint32_t heap) {
        std::vector<std::pair<uint32_t, std::array<uint32_t, 5>>> out;
        for (const auto& [k, r] : c.expanded_heaps_.at(heap).mirror_shadow)
            out.push_back({k, {r.attribs, r.data_size, r.prev, r.next, r.tag}});
        std::sort(out.begin(), out.end());
        return out;
    }
    static std::vector<std::pair<uint32_t, uint32_t>> free_list(const CafeCoreinit& c, uint32_t heap) {
        std::vector<std::pair<uint32_t, uint32_t>> out;
        c.expanded_heaps_.at(heap).fast->free.for_each(
            [&](const auto& b) { out.push_back({b.address, b.size}); });
        return out;
    }
    static std::vector<std::array<uint32_t, 4>> used_list(const CafeCoreinit& c, uint32_t heap) {
        std::vector<std::array<uint32_t, 4>> out;
        c.expanded_heaps_.at(heap).fast->used.for_each([&](const auto& r) {
            out.push_back({r.key, r.a.raw_address, r.a.raw_size, r.a.size});
        });
        return out;
    }
    static uint32_t pending_run(const CafeCoreinit& c, uint32_t heap) {
        return c.expanded_heaps_.at(heap).defer_run;
    }
    static bool walking(const CafeCoreinit& c, uint32_t heap) {
        return c.expanded_heaps_.at(heap).defer_walk;
    }
};
} // namespace nwii::runtime

namespace {
using nwii::runtime::CafeCoreinit;
using nwii::runtime::CafeCoreinitTestAccess;
using nwii::runtime::ExecutionImage;
namespace abi = nwii::runtime::abi;
namespace oplog = nwii::runtime::oplog;

constexpr uint32_t kPc = 0x02000000;
constexpr uint32_t kHeader = abi::kExpandedBlockTagOffset + 2;  // bytes the mirror writes

std::unique_ptr<ExecutionImage> make_image() {
    auto image = std::make_unique<ExecutionImage>();
    image->stack_base = 0x4FF00000;
    image->stack_top = 0x50000000;
    constexpr std::array<uint8_t, 4> nop{0x60, 0, 0, 0};
    image->memory.map(kPc, nop.size(), {true, false, true}, nop);
    return image;
}

// Side 0: fast heap, mirror per free. Side 1: fast heap, deferred mirror.
struct Pair {
    std::unique_ptr<ExecutionImage> img[2];
    std::unique_ptr<CafeCoreinit> core[2];
    int defer;
    uint32_t heap{}, base{}, size{};
};

Pair make_pair(int defer) {
    Pair p{{make_image(), make_image()}, {}, defer};
    CafeCoreinit::set_heap_fast(1);
    for (int i = 0; i < 2; ++i) p.core[i] = std::make_unique<CafeCoreinit>(*p.img[i]);
    return p;
}

// Runs fn on both sides (each under its own mode); returns {result, faulted}.
template <typename Fn>
std::array<std::pair<uint32_t, bool>, 2> both(Pair& p, Fn fn) {
    std::array<std::pair<uint32_t, bool>, 2> out{};
    for (int i = 0; i < 2; ++i) {
        CafeCoreinit::set_heap_fast(1);
        CafeCoreinit::set_heap_mirror_defer(i == 0 ? 0 : p.defer);
        try {
            out[i] = {fn(*p.core[i]), false};
        } catch (const std::exception&) {
            out[i] = {0, true};
        }
    }
    CafeCoreinit::set_heap_mirror_defer(0);
    return out;
}

std::vector<uint8_t> bytes(Pair& p, int side, uint32_t from, uint32_t size) {
    std::vector<uint8_t> out(size);
    p.img[side]->memory.read_bytes(from, std::span<uint8_t>(out.data(), size), kPc);
    return out;
}

bool image_same(Pair& p) {
    return bytes(p, 0, p.base, p.size) == bytes(p, 1, p.base, p.size);
}

bool shadow_same(Pair& p) {
    return CafeCoreinitTestAccess::shadow(*p.core[0], p.heap) ==
           CafeCoreinitTestAccess::shadow(*p.core[1], p.heap);
}

bool lists_same(Pair& p) {
    return CafeCoreinitTestAccess::free_list(*p.core[0], p.heap) ==
               CafeCoreinitTestAccess::free_list(*p.core[1], p.heap) &&
           CafeCoreinitTestAccess::used_list(*p.core[0], p.heap) ==
               CafeCoreinitTestAccess::used_list(*p.core[1], p.heap);
}

// Differing bytes: total, and how many lie outside every free block (must be 0)
// or inside an allocation's data / a used header (must be 0, implied).
struct Diff {
    uint64_t total{}, outside_free{}, in_free_header{};
};
Diff diff(Pair& p) {
    const auto a = bytes(p, 0, p.base, p.size);
    const auto b = bytes(p, 1, p.base, p.size);
    const auto free = CafeCoreinitTestAccess::free_list(*p.core[0], p.heap);
    Diff d;
    for (uint32_t i = 0; i < p.size; ++i) {
        if (a[i] == b[i]) continue;
        ++d.total;
        const uint32_t addr = p.base + i;
        auto it = std::upper_bound(free.begin(), free.end(), std::pair<uint32_t, uint32_t>{addr, ~0u});
        bool in = false;
        if (it != free.begin()) {
            --it;
            in = addr < it->first + it->second;
            if (in && addr < it->first + kHeader) ++d.in_free_header;
        }
        if (!in) ++d.outside_free;
    }
    return d;
}

// Used-block headers and allocation bytes: identical at every step.
bool used_side_same(Pair& p) {
    for (const auto& u : CafeCoreinitTestAccess::used_list(*p.core[0], p.heap)) {
        const uint32_t from = u[1];  // raw start (header incl. alignment padding)
        if (bytes(p, 0, from, u[2]) != bytes(p, 1, from, u[2])) return false;
    }
    return true;
}

// Heaps live in MEM2, which CafeCoreinit maps.
void create(Pair& p, uint32_t base, uint32_t size) {
    p.base = base;
    p.size = size;
    auto h = both(p, [&](CafeCoreinit& c) { return c.create_expanded_heap(base, size, 0, kPc); });
    test::require(h[0] == h[1] && h[0].first != 0, "create gives the same handle");
    p.heap = h[0].first;
}

uint64_t g_flush_checks = 0, g_mid_checks = 0;

uint32_t alloc(Pair& p, uint32_t size, int32_t align, const std::string& what, bool full = true) {
    auto r = both(p, [&](CafeCoreinit& c) { return c.allocate_expanded(p.heap, size, align, kPc); });
    test::require(r[0] == r[1], what + ": alloc returns the same address");
    if (full) {
        ++g_flush_checks;
        test::require(image_same(p) && shadow_same(p) && lists_same(p),
                      what + ": identical image, shadow and lists after an alloc (flush point)");
    }
    return r[0].second ? 0 : r[0].first;
}

void free_one(Pair& p, uint32_t address, const std::string& what, bool full = true) {
    auto r = both(p, [&](CafeCoreinit& c) {
        c.free_expanded(p.heap, address, kPc);
        return 0u;
    });
    test::require(r[0] == r[1], what + ": free behaves the same");
    test::require(lists_same(p), what + ": same lists after a deferred free");
    if (full) {
        ++g_mid_checks;
        test::require(used_side_same(p), what + ": used headers and allocation bytes identical mid-run");
        const Diff d = diff(p);
        test::require(d.outside_free == 0, what + ": mid-run differences only inside free blocks");
    }
}

void configure() {
    CafeCoreinit::set_delta_mirror(1);
    CafeCoreinit::set_incremental_mirror(true);
    CafeCoreinit::set_heap_free_fast(-1);
}

// Randomized: allocs, single frees, runs of frees (random / ascending /
// descending / adjacent), resizes, swap changes, explicit flushes.
void test_random(int defer, uint32_t seed, uint32_t heap_size, int ops) {
    configure();
    Pair p = make_pair(defer);
    const uint32_t base = 0x30000000 + (seed & 7) * 4;  // also unaligned bases
    create(p, base, heap_size);
    std::mt19937 rng(seed);
    const std::string what = "random defer " + std::to_string(defer) + " seed " + std::to_string(seed);
    std::vector<uint32_t> live;
    uint32_t swap = 100;
    oplog::set_swap(swap);
    uint64_t frees = 0, runs = 0, mid_diff_points = 0;
    for (int op = 0; op < ops; ++op) {
        const uint32_t k = rng() % 100;
        if (k < 50 || live.size() < 4) {
            const uint32_t r = rng() % 100;
            const uint32_t size = r < 70 ? 1 + rng() % 120 : (r < 95 ? 120 + rng() % 2048 : rng() % 16384);
            const int32_t aligns[] = {4, 8, 16, 64, 256, -4, -16, -128};
            const uint32_t a = alloc(p, size, aligns[rng() % std::size(aligns)], what,
                                     heap_size <= 0x40000 || rng() % 4 == 0);
            if (a != 0) live.push_back(a);
        } else if (k < 85) {
            // A run of frees in one of four orders.
            const uint32_t n = 1 + rng() % std::min<size_t>(live.size(), k < 60 ? 3 : 64);
            const uint32_t order = rng() % 4;
            std::vector<uint32_t> victims;
            if (order == 0) {
                for (uint32_t i = 0; i < n; ++i) {
                    const size_t j = rng() % live.size();
                    victims.push_back(live[j]);
                    live[j] = live.back();
                    live.pop_back();
                }
            } else {
                std::sort(live.begin(), live.end());
                const size_t start = rng() % (live.size() - n + 1);
                victims.assign(live.begin() + static_cast<std::ptrdiff_t>(start),
                               live.begin() + static_cast<std::ptrdiff_t>(start + n));
                live.erase(live.begin() + static_cast<std::ptrdiff_t>(start),
                           live.begin() + static_cast<std::ptrdiff_t>(start + n));
                if (order == 2) std::reverse(victims.begin(), victims.end());
                if (order == 3) std::shuffle(victims.begin(), victims.end(), rng);
            }
            for (size_t i = 0; i < victims.size(); ++i) {
                if (rng() % 97 == 0) oplog::set_swap(++swap);  // a swap ends the run
                free_one(p, victims[i], what, i + 1 == victims.size() || rng() % 16 == 0);
                ++frees;
            }
            ++runs;
            if (diff(p).total != 0) ++mid_diff_points;
        } else if (k < 93) {
            const size_t j = rng() % live.size();
            const uint32_t ns = rng() % 3 == 0 ? rng() % 8 : 1 + rng() % 1024;
            auto r = both(p, [&](CafeCoreinit& c) { return c.resize_expanded(p.heap, live[j], ns, kPc); });
            test::require(r[0] == r[1], what + ": resize returns the same size");
            ++g_flush_checks;
            test::require(image_same(p) && shadow_same(p), what + ": identical after a resize (flush point)");
        } else if (k < 97) {
            // Queries read the host lists; a pending run does not change them.
            for (int32_t a : {4, 64, -4}) {
                auto q = both(p, [&](CafeCoreinit& c) { return c.expanded_allocatable(p.heap, a, kPc); });
                test::require(q[0] == q[1], what + ": allocatable matches mid-run");
            }
            auto t = both(p, [&](CafeCoreinit& c) { return c.expanded_total_free(p.heap, kPc); });
            test::require(t[0] == t[1], what + ": total free matches mid-run");
        } else {
            p.core[1]->flush_deferred_heap_mirrors(kPc);
            test::require(image_same(p) && shadow_same(p), what + ": identical after an explicit flush");
        }
    }
    test::require(frees > static_cast<uint64_t>(ops) / 4 && runs > 50,
                  what + ": the sequence exercised runs of frees");
    if (defer != 0) {
        test::require(mid_diff_points > 0, what + ": deferral is real (some runs leave stale free headers)");
    }
    auto d = both(p, [&](CafeCoreinit& c) { return c.destroy_expanded_heap(p.heap, kPc); });
    test::require(d[0] == d[1], what + ": destroy matches");
    test::require(image_same(p), what + ": identical image after destroy (flush point)");
}

// Mutant 1: a pending header consumed by a later alloc. A descending run builds
// one free block whose header moves down with every free (each intermediate
// header is merged away); the alloc right after splits exactly that block.
void test_pending_header_consumed_by_alloc(int defer) {
    configure();
    Pair p = make_pair(defer);
    create(p, 0x31000000, 0x20000);
    const std::string what = "consumed-by-alloc defer " + std::to_string(defer);
    std::vector<uint32_t> blocks;
    for (int i = 0; i < 40; ++i) blocks.push_back(alloc(p, 0x40, 4, what));
    const uint32_t guard = alloc(p, 0x40, 4, what);  // keeps the run's block apart from the tail
    (void)guard;
    oplog::set_swap(7);
    for (int i = 39; i >= 0; --i) free_one(p, blocks[static_cast<size_t>(i)], what);
    const Diff mid = diff(p);
    test::require(mid.total != 0 && mid.outside_free == 0 && mid.in_free_header == mid.total,
                  what + ": before the alloc only free-header bytes are stale");
    test::require(CafeCoreinitTestAccess::pending_run(*p.core[1], p.heap) == 40, what + ": 40 frees pending");
    // The alloc lands in the run's block (first fit from the bottom).
    const uint32_t a = alloc(p, 0x80, 4, what);
    test::require(a == blocks[0], what + ": the alloc reuses the run's block");
    test::require(CafeCoreinitTestAccess::pending_run(*p.core[1], p.heap) == 0, what + ": the alloc flushed");
}

// Mutant 2: a guest load of a pending free-block header (inside free memory).
// The guest-visible API never exposes it; a raw read does see the stale bytes
// (mode 3: the poison), and only there; an explicit flush restores the
// reference bytes.
void test_guest_read_of_pending_header(int defer) {
    configure();
    Pair p = make_pair(defer);
    create(p, 0x32000000, 0x10000);
    const std::string what = "guest-read defer " + std::to_string(defer);
    std::vector<uint32_t> blocks;
    for (int i = 0; i < 8; ++i) blocks.push_back(alloc(p, 0x20, 4, what));
    alloc(p, 0x20, 4, what);
    oplog::set_swap(9);
    // Ascending: blocks[1..6] merge into blocks[0]'s free block, which keeps
    // its address and grows: its size field is the pending header field.
    for (int i = 0; i < 7; ++i) free_one(p, blocks[static_cast<size_t>(i)], what);
    const uint32_t header = blocks[0] - abi::kExpandedBlockSize;
    const auto ref = bytes(p, 0, header, kHeader);
    const auto got = bytes(p, 1, header, kHeader);
    test::require(ref != got, what + ": the raw guest read of the pending header differs (stale)");
    if (defer == 3) {
        test::require(got[0] == 0xD0 && got[16] == 0x58, what + ": poison mode shows the poison pattern");
    }
    // Through the API the guest sees the reference values.
    auto t = both(p, [&](CafeCoreinit& c) { return c.expanded_total_free(p.heap, kPc); });
    test::require(t[0] == t[1], what + ": total free identical while pending");
    auto q = both(p, [&](CafeCoreinit& c) { return c.expanded_allocatable(p.heap, 4, kPc); });
    test::require(q[0] == q[1], what + ": allocatable identical while pending");
    const Diff d = diff(p);
    test::require(d.outside_free == 0 && d.in_free_header == d.total,
                  what + ": every stale byte is a free-block header byte");
    p.core[1]->flush_deferred_heap_mirrors(kPc);
    test::require(bytes(p, 1, header, kHeader) == ref && image_same(p) && shadow_same(p),
                  what + ": an explicit flush gives the reference bytes");
    const auto st = CafeCoreinit::heap_mirror_defer_stats();
    test::require(st.violations == 0, what + ": check mode found no pending range outside a free block");
}

// Mutant 3: interleaved alloc / free in one region: every alloc flushes, every
// free starts a new run; the image is identical after each alloc.
void test_interleaved(int defer) {
    configure();
    Pair p = make_pair(defer);
    create(p, 0x33000000, 0x8000);
    const std::string what = "interleaved defer " + std::to_string(defer);
    std::vector<uint32_t> live;
    for (int i = 0; i < 30; ++i) live.push_back(alloc(p, 0x30 + 4 * (i % 5), i % 3 ? 4 : -4, what));
    std::mt19937 rng(3);
    for (int round = 0; round < 400; ++round) {
        const size_t j = rng() % live.size();
        free_one(p, live[j], what);
        live[j] = alloc(p, 0x10 + rng() % 0x60, rng() % 2 ? 4 : -8, what);
        if (live[j] == 0) live[j] = alloc(p, 4, 4, what);
    }
}

// Guest scribbles over used headers (and their data) mid-run: used headers are
// never deferred, so the shadow rule acts the same on both sides.
void test_scribble(int defer) {
    configure();
    Pair p = make_pair(defer);
    create(p, 0x34000000, 0x10000);
    const std::string what = "scribble defer " + std::to_string(defer);
    std::vector<uint32_t> blocks;
    for (int i = 0; i < 16; ++i) blocks.push_back(alloc(p, 0x40, 4, what));
    for (int round = 0; round < 4; ++round) {
        for (uint32_t b : blocks) {
            if (b == 0) continue;
            for (int i = 0; i < 2; ++i) {
                p.img[i]->memory.write32(b - abi::kExpandedBlockSize + 4, 0xDEAD0000u + round, kPc);
                p.img[i]->memory.write32(b, 0x12340000u + round, kPc);
            }
        }
        free_one(p, blocks[static_cast<size_t>(round * 3)], what);
        free_one(p, blocks[static_cast<size_t>(round * 3 + 1)], what);
        blocks[static_cast<size_t>(round * 3)] = 0;
        blocks[static_cast<size_t>(round * 3 + 1)] = 0;
        alloc(p, 0x40, round % 2 ? -4 : 4, what);
    }
}

// Ends of a run other than an alloc: a free in a later swap, resize, invalid
// free (fault), destroy, a mode change.
void test_run_ends(int defer) {
    configure();
    const std::string what = "run-ends defer " + std::to_string(defer);
    {
        Pair p = make_pair(defer);
        create(p, 0x35000000, 0x10000);
        std::vector<uint32_t> b;
        for (int i = 0; i < 12; ++i) b.push_back(alloc(p, 0x40, 4, what));
        oplog::set_swap(20);
        for (int i = 0; i < 5; ++i) free_one(p, b[static_cast<size_t>(i)], what);
        const uint64_t flushes = CafeCoreinit::heap_mirror_defer_stats().flushes;
        oplog::set_swap(21);
        free_one(p, b[6], what);  // a later swap: the swap-20 run is written first
        test::require(CafeCoreinit::heap_mirror_defer_stats().flushes == flushes + 1 &&
                          CafeCoreinitTestAccess::pending_run(*p.core[1], p.heap) == 1,
                      what + ": a free in a later swap flushes the earlier run");
        // resize ends the run
        auto r = both(p, [&](CafeCoreinit& c) { return c.resize_expanded(p.heap, b[8], 0x20, kPc); });
        test::require(r[0] == r[1] && image_same(p) && shadow_same(p), what + ": resize flushes");
        // invalid free: both fault, side 1 leaves the reference image
        free_one(p, b[9], what);
        auto f = both(p, [&](CafeCoreinit& c) {
            c.free_expanded(p.heap, b[9] + 4, kPc);
            return 0u;
        });
        test::require(f[0] == f[1] && f[0].second, what + ": invalid free faults on both");
        test::require(image_same(p) && shadow_same(p), what + ": a fault flushes");
        // mode change: defer off for the next free flushes the left-over run
        free_one(p, b[10], what);
        CafeCoreinit::set_heap_mirror_defer(0);
        p.core[1]->free_expanded(p.heap, b[11], kPc);
        p.core[0]->free_expanded(p.heap, b[11], kPc);
        test::require(image_same(p) && shadow_same(p), what + ": a mode change flushes");
        // destroy ends a run
        free_one(p, b[7], what);
        auto d = both(p, [&](CafeCoreinit& c) { return c.destroy_expanded_heap(p.heap, kPc); });
        test::require(d[0] == d[1] && image_same(p), what + ": destroy flushes");
    }
}

// A run longer than the free list switches to the walk flush.
void test_walk(int defer) {
    configure();
    Pair p = make_pair(defer);
    create(p, 0x36000000, 0x80000);
    const std::string what = "walk defer " + std::to_string(defer);
    std::vector<uint32_t> b;
    for (int i = 0; i < 1200; ++i) b.push_back(alloc(p, 0x20 + 4 * (i % 7), 4, what));
    // Free every other block first (many free blocks), then the rest in a
    // shuffled run: constant merging, absorbs, a long run.
    oplog::set_swap(40);
    std::vector<uint32_t> odd, even;
    for (size_t i = 0; i < b.size(); ++i) (i % 2 ? odd : even).push_back(b[i]);
    std::mt19937 rng(11);
    std::shuffle(odd.begin(), odd.end(), rng);
    std::shuffle(even.begin(), even.end(), rng);
    for (size_t i = 0; i < odd.size(); ++i) free_one(p, odd[i], what, i % 64 == 0);
    alloc(p, 4, 4, what);  // flush point
    for (size_t i = 0; i < even.size(); ++i) free_one(p, even[i], what, i % 64 == 0);
    test::require(CafeCoreinitTestAccess::walking(*p.core[1], p.heap), what + ": the long run walks");
    alloc(p, 0x1000, 4, what);  // walk flush point: identical (checked inside)
}

// Defer needs the fast heap and the delta mirror; otherwise it is inert.
void test_inert() {
    configure();
    const uint64_t frees = CafeCoreinit::heap_mirror_defer_stats().frees;
    for (int delta : {0, 1}) {
        CafeCoreinit::set_delta_mirror(delta);
        auto img = make_image();
        CafeCoreinit::set_heap_fast(delta == 0 ? 1 : 0);
        CafeCoreinit core(*img);
        const uint32_t h = core.create_expanded_heap(0x37000000, 0x4000, 0, kPc);
        CafeCoreinit::set_heap_mirror_defer(1);
        const uint32_t a = core.allocate_expanded(h, 0x40, 4, kPc);
        core.free_expanded(h, a, kPc);
        CafeCoreinit::set_heap_mirror_defer(0);
    }
    test::require(CafeCoreinit::heap_mirror_defer_stats().frees == frees,
                  "defer is inert without NWIIU_HEAP_FAST or without the delta mirror");
    configure();
}
} // namespace

int main() {
    for (int defer : {1, 2, 3}) {
        test_pending_header_consumed_by_alloc(defer);
        test_guest_read_of_pending_header(defer);
        test_interleaved(defer);
        test_scribble(defer);
        test_run_ends(defer);
        test_walk(defer);
    }
    uint32_t seed = 1;
    for (int defer : {1, 2, 3}) {
        test_random(defer, seed++, 0x40000, 3000);
        test_random(defer, seed++, 0x8000, 3000);  // small heap: constant merging
    }
    test_random(1, 77, 0x80000, 5000);
    test_inert();
    const auto st = CafeCoreinit::heap_mirror_defer_stats();
    test::require(st.violations == 0, "no pending range outside a free block in any test");
    test::require(st.absorbed > 0 && st.poisoned > 0 && st.flushes > 0, "absorb, poison and flush exercised");
    CafeCoreinit::set_heap_mirror_defer(-1);
    CafeCoreinit::set_heap_fast(-1);
    CafeCoreinit::set_delta_mirror(-1);
    std::printf("heap_defer_test OK (frees %llu, flushes %llu, absorbed %llu, max run %llu, "
                "flush-point checks %llu, mid-run checks %llu)\n",
                static_cast<unsigned long long>(st.frees), static_cast<unsigned long long>(st.flushes),
                static_cast<unsigned long long>(st.absorbed), static_cast<unsigned long long>(st.max_run),
                static_cast<unsigned long long>(g_flush_checks), static_cast<unsigned long long>(g_mid_checks));
    return 0;
}

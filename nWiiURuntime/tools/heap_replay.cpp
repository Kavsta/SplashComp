// heapscan: replays an NWIIU_HEAP_OPLOG file against the expanded-heap HLE.
//   heap_replay <oplog> [--fast 0|1|both] [--delta 0|1] [--window FROM-TO]
//               [--reps N] [--defer 0|1|2|3] [--compare-defer 1|2|3]
// Every replayed result must equal the logged one (proves the replay is
// faithful). --fast both runs the reference and the fast allocator side by
// side and compares every result plus the whole MEM2 guest image at the end
// (and the heap headers every 4096 ops). Prints ns per op class (all ops and
// inside the swap window) per mode. No game data: the log holds addresses and
// sizes only.
//
// pm22: --defer N runs the fast allocator with NWIIU_HEAP_MIRROR_DEFER=N.
// --compare-defer N runs fast (defer off) against fast + defer N side by
// side: every result, the free / used lists every 4096 ops and at every run
// end, the header shadow at long-run ends, and the guest image of the heap at
// (a) every end of a run of >= 256 frees (must be identical: a flush point),
// (b) the middle of those runs (every differing byte must lie inside a free
// block: counted as free-header bytes vs free-interior bytes vs outside), and
// (c) the whole MEM2 image at the end, before (classified) and after the last
// flush (identical). The swap counter follows the log (a free in a later swap
// ends a run, as in the runtime).
#include "runtime/cafe_abi.h"
#include "runtime/cafe_coreinit.h"
#include "runtime/execution_image.h"
#include "runtime/frame_cost.h"
#include "runtime/heap_oplog.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nwii::runtime {
struct CafeCoreinitTestAccess {
    static std::vector<std::pair<uint32_t, uint32_t>> free_list(const CafeCoreinit& c, uint32_t heap) {
        std::vector<std::pair<uint32_t, uint32_t>> out;
        const auto& h = c.expanded_heaps_.at(heap);
        if (h.fast) h.fast->free.for_each([&](const auto& b) { out.push_back({b.address, b.size}); });
        else for (const auto& b : h.free) out.push_back({b.address, b.size});
        return out;
    }
    static std::vector<std::array<uint32_t, 5>> used_list(const CafeCoreinit& c, uint32_t heap) {
        std::vector<std::array<uint32_t, 5>> out;
        const auto& h = c.expanded_heaps_.at(heap);
        auto put = [&](uint32_t key, const auto& a) {
            out.push_back({key, a.raw_address, a.raw_size, a.size, a.from_end ? 1u : 0u});
        };
        if (h.fast) h.fast->used.for_each([&](const auto& r) { put(r.key, r.a); });
        else for (const auto& [k, a] : h.allocated) put(k, a);
        return out;
    }
    static std::vector<std::pair<uint32_t, std::array<uint32_t, 5>>> shadow(const CafeCoreinit& c, uint32_t heap) {
        std::vector<std::pair<uint32_t, std::array<uint32_t, 5>>> out;
        for (const auto& [k, r] : c.expanded_heaps_.at(heap).mirror_shadow)
            out.push_back({k, {r.attribs, r.data_size, r.prev, r.next, r.tag}});
        std::sort(out.begin(), out.end());
        return out;
    }
    static bool has(const CafeCoreinit& c, uint32_t heap) { return c.expanded_heaps_.contains(heap); }
    static uint32_t end(const CafeCoreinit& c, uint32_t heap) { return c.expanded_heaps_.at(heap).end; }
};
} // namespace nwii::runtime

using nwii::runtime::CafeCoreinit;
using nwii::runtime::CafeCoreinitTestAccess;
using nwii::runtime::ExecutionImage;
namespace oplog = nwii::runtime::oplog;
namespace abi = nwii::runtime::abi;

namespace {
constexpr uint32_t kPc = 0x02000000;

std::unique_ptr<ExecutionImage> make_image() {
    auto image = std::make_unique<ExecutionImage>();
    image->stack_base = 0x4FF00000;
    image->stack_top = 0x50000000;
    constexpr std::array<uint8_t, 4> nop{0x60, 0, 0, 0};
    image->memory.map(kPc, nop.size(), {true, false, true}, nop);
    return image;
}

struct Side {
    std::unique_ptr<ExecutionImage> image;
    std::unique_ptr<CafeCoreinit> core;
    int fast{};
    int defer{};
    std::array<uint64_t, 6> ns{}, n{}, wns{}, wn{};
    uint64_t mismatches{};
};

uint32_t apply(Side& s, const oplog::Record& r, bool& ok) {
    CafeCoreinit::set_heap_fast(s.fast);
    CafeCoreinit::set_heap_mirror_defer(s.defer);
    oplog::set_swap(r.swap);
    const uint64_t t0 = nwii::runtime::framecost::now_ns();
    uint32_t result = 0;
    ok = true;
    try {
        switch (static_cast<oplog::Op>(r.op)) {
        case oplog::Op::create:
            result = s.core->create_expanded_heap(r.a, r.b, r.c, kPc);
            break;
        case oplog::Op::destroy:
            result = s.core->destroy_expanded_heap(r.handle, kPc);
            break;
        case oplog::Op::alloc:
            result = s.core->allocate_expanded(r.handle, r.a,
                                               static_cast<int32_t>(r.b), kPc);
            break;
        case oplog::Op::free:
            s.core->free_expanded(r.handle, r.a, kPc);
            break;
        case oplog::Op::resize:
            result = s.core->resize_expanded(r.handle, r.a, r.b, kPc);
            break;
        }
    } catch (const std::exception& e) {
        ok = false;
    }
    const uint64_t d = nwii::runtime::framecost::now_ns() - t0;
    s.ns[r.op] += d;
    ++s.n[r.op];
    return result;
}

bool same_image(Side& a, Side& b, uint32_t from, uint32_t to) {
    std::vector<uint8_t> x(1 << 20), y(1 << 20);
    for (uint32_t at = from; at < to;) {
        const uint32_t len = std::min<uint32_t>(to - at, 1u << 20);
        a.image->memory.read_bytes(at, std::span<uint8_t>(x.data(), len), kPc);
        b.image->memory.read_bytes(at, std::span<uint8_t>(y.data(), len), kPc);
        if (std::memcmp(x.data(), y.data(), len) != 0) {
            for (uint32_t i = 0; i < len; ++i) {
                if (x[i] != y[i]) {
                    std::printf("IMAGE DIFF at %08X: %02X vs %02X\n", at + i, x[i], y[i]);
                    break;
                }
            }
            return false;
        }
        at += len;
    }
    return true;
}

// Differing bytes of [from, to) between the sides, classified against side a's
// free lists of every live heap except `exclude`: inside a free block's header
// bytes [start, start + 0x12), inside a free block's interior, or anywhere
// else. Heaps nest (a game heap is created inside another heap's allocation),
// so a range check of one heap also covers the heaps inside it, whose own runs
// may still be pending.
struct DiffClass {
    uint64_t total{}, free_header{}, free_interior{}, outside{};
    uint32_t first_outside{};
};
DiffClass classify(Side& a, Side& b, const std::vector<uint32_t>& heaps, uint32_t from, uint32_t to,
                   uint32_t exclude = 0) {
    std::vector<std::pair<uint32_t, uint32_t>> free;
    for (uint32_t h : heaps) {
        if (h == exclude || !CafeCoreinitTestAccess::has(*a.core, h)) continue;
        auto f = CafeCoreinitTestAccess::free_list(*a.core, h);
        free.insert(free.end(), f.begin(), f.end());
    }
    std::sort(free.begin(), free.end());
    DiffClass d;
    std::vector<uint8_t> x(1 << 20), y(1 << 20);
    for (uint32_t at = from; at < to;) {
        const uint32_t len = std::min<uint32_t>(to - at, 1u << 20);
        a.image->memory.read_bytes(at, std::span<uint8_t>(x.data(), len), kPc);
        b.image->memory.read_bytes(at, std::span<uint8_t>(y.data(), len), kPc);
        if (std::memcmp(x.data(), y.data(), len) != 0) {
            for (uint32_t i = 0; i < len; ++i) {
                if (x[i] == y[i]) continue;
                const uint32_t addr = at + i;
                ++d.total;
                auto it = std::upper_bound(free.begin(), free.end(), std::pair<uint32_t, uint32_t>{addr, ~0u});
                bool in = false;
                if (it != free.begin()) {
                    --it;
                    if (uint64_t{addr} < uint64_t{it->first} + it->second) {
                        in = true;
                        if (addr < it->first + abi::kExpandedBlockTagOffset + 2) ++d.free_header;
                        else ++d.free_interior;
                    }
                }
                if (!in) {
                    if (d.outside++ == 0) d.first_outside = addr;
                }
            }
        }
        at += len;
    }
    return d;
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: heap_replay <oplog> [--fast 0|1|both] [--delta 0|1] "
                             "[--window FROM-TO] [--reps N] [--defer N] [--compare-defer N]\n");
        return 2;
    }
    std::string fast_mode = "0";
    int delta = 1, reps = 1, defer = 0, compare_defer = 0;
    uint32_t wlo = 0, whi = 0xFFFFFFFFu;
    for (int i = 2; i + 1 < argc; i += 2) {
        const std::string k = argv[i];
        if (k == "--fast") fast_mode = argv[i + 1];
        else if (k == "--delta") delta = std::atoi(argv[i + 1]);
        else if (k == "--reps") reps = std::atoi(argv[i + 1]);
        else if (k == "--window") std::sscanf(argv[i + 1], "%u-%u", &wlo, &whi);
        else if (k == "--defer") defer = std::atoi(argv[i + 1]);
        else if (k == "--compare-defer") compare_defer = std::atoi(argv[i + 1]);
    }
    std::FILE* f = std::fopen(argv[1], "rb");
    if (f == nullptr) return 2;
    std::vector<oplog::Record> recs;
    oplog::Record rec{};
    while (std::fread(&rec, sizeof rec, 1, f) == 1) recs.push_back(rec);
    std::fclose(f);
    CafeCoreinit::set_delta_mirror(delta);
    const char* names[] = {"", "create", "destroy", "alloc", "free", "resize"};
    int rc = 0;
    for (int rep = 0; rep < reps; ++rep) {
        std::vector<Side> sides;
        auto add = [&](int fast, int d) {
            Side s;
            s.image = make_image();
            s.core = std::make_unique<CafeCoreinit>(*s.image);
            s.fast = fast;
            s.defer = d;
            sides.push_back(std::move(s));
        };
        if (compare_defer != 0) { add(1, 0); add(1, compare_defer); }
        else if (fast_mode == "both") { add(0, defer); add(1, defer); }
        else add(std::atoi(fast_mode.c_str()), defer);
        uint64_t logged_mismatch = 0, cross_mismatch = 0, idx = 0;
        // pm22 compare-defer bookkeeping
        std::vector<uint32_t> heaps;
        uint32_t run_heap = 0, run_len = 0;
        uint64_t flush_points = 0, flush_identical = 0, flush_strict = 0, flush_nested_bytes = 0,
                 mid_points = 0, list_checks = 0;
        DiffClass mid_sum{};
        uint64_t mid_with_diff = 0;
        auto lists_equal = [&](uint32_t h) {
            ++list_checks;
            return CafeCoreinitTestAccess::free_list(*sides[0].core, h) ==
                       CafeCoreinitTestAccess::free_list(*sides[1].core, h) &&
                   CafeCoreinitTestAccess::used_list(*sides[0].core, h) ==
                       CafeCoreinitTestAccess::used_list(*sides[1].core, h);
        };
        for (const auto& r : recs) {
            const bool is_free = r.op == static_cast<uint8_t>(oplog::Op::free);
            // A run of frees on run_heap ends at any other op on that heap or
            // a free in a later swap; checked before this op runs (both sides
            // are at the end of the run: side 1 has its headers pending).
            const bool ends_run = compare_defer != 0 && run_len != 0 &&
                                  (r.handle == run_heap ? !is_free : false);
            std::array<uint32_t, 2> res{};
            std::array<bool, 2> ok{};
            for (size_t i = 0; i < sides.size(); ++i) {
                const auto before = sides[i].ns[r.op];
                res[i] = apply(sides[i], r, ok[i]);
                if (r.swap >= wlo && r.swap <= whi) {
                    sides[i].wns[r.op] += sides[i].ns[r.op] - before;
                    ++sides[i].wn[r.op];
                }
            }
            const bool has_result = !is_free;
            if (has_result && res[0] != r.result) {
                if (logged_mismatch++ < 5)
                    std::printf("LOGGED MISMATCH #%llu %s heap=%08X a=%08X b=%08X: %08X vs logged %08X\n",
                                static_cast<unsigned long long>(idx), names[r.op], r.handle, r.a, r.b,
                                res[0], r.result);
            }
            if (sides.size() == 2 && (res[0] != res[1] || ok[0] != ok[1])) {
                if (cross_mismatch++ < 5)
                    std::printf("CROSS MISMATCH #%llu %s: %08X vs %08X\n",
                                static_cast<unsigned long long>(idx), names[r.op], res[0], res[1]);
            }
            if (sides.size() == 2 && (idx & 4095) == 0 && r.handle != 0 &&
                r.op != static_cast<uint8_t>(oplog::Op::destroy) &&
                !same_image(sides[0], sides[1], r.handle, r.handle + abi::kExpandedHeapSize)) {
                ++cross_mismatch;
                std::printf("HEADER DIFF at op %llu\n", static_cast<unsigned long long>(idx));
            }
            if (compare_defer != 0) {
                if (r.op == static_cast<uint8_t>(oplog::Op::create) && res[0] != 0 &&
                    std::find(heaps.begin(), heaps.end(), res[0]) == heaps.end())
                    heaps.push_back(res[0]);
                const bool alive = r.handle != 0 && CafeCoreinitTestAccess::has(*sides[0].core, r.handle);
                if ((idx & 4095) == 0 && alive && !lists_equal(r.handle)) {
                    ++cross_mismatch;
                    std::printf("LIST DIFF at op %llu\n", static_cast<unsigned long long>(idx));
                }
                if (ends_run && run_len >= 256 && alive) {
                    // This op flushed side 1's run: identical lists and shadow,
                    // and no differing byte in the heap's range except inside
                    // free blocks of the heaps nested in it (their own runs).
                    ++flush_points;
                    const uint32_t end = CafeCoreinitTestAccess::end(*sides[0].core, r.handle);
                    const DiffClass d = classify(sides[0], sides[1], heaps, r.handle, end, r.handle);
                    const bool lists = lists_equal(r.handle);
                    const bool shadow = CafeCoreinitTestAccess::shadow(*sides[0].core, r.handle) ==
                                        CafeCoreinitTestAccess::shadow(*sides[1].core, r.handle);
                    if (d.outside == 0 && lists && shadow) {
                        ++flush_identical;
                        flush_strict += d.total == 0;
                        flush_nested_bytes += d.total;
                    } else {
                        ++cross_mismatch;
                        std::printf("FLUSH POINT DIFF op %llu heap=%08X run=%u outside=%llu first=%08X lists=%d "
                                    "shadow=%d\n",
                                    static_cast<unsigned long long>(idx), r.handle, run_len,
                                    static_cast<unsigned long long>(d.outside), d.first_outside, lists, shadow);
                    }
                }
                if (is_free && alive) {
                    if (run_heap != r.handle || run_len == 0) { run_heap = r.handle; run_len = 0; }
                    ++run_len;
                    if (run_len == 128 || run_len == 1000 || run_len == 5000 || run_len == 12000) {
                        // Mid-run: only free-block bytes may differ.
                        ++mid_points;
                        const uint32_t end = CafeCoreinitTestAccess::end(*sides[0].core, r.handle);
                        const DiffClass d = classify(sides[0], sides[1], heaps, r.handle, end);
                        mid_sum.total += d.total;
                        mid_sum.free_header += d.free_header;
                        mid_sum.free_interior += d.free_interior;
                        mid_sum.outside += d.outside;
                        mid_with_diff += d.total != 0;
                        if (d.outside != 0) {
                            ++cross_mismatch;
                            std::printf("MID-RUN DIFF OUTSIDE FREE BLOCKS op %llu run=%u first=%08X n=%llu\n",
                                        static_cast<unsigned long long>(idx), run_len, d.first_outside,
                                        static_cast<unsigned long long>(d.outside));
                        }
                    }
                } else if (r.handle == run_heap) {
                    run_len = 0;
                }
            }
            ++idx;
        }
        if (compare_defer != 0) {
            const DiffClass end_mid = classify(sides[0], sides[1], heaps, abi::kMem2Heap, abi::kMem2End);
            sides[1].core->flush_deferred_heap_mirrors(kPc);
            const bool same = same_image(sides[0], sides[1], abi::kMem2Heap, abi::kMem2End);
            const auto st = CafeCoreinit::heap_mirror_defer_stats();
            std::printf("rep %d: compare-defer %d ops=%zu logged_mismatch=%llu cross_mismatch=%llu list_checks=%llu\n"
                        "  flush points (runs >= 256 frees): %llu, identical lists+shadow and no diff outside nested "
                        "heaps' free blocks: %llu (byte-identical heap range: %llu; nested pending bytes %llu)\n"
                        "  mid-run points: %llu (%llu with diffs): diff bytes %llu = free-header %llu + "
                        "free-interior %llu + outside free blocks %llu\n"
                        "  end of log before the last flush: diff bytes %llu = free-header %llu + free-interior %llu + "
                        "outside %llu; after flush MEM2 image %s\n"
                        "  defer stats: frees=%llu flushes=%llu absorbed=%llu max_run=%llu violations=%llu poisoned=%llu\n",
                        rep, compare_defer, recs.size(), static_cast<unsigned long long>(logged_mismatch),
                        static_cast<unsigned long long>(cross_mismatch),
                        static_cast<unsigned long long>(list_checks),
                        static_cast<unsigned long long>(flush_points),
                        static_cast<unsigned long long>(flush_identical),
                        static_cast<unsigned long long>(flush_strict),
                        static_cast<unsigned long long>(flush_nested_bytes),
                        static_cast<unsigned long long>(mid_points),
                        static_cast<unsigned long long>(mid_with_diff),
                        static_cast<unsigned long long>(mid_sum.total),
                        static_cast<unsigned long long>(mid_sum.free_header),
                        static_cast<unsigned long long>(mid_sum.free_interior),
                        static_cast<unsigned long long>(mid_sum.outside),
                        static_cast<unsigned long long>(end_mid.total),
                        static_cast<unsigned long long>(end_mid.free_header),
                        static_cast<unsigned long long>(end_mid.free_interior),
                        static_cast<unsigned long long>(end_mid.outside), same ? "IDENTICAL" : "DIFFERENT",
                        static_cast<unsigned long long>(st.frees), static_cast<unsigned long long>(st.flushes),
                        static_cast<unsigned long long>(st.absorbed), static_cast<unsigned long long>(st.max_run),
                        static_cast<unsigned long long>(st.violations),
                        static_cast<unsigned long long>(st.poisoned));
            if (!same || cross_mismatch != 0 || end_mid.outside != 0 || st.violations != 0 ||
                flush_points != flush_identical)
                rc = 1;
        } else if (sides.size() == 2) {
            const bool same = same_image(sides[0], sides[1], abi::kMem2Heap, abi::kMem2End);
            std::printf("rep %d: ops=%zu logged_mismatch=%llu cross_mismatch=%llu mem2_image=%s\n", rep,
                        recs.size(), static_cast<unsigned long long>(logged_mismatch),
                        static_cast<unsigned long long>(cross_mismatch), same ? "IDENTICAL" : "DIFFERENT");
            if (!same || cross_mismatch != 0) rc = 1;
        } else {
            std::printf("rep %d: ops=%zu logged_mismatch=%llu\n", rep, recs.size(),
                        static_cast<unsigned long long>(logged_mismatch));
        }
        if (logged_mismatch != 0) rc = 1;
        for (const auto& s : sides) {
            uint64_t wall = 0;
            for (int op = 1; op <= 5; ++op) {
                if (s.n[op] == 0) continue;
                wall += s.wns[op];
                std::printf("  fast=%d defer=%d %-7s n=%8llu ns/op=%7.1f total_ms=%8.2f | window n=%7llu ms=%7.2f\n",
                            s.fast, s.defer, names[op], static_cast<unsigned long long>(s.n[op]),
                            static_cast<double>(s.ns[op]) / static_cast<double>(s.n[op]),
                            static_cast<double>(s.ns[op]) / 1e6, static_cast<unsigned long long>(s.wn[op]),
                            static_cast<double>(s.wns[op]) / 1e6);
            }
            std::printf("  fast=%d defer=%d window all ops ms=%7.2f\n", s.fast, s.defer,
                        static_cast<double>(wall) / 1e6);
        }
    }
    CafeCoreinit::set_heap_mirror_defer(-1);
    return rc;
}

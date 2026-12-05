// heapscan: replays an NWIIU_HEAP_OPLOG file against the expanded-heap HLE.
//   heap_replay <oplog> [--fast 0|1|both] [--delta 0|1] [--window FROM-TO] [--reps N]
// Every replayed result must equal the logged one (proves the replay is
// faithful). --fast both runs the reference and the fast allocator side by
// side and compares every result plus the whole MEM2 guest image at the end
// (and the heap headers every 4096 ops). Prints ns per op class (all ops and
// inside the swap window) per mode. No game data: the log holds addresses and
// sizes only.
#include "runtime/cafe_abi.h"
#include "runtime/cafe_coreinit.h"
#include "runtime/execution_image.h"
#include "runtime/frame_cost.h"
#include "runtime/heap_oplog.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using nwii::runtime::CafeCoreinit;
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
    std::array<uint64_t, 6> ns{}, n{}, wns{}, wn{};
    uint64_t mismatches{};
};

uint32_t apply(Side& s, const oplog::Record& r, bool& ok) {
    CafeCoreinit::set_heap_fast(s.fast);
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
    return result | (d > 0 ? 0 : 0);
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
} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: heap_replay <oplog> [--fast 0|1|both] [--delta 0|1] "
                             "[--window FROM-TO] [--reps N]\n");
        return 2;
    }
    std::string fast_mode = "0";
    int delta = 1, reps = 1;
    uint32_t wlo = 0, whi = 0xFFFFFFFFu;
    for (int i = 2; i + 1 < argc; i += 2) {
        const std::string k = argv[i];
        if (k == "--fast") fast_mode = argv[i + 1];
        else if (k == "--delta") delta = std::atoi(argv[i + 1]);
        else if (k == "--reps") reps = std::atoi(argv[i + 1]);
        else if (k == "--window") std::sscanf(argv[i + 1], "%u-%u", &wlo, &whi);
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
        auto add = [&](int fast) {
            Side s;
            s.image = make_image();
            s.core = std::make_unique<CafeCoreinit>(*s.image);
            s.fast = fast;
            sides.push_back(std::move(s));
        };
        if (fast_mode == "both") { add(0); add(1); }
        else add(std::atoi(fast_mode.c_str()));
        uint64_t logged_mismatch = 0, cross_mismatch = 0, idx = 0;
        for (const auto& r : recs) {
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
            const bool has_result = r.op != static_cast<uint8_t>(oplog::Op::free);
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
            ++idx;
        }
        if (sides.size() == 2) {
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
            for (int op = 1; op <= 5; ++op) {
                if (s.n[op] == 0) continue;
                std::printf("  fast=%d %-7s n=%8llu ns/op=%7.1f total_ms=%8.2f | window n=%7llu ms=%7.2f\n",
                            s.fast, names[op], static_cast<unsigned long long>(s.n[op]),
                            static_cast<double>(s.ns[op]) / static_cast<double>(s.n[op]),
                            static_cast<double>(s.ns[op]) / 1e6, static_cast<unsigned long long>(s.wn[op]),
                            static_cast<double>(s.wns[op]) / 1e6);
            }
        }
    }
    return rc;
}

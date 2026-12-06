// heapscan NWIIU_HEAP_OPLOG diagnostic: every expanded-heap operation is
// logged with its arguments, result and list sizes (synthetic heap).
#include "runtime/cafe_coreinit.h"
#include "runtime/execution_image.h"
#include "runtime/heap_oplog.h"
#include "test_support.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <vector>

namespace {
using nwii::runtime::CafeCoreinit;
using nwii::runtime::ExecutionImage;
namespace oplog = nwii::runtime::oplog;

constexpr uint32_t kHeapBuffer = 0x20000000;  // inside the mapped MEM2 range
constexpr uint32_t kPc = 0x02000000;

ExecutionImage make_image() {
    ExecutionImage image;
    image.stack_base = 0x4FF00000;
    image.stack_top = 0x50000000;
    constexpr std::array<uint8_t, 4> nop{0x60, 0, 0, 0};
    image.memory.map(kPc, nop.size(), {true, false, true}, nop);
    return image;
}
} // namespace

int main() {
    test::TempDir dir;
    const auto path = dir.path() / "heap.oplog";
    setenv("NWIIU_HEAP_OPLOG", path.c_str(), 1);
    test::require(oplog::on(), "oplog opens the file named by the env var");

    auto image = make_image();
    CafeCoreinit coreinit(image);
    oplog::set_swap(7);
    const uint32_t heap = coreinit.create_expanded_heap(kHeapBuffer, 0x1000, 4, kPc);
    const uint32_t a = coreinit.allocate_expanded(heap, 0x40, 0x20, kPc);
    const uint32_t b = coreinit.allocate_expanded(heap, 0x10, -4, kPc);
    oplog::set_swap(8);
    const uint32_t r = coreinit.resize_expanded(heap, a, 0x20, kPc);
    coreinit.free_expanded(heap, b, kPc);
    coreinit.destroy_expanded_heap(heap, kPc);
    oplog::flush();

    std::FILE* f = std::fopen(path.c_str(), "rb");
    test::require(f != nullptr, "oplog file exists");
    std::vector<oplog::Record> recs;
    oplog::Record rec{};
    while (std::fread(&rec, sizeof rec, 1, f) == 1) recs.push_back(rec);
    std::fclose(f);
    test::require(recs.size() == 6, "one record per operation");
    using Op = oplog::Op;
    test::require(recs[0].op == static_cast<uint8_t>(Op::create) &&
                      recs[0].a == kHeapBuffer && recs[0].b == 0x1000 &&
                      recs[0].c == 4 && recs[0].result == heap &&
                      recs[0].free_n == 1 && recs[0].used_n == 0 &&
                      recs[0].swap == 7,
                  "create record: base, size, flags, handle, one free block");
    test::require(recs[1].op == static_cast<uint8_t>(Op::alloc) &&
                      recs[1].handle == heap && recs[1].a == 0x40 &&
                      recs[1].b == 0x20 && recs[1].result == a &&
                      recs[1].used_n == 1 && recs[1].steps == 1,
                  "alloc record: size, alignment, address, steps");
    test::require(recs[2].op == static_cast<uint8_t>(Op::alloc) &&
                      static_cast<int32_t>(recs[2].b) == -4 &&
                      recs[2].result == b && recs[2].used_n == 2,
                  "alloc from the tail keeps the signed alignment");
    test::require(recs[3].op == static_cast<uint8_t>(Op::resize) &&
                      recs[3].a == a && recs[3].b == 0x20 &&
                      recs[3].result == r && recs[3].swap == 8,
                  "resize record carries the new size and the swap tag");
    test::require(recs[4].op == static_cast<uint8_t>(Op::free) &&
                      recs[4].a == b && recs[4].used_n == 1,
                  "free record");
    test::require(recs[5].op == static_cast<uint8_t>(Op::destroy) &&
                      recs[5].handle == heap && recs[5].result == heap,
                  "destroy record");
    // hitches review: with NWIIU_HEAP_FAST the same operations log the same
    // results and the same free / used block counts (they were 0: the fast
    // heap keeps its blocks in the chunked lists). Alloc steps differ by
    // design (the fast path skips whole chunks).
    {
        CafeCoreinit::set_heap_fast(1);
        auto image2 = make_image();
        CafeCoreinit fast(image2);
        const uint32_t h2 = fast.create_expanded_heap(kHeapBuffer, 0x1000, 4, kPc);
        const uint32_t a2 = fast.allocate_expanded(h2, 0x40, 0x20, kPc);
        const uint32_t b2 = fast.allocate_expanded(h2, 0x10, -4, kPc);
        fast.resize_expanded(h2, a2, 0x20, kPc);
        fast.free_expanded(h2, b2, kPc);
        fast.destroy_expanded_heap(h2, kPc);
        CafeCoreinit::set_heap_fast(-1);
        oplog::flush();
        std::FILE* g = std::fopen(path.c_str(), "rb");
        std::vector<oplog::Record> all;
        while (std::fread(&rec, sizeof rec, 1, g) == 1) all.push_back(rec);
        std::fclose(g);
        test::require(all.size() == 12, "six more records");
        for (size_t i = 0; i < 6; ++i) {
            const auto& ref = all[i];
            const auto& f2 = all[i + 6];
            test::require(ref.op == f2.op && ref.a == f2.a && ref.b == f2.b && ref.result == f2.result &&
                              ref.free_n == f2.free_n && ref.used_n == f2.used_n,
                          "fast heap record = reference record (op, args, result, free/used counts)");
        }
        test::require(all[7].used_n == 1 && all[8].used_n == 2 && all[6].free_n == 1,
                      "fast heap counts are the real ones, not 0");
    }
    std::puts("heap_oplog_test OK");
    return 0;
}

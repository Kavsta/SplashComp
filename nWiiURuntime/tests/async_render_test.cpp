#include "runtime/async_render.h"
#include "runtime/gx2_draw_prep.h"
#include "test_support.h"

#include <array>
#include <limits>
#include <vector>

using namespace nwii::runtime;

void check_snapshot(uint32_t shift) {
    GuestMemory memory;
    memory.map(0x10000, 0x5000, {true, true, false});
    std::vector<uint8_t> original(0x5000);
    for (size_t i = 0; i < original.size(); ++i)
        original[i] = static_cast<uint8_t>(i * 17 + (i >> 8));
    memory.write_bytes(0x10000, original, 0);
    RenderSnapshot snapshot(shift);
    snapshot.add(0x11000, 0x2000);
    snapshot.add(0x14000, 0x1000); // leave a mapped but uncaptured hole
    snapshot.add(0x11020, 4);      // overlapping requests must not duplicate pages
    snapshot.finalize(memory);
    // The previous snapshot signature path copied one contiguous buffer.
    // Live sparse memory visits pages separately and uses a different hash.
    std::array<uint8_t, 0x30> copied_reference{};
    memory.read_bytes(0x11FF0, copied_reference, 0);
    const auto expected_signature = drawprep::span_hash(
        copied_reference.data(), copied_reference.size());
    memory.fill(0x10000, 0x5000, std::array<uint8_t, 1>{0xA5}, 0);
    RenderMemory view(memory);
    view.bind(&snapshot);
    const auto* span = view.flat_span(0x11FF0, 0x30);
    test::require(span != nullptr, "captured spans can cross adjacent guest pages");
    for (size_t i = 0; i < 0x30; ++i)
        test::require(span[i] == original[0x1FF0 + i],
                      "borrowed snapshot bytes survive subsequent guest writes");
    test::require(view.read32(0x11FFE, 0) ==
                      (uint32_t{original[0x1FFE]} << 24 |
                       uint32_t{original[0x1FFF]} << 16 |
                       uint32_t{original[0x2000]} << 8 | original[0x2001]),
                  "cross-page scalar reads agree with snapshot spans");
    test::require(view.read16(0x110FF, 0) ==
                      (uint16_t{original[0x10FF]} << 8 | original[0x1100]),
                  "16-bit reads cross a small capture block boundary");
    test::require(view.read32(0x110FE, 0) ==
                      (uint32_t{original[0x10FE]} << 24 |
                       uint32_t{original[0x10FF]} << 16 |
                       uint32_t{original[0x1100]} << 8 | original[0x1101]),
                  "32-bit reads cross a small capture block boundary");
    test::require(drawprep::span_signature_of(view, 0x11FF0, 0x12020) == expected_signature,
                  "direct snapshot signatures match the previous copied-buffer signature");
    unsigned visits = 0;
    test::require(view.visit_bytes(0x11FF0, 0x30, 0,
                      [&](const uint8_t* data, size_t count) {
                          ++visits;
                          test::require(data == span && count == 0x30,
                                        "snapshot visitor borrows the captured storage");
                      }) && visits == 1,
                  "captured spans support direct signature visitors");
    test::require(view.flat_span(0x12000, 0x3000) == nullptr &&
                      view.flat_span(0x10000, 1) == nullptr,
                  "snapshot spans reject holes and missing starting pages");
    test::require(!view.visit_bytes(0x12000, 0x3000, 0,
                       [&](const uint8_t*, size_t) { ++visits; }) && visits == 1,
                  "missing snapshot pages do not partially invoke visitors");
    test::require(view.flat_span(0xFFFFFFFF, 2) == nullptr &&
                      view.flat_span(0x11000, std::numeric_limits<uint64_t>::max()) == nullptr &&
                      view.flat_span(0x11000, 0) == nullptr,
                  "snapshot spans reject wrapping and empty ranges");
    std::array<uint8_t, 4> fallback{};
    view.read_bytes(0x13000, fallback, 0);
    test::require(fallback == std::array<uint8_t, 4>{0xA5, 0xA5, 0xA5, 0xA5},
                  "ordinary reads retain the existing live fallback for uncaptured pages");
    RenderSnapshot moved = std::move(snapshot);
    view.bind(&moved);
    test::require(view.flat_span(0x11FF0, 0x30) == span,
                  "moving a queued snapshot retains its storage");
    view.bind(nullptr);
    test::require(view.read32(0x11FFE, 0) == 0xA5A5A5A5,
                  "unbinding resumes live memory reads");
}

int main() {
    check_snapshot(12);
    check_snapshot(8);
    GuestMemory memory;
    memory.map(0x20000, 0x2000, {true, true, false});
    memory.write32(0x20040, 0x12345678, 0);
    RenderSnapshot large(12), small(8);
    for (auto* snapshot : {&large, &small}) {
        snapshot->add(0x20040, 16);
        snapshot->finalize(memory);
        RenderMemory view(memory);
        view.bind(snapshot);
        test::require(view.read32(0x20040, 0) == 0x12345678,
                      "small descriptor captures retain identical data");
    }
    test::require(small.size_bytes() < large.size_bytes(),
                  "small descriptor captures reduce copied bytes");
}

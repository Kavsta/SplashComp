#include "runtime/async_render.h"
#include "runtime/gx2_draw_prep.h"
#include "runtime/snap_plan.h"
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
    std::array<uint8_t, 0x1000> contiguous{};
    view.read_bytes(0x11FF0, contiguous, 0);
    test::require(std::equal(contiguous.begin(), contiguous.end(),
                             original.begin() + 0x1FF0),
                  "bulk captured reads cross blocks and retain snapshot bytes");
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

void check_partial_capture(uint32_t shift) {
    GuestMemory memory;
    const uint32_t block = 1u << shift;
    const uint32_t base = 0x30000;
    // One full block, one partly mapped block, one unmapped block, then
    // another full block in the same requested run.
    memory.map(base, block + 128, {true, true, false});
    memory.map(base + 3 * block, block, {true, true, false});
    memory.fill(base, block + 128, std::array<uint8_t, 1>{0x57}, 0);
    memory.fill(base + 3 * block, block, std::array<uint8_t, 1>{0x93}, 0);
    RenderSnapshot snapshot(shift);
    snapshot.add(base, 4 * block);
    snapshot.finalize(memory);
    test::require(snapshot.pages.size() == 3 &&
                      snapshot.size_bytes() == 3 * block,
                  "failed bulk capture retains readable blocks on both sides of a hole");
    const auto* partial = snapshot.flat_span(base + block, block);
    test::require(partial != nullptr,
                  "partially mapped capture block remains available");
    for (uint32_t i = 0; i < block; ++i)
        test::require(partial[i] == (i < 128 ? 0x57 : 0),
                      "partial capture preserves readable pieces and zero padding");
    test::require(snapshot.flat_span(base + 2 * block, 1) == nullptr &&
                      snapshot.flat_span(base + 3 * block, block)[0] == 0x93,
                  "unmapped capture blocks are omitted without losing later data");
}

void check_compacted_capture_runs(uint32_t shift) {
    GuestMemory memory;
    const uint32_t block = 1u << shift;
    constexpr uint32_t base = 0x500000;
    memory.map(base, block, {true, true, false});
    memory.map(base + 2 * block, 4 * block, {true, true, false});
    memory.fill(base, block, std::array<uint8_t, 1>{0x31}, 0);
    memory.fill(base + 2 * block, 4 * block, std::array<uint8_t, 1>{0x72}, 0);
    RenderSnapshot snapshot(shift);
    snapshot.add(base, 6 * block);
    snapshot.finalize(memory);
    std::vector<uint32_t> expected{base >> shift};
    for (uint32_t i = 2; i < 6; ++i) expected.push_back((base >> shift) + i);
    test::require(snapshot.pages == expected && snapshot.size_bytes() == 5 * block,
                  "overlapping metadata compaction preserves a bulk run after a hole");
    for (size_t i = 0; i < snapshot.bytes.size(); ++i)
        test::require(snapshot.bytes[i] == (i < block ? 0x31 : 0x72),
                      "compacted bulk run remains aligned with its captured bytes");
    snapshot.finalize(memory);
    test::require(snapshot.pages.empty() && snapshot.bytes.empty(),
                  "empty reuse discards all previous compacted captures");
}

void check_range_union(uint32_t shift) {
    GuestMemory memory;
    constexpr uint32_t base = 0x80000;
    memory.map(base, 0x24000, {true, true, false});
    std::vector<uint8_t> original(0x24000);
    for (size_t i = 0; i < original.size(); ++i) original[i] = uint8_t(i * 13 + (i >> 8));
    memory.write_bytes(base, original, 0);
    RenderSnapshot snapshot(shift);
    std::vector<uint32_t> expected;
    const auto add = [&](uint32_t address, uint32_t size) {
        snapshot.add(address, size);
        if (size == 0) return;
        for (uint32_t block = address >> shift;
             block <= (address + size - 1) >> shift; ++block)
            expected.push_back(block);
    };
    for (uint32_t i = 64; i != 0; --i) {
        const uint32_t address = base + (i * 8191) % 0x20000;
        add(address, (i % 7 + 1) * 73);
        add(address, 9); // nested duplicate
    }
    add(base, 0);
    add(base + 0x2000, 0x9000);
    add(base + 0x3000, 0x1000);
    std::sort(expected.begin(), expected.end());
    expected.erase(std::unique(expected.begin(), expected.end()), expected.end());
    snapshot.finalize(memory);
    test::require(snapshot.pages == expected,
                  "range union captures exactly the serial block expansion");
    for (size_t index = 0; index < expected.size(); ++index) {
        const uint32_t offset = (expected[index] << shift) - base;
        for (uint32_t i = 0; i < (1u << shift); ++i)
            test::require(snapshot.bytes[index * (1u << shift) + i] == original[offset + i],
                          "merged capture requests retain every original guest byte");
    }
    snapshot.add(base + 23, 2);
    snapshot.finalize(memory);
    test::require(snapshot.pages == std::vector<uint32_t>{base >> shift},
                  "reused snapshots do not retain previous request ranges");

    memory.map(0xFFFFF000u, 0x1000, {true, true, false});
    memory.fill(0xFFFFF000u, 0x1000, std::array<uint8_t, 1>{0xD3}, 0);
    snapshot.add(0xFFFFFFF0u, 64); // clips at the end of guest address space
    snapshot.finalize(memory);
    test::require(snapshot.pages == std::vector<uint32_t>{0xFFFFFFFFu >> shift} &&
                      snapshot.flat_span(0xFFFFFFFFu, 1)[0] == 0xD3,
                  "merged capture ranges stop at the guest address-space boundary");
}

void check_lookup_lifetime(uint32_t shift) {
    GuestMemory memory;
    const uint32_t block = 1u << shift;
    constexpr uint32_t base = 0x100000;
    memory.map(base, 64 * block, {true, true, false});
    RenderSnapshot first(shift), second(shift);
    for (uint32_t i = 0; i < 64; ++i) {
        memory.write32(base + i * block, 0x12340000u + i, 0);
        if (i != 7) first.add(base + i * block, 4);
        second.add(base + i * block, 4);
    }
    first.finalize(memory);
    memory.fill(base, 64 * block, std::array<uint8_t, 1>{0xA5}, 0);
    second.finalize(memory);
    RenderMemory view(memory);
    view.bind(&first);
    for (uint32_t step = 0; step < 256; ++step) {
        const uint32_t i = (step * 17) % 64;
        test::require(view.read32(base + i * block, 0) ==
                          (i == 7 ? 0xA5A5A5A5u : 0x12340000u + i),
                      "interleaved and colliding block reads preserve captured bytes and live holes");
    }
    view.bind(&second);
    for (uint32_t i = 0; i < 64; ++i)
        test::require(view.read32(base + i * block, 0) == 0xA5A5A5A5u,
                      "binding a new command discards every cached snapshot pointer");
    memory.write32(base, 0xDEADBEEF, 0);
    view.bind(nullptr);
    test::require(view.read32(base, 0) == 0xDEADBEEF,
                  "unbinding cached captures restores current live bytes");
}

void check_used_vertex_capture() {
    GuestMemory memory;
    constexpr uint32_t base = 0x50000;
    memory.map(base, 0x4000, {true, true, false});
    for (const uint32_t stride : {0u, 16u, 32u}) {
        memory.fill(base, 0x4000, std::array<uint8_t, 3>{17, 29, 43}, 0);
        const drawprep::StreamKey key{base, stride, 4, 29, 0, 0, 0, 32, 8, 128};
        uint64_t begin = 0, end = 0;
        test::require(drawprep::stream_span(key, begin, end), "used stream has a capture span");
        const auto expected = drawprep::raw_stream_signature(memory, key);
        const auto interleaved = drawprep::span_signature_of(memory, begin, end);
        RenderSnapshot snapshot(8);
        snapshot.add(static_cast<uint32_t>(begin), end - begin);
        snapshot.finalize(memory);
        test::require(snapshot.size_bytes() < 0x4000, "used vertices capture less than the full buffer");
        memory.fill(base, 0x4000, std::array<uint8_t, 1>{99}, 0);
        RenderMemory view(memory);
        view.bind(&snapshot);
        test::require(drawprep::raw_stream_signature(view, key) == expected,
                      "used vertex capture preserves attribute data after live writes");
        test::require(drawprep::span_signature_of(view, begin, end) == interleaved,
                      "used vertex capture includes interleaved signature bytes");
        test::require(view.misses() == 0, "used vertex reads need no live fallback");
    }
}

void check_shared_shader_captures() {
    GuestMemory memory;
    constexpr uint32_t base = 0x90000;
    memory.map(base, 0x4000, {true, true, false});
    memory.fill(base, 0x4000, std::array<uint8_t, 1>{17}, 0);
    SharedShaderCaptures cache;
    RenderSnapshot first(8), same(8), changed(8);
    test::require(cache.add(memory, first, base + 240, 80), "shared capture spans blocks");
    test::require(cache.add(memory, same, base + 240, 80) &&
                      first.shared[0] == same.shared[0],
                  "unchanged bytes reuse immutable shader storage");
    memory.write32(base + 252, 0x12345678, 0);
    test::require(cache.add(memory, changed, base + 240, 80) &&
                      first.shared[0] != changed.shared[0],
                  "shader rewrite at the same address creates new storage");
    RenderMemory view(memory);
    view.bind(&first);
    test::require(view.read32(base + 252, 0) == 0x11111111,
                  "queued shader captures survive later writes");
    view.bind(&changed);
    test::require(view.read32(base + 252, 0) == 0x12345678 && view.misses() == 0,
                  "new shader capture reads the updated captured bytes");
    test::require(changed.flat_span(base + 240, 80) != nullptr,
                  "shared captures support direct bulk spans");
    memory.write32(base + 252, 0x55667788, 0);
    changed.add(base, 256);
    changed.finalize(memory);
    view.bind(&changed);
    test::require(view.read32(base + 252, 0) == 0x55667788,
                  "local draw capture takes precedence over shared storage");
    std::array<uint8_t, 80> mixed{};
    view.read_bytes(base + 240, mixed, 0);
    test::require(changed.flat_span(base + 240, 80) == nullptr &&
                      mixed[12] == 0x55 && mixed[15] == 0x88 && mixed[16] == 17,
                  "bulk reads preserve precedence across local and shared blocks");
    test::require(!cache.add(memory, changed, base + 0x4000, 256),
                  "unmapped shaders retain the normal capture fallback");
    test::require(cache.stats().hits == 1 && cache.stats().misses == 2 &&
                      cache.stats().compared == 1024 && cache.stats().copied == 1024,
                  "shader capture stats separate exact validation from new copies");
    cache = SharedShaderCaptures{};
    view.bind(&first);
    test::require(view.read32(base + 252, 0) == 0x11111111,
                  "cache eviction does not invalidate queued captures");
}

void check_shared_vertex_captures(uint32_t shift) {
    GuestMemory memory;
    constexpr uint32_t base = 0x100000;
    const uint32_t block = 1u << shift;
    memory.map(base, block * 8, {true, true, false});
    memory.fill(base, block * 8, std::array<uint8_t, 1>{23}, 0);
    // Two entries force eviction while an older draw still owns its bytes.
    SharedBufferCaptures cache(2, block * 4, block * 2);
    RenderSnapshot first(shift), same(shift), rewritten(shift), overlap(shift);
    test::require(cache.add(memory, first, base + 3, block * 2 - 3) &&
                      cache.add(memory, same, base + 3, block * 2 - 3) &&
                      first.shared[0] == same.shared[0],
                  "unchanged vertex ranges reuse exact immutable captures");
    memory.write32(base + block - 2, 0x12345678, 0);
    test::require(cache.add(memory, rewritten, base + 3, block * 2 - 3) &&
                      first.shared[0] != rewritten.shared[0],
                  "cross-block vertex rewrite creates independent capture");
    test::require(cache.add(memory, overlap, base + block, block * 2),
                  "overlapping vertex ranges may share separate captures");
    rewritten.shared.push_back(overlap.shared[0]);
    rewritten.add(base + block, block);
    rewritten.finalize(memory);
    memory.fill(base, block * 8, std::array<uint8_t, 1>{99}, 0);
    RenderMemory view(memory);
    view.bind(&first);
    test::require(view.read32(base + block - 2, 0) == 0x17171717,
                  "queued vertices survive same-address guest rewrites");
    view.bind(&rewritten);
    std::array<uint8_t, 4> mixed{};
    view.read_bytes(base + block - 2, mixed, 0);
    test::require(mixed == std::array<uint8_t, 4>{0x12, 0x34, 0x56, 0x78} &&
                      view.misses() == 0,
                  "mixed local and shared vertex blocks preserve captured bytes");
    RenderSnapshot later(shift);
    test::require(cache.add(memory, later, base + block * 4, block * 2) &&
                      cache.add(memory, later, base + block * 6, block * 2),
                  "vertex cache permits bounded eviction");
    view.bind(&first);
    test::require(view.read32(base, 0) == 0x17171717,
                  "vertex cache eviction preserves pending draw ownership");
    test::require(!cache.add(memory, later, base, block * 3) &&
                      !cache.add(memory, later, base + block * 8, block) &&
                      !cache.add(memory, later, 0xFFFFFFF0, 32),
                  "oversized unmapped and wrapping vertices require ordinary capture fallback");
    GuestMemory partial;
    partial.map(base + 64, 64, {true, true, false});
    test::require(!cache.add(partial, later, base + 64, 64),
                  "partial vertex capture blocks retain ordinary capture fallback");
}

void check_capture_traffic(uint32_t shift) {
    const uint32_t block = 1u << shift;
    GuestMemory memory;
    memory.map(0x10000, block * 4, {true, true, false});
    RenderSnapshot snapshot(shift);
    SnapshotTraffic traffic;
    const auto add = [&](SnapshotTraffic::Kind kind, uint32_t at, uint64_t bytes) {
        snapshot.add(at, bytes);
        traffic.add(kind, at, bytes, shift);
    };
    add(SnapshotTraffic::shaders, 0x10000 + 3, block * 2 - 3);
    add(SnapshotTraffic::shaders, 0x10000 + 4, 4); // same-class duplicate
    add(SnapshotTraffic::uniforms, 0x10000 + block + 5, 7); // overlap
    add(SnapshotTraffic::indices, 0x10000 + 2 * block, 16);
    add(SnapshotTraffic::textures, 0x30000000, block); // unmapped request
    snapshot.add(0x10000 + block * 3, 1); // intentionally unclassified
    snapshot.finalize(memory);
    SnapshotTraffic::Totals totals;
    traffic.account(snapshot, totals);
    test::require(totals.copied == snapshot.bytes.size() &&
                      totals.exclusive[SnapshotTraffic::shaders] == block &&
                      totals.exclusive[SnapshotTraffic::indices] == block &&
                      totals.overlap == block && totals.unknown == block,
                  "capture attribution counts actual blocks, duplicate classes and overlaps exactly");
    test::require(totals.exclusive[SnapshotTraffic::textures] == 0 &&
                      totals.requested[SnapshotTraffic::textures] == block,
                  "unmapped requests are distinct from actual copied traffic");
    uint64_t accounted = totals.overlap + totals.unknown;
    for (const auto bytes : totals.exclusive) accounted += bytes;
    test::require(accounted == totals.copied,
                  "exclusive classes plus overlap and unknown equal total copied bytes");
}

// csrender stage 2c: a live RenderMemory with a SnapView overlay serves reads
// inside a copied range from the copy (bytes at queue time) and everything
// else live, for every read form the renderer uses.
void check_live_overlay() {
    GuestMemory memory;
    memory.map(0x30000, 0x2000, {true, true, false});
    for (uint32_t i = 0; i < 0x2000; i += 4) memory.write32(0x30000 + i, 0x01000000u + i, 0);
    // queue time: copy [0x30100, 0x30140) (a "uniform block")
    rthread::SnapArena arena(4096);
    uint64_t offset = 0;
    uint8_t* to = arena.alloc(0x40, 1, [] { return uint64_t{0}; },
                              [](uint64_t) { return true; }, &offset);
    test::require(to != nullptr, "copy fits");
    memory.read_bytes(0x30100, std::span<uint8_t>(to, 0x40), 0);
    const std::array<rthread::SnapRange, 1> ranges{{{0x30100, 0x40, offset}}};
    // the guest overwrites the block and its neighbour after queuing
    memory.fill(0x30000, 0x2000, std::array<uint8_t, 1>{0xEE}, 0);
    RenderMemory view(memory);
    const rthread::SnapView snap(ranges.data(), ranges.size(), arena.base());
    view.overlay(&snap);
    test::require(view.read32(0x30104, 0) == 0x01000104u, "read32 from the copy");
    test::require(view.read16(0x30106, 0) == 0x0104u, "read16 from the copy");
    test::require(view.read8(0x30107, 0) == 0x04u, "read8 from the copy");
    std::array<uint8_t, 8> bytes{};
    view.read_bytes(0x30138, bytes, 0);
    test::require(bytes[0] == 0x01 && bytes[3] == 0x38 && bytes[7] == 0x3C,
                  "read_bytes inside the copy");
    const uint8_t* span = view.flat_span(0x30100, 0x40);
    test::require(span == to, "flat_span of the copied range is the copy");
    bool visited = false;
    view.visit_bytes(0x30120, 0x10, 0, [&](const uint8_t* data, size_t size) {
        visited = size == 0x10 && data == to + 0x20;
    });
    test::require(visited, "visit_bytes over the copy");
    test::require(view.read32(0x30140, 0) == 0xEEEEEEEEu, "past the copy: live");
    view.read_bytes(0x3013C, bytes, 0);
    test::require(bytes[0] == 0xEE, "a read crossing the copy's end is live as a whole");
    view.overlay(nullptr);
    test::require(view.read32(0x30104, 0) == 0xEEEEEEEEu, "unbound: live");
    const rthread::SnapView empty;
    view.overlay(&empty);
    test::require(view.read32(0x30104, 0) == 0xEEEEEEEEu, "empty view: live");
}

// csrender stage 2d VERIFY: with a ReadCheck set, every read form reports the
// bytes it returned and whether the copies served it. The shadow (whole bound
// range, record time) is [0x30100, 0x30200); the narrowed copy covers only
// [0x30100, 0x30140). Reads inside the copy match the shadow; a read of the
// shadow outside the copy is a coverage miss and, after the guest rewrite,
// a mismatch; reads outside the shadow are not checked.
void check_read_check() {
    GuestMemory memory;
    memory.map(0x30000, 0x2000, {true, true, false});
    for (uint32_t i = 0; i < 0x2000; i += 4) memory.write32(0x30000 + i, 0x01000000u + i, 0);
    rthread::SnapArena arena(4096), shadow_arena(4096);
    uint64_t offset = 0, shadow_offset = 0;
    uint8_t* to = arena.alloc(0x40, 1, [] { return uint64_t{0}; },
                              [](uint64_t) { return true; }, &offset);
    uint8_t* sh = shadow_arena.alloc(0x100, 1, [] { return uint64_t{0}; },
                                     [](uint64_t) { return true; }, &shadow_offset);
    memory.read_bytes(0x30100, std::span<uint8_t>(to, 0x40), 0);
    memory.read_bytes(0x30100, std::span<uint8_t>(sh, 0x100), 0);
    const std::array<rthread::SnapRange, 1> ranges{{{0x30100, 0x40, offset}}};
    const std::array<rthread::SnapRange, 1> shadow_ranges{{{0x30100, 0x100, shadow_offset}}};
    const std::array<uint8_t, 1> kinds{{rthread::kSnapBlock}};
    RenderMemory view(memory);
    const rthread::SnapView snap(ranges.data(), ranges.size(), arena.base());
    const rthread::SnapView shadow(shadow_ranges.data(), shadow_ranges.size(), shadow_arena.base());
    rthread::ReadCheck check;
    // draw 1: guest memory unchanged; one read outside the copy (miss, not bad)
    check.begin(&shadow, kinds.data());
    view.overlay(&snap);
    view.check(&check);
    test::require(view.read32(0x30104, 0) == 0x01000104u, "checked read32 returns the copy");
    test::require(view.read16(0x30106, 0) == 0x0104u && view.read8(0x30107, 0) == 0x04u,
                  "checked read16 / read8");
    std::array<uint8_t, 8> bytes{};
    view.read_bytes(0x30138, bytes, 0);
    test::require(view.flat_span(0x30100, 0x40) == to, "checked flat_span is the copy");
    view.visit_bytes(0x30120, 0x10, 0, [](const uint8_t*, size_t) {});
    test::require(view.read32(0x30180, 0) == 0x01000180u, "outside the copy: live");
    test::require(view.read32(0x30400, 0) == 0x01000400u, "outside the shadow: live, unchecked");
    view.check(nullptr);
    view.overlay(nullptr);
    check.end();
    test::require(check.bad(rthread::kSnapBlock) == 0, "unchanged memory: no mismatch");
    test::require(check.miss(rthread::kSnapBlock) == 1, "read outside the copy: coverage miss");
    test::require(check.checked() == 7, "six reads inside the shadow plus the miss");
    test::require(check.read_bytes(rthread::kSnapBlock) == 4 + 2 + 1 + 8 + 0x40 + 0x10 + 4,
                  "bytes read per class (stage 2e read_kb)");
    // draw 2: the guest rewrote the block after queuing
    memory.fill(0x30000, 0x2000, std::array<uint8_t, 1>{0xEE}, 0);
    check.begin(&shadow, kinds.data());
    view.overlay(&snap);
    view.check(&check);
    test::require(view.read32(0x30110, 0) == 0x01000110u, "copy still holds queue-time bytes");
    view.check(nullptr);
    view.overlay(nullptr);
    check.end();
    test::require(check.bad(rthread::kSnapBlock) == 0, "read served by the copy: no mismatch");
    check.begin(&shadow, kinds.data());
    view.overlay(&snap);
    view.check(&check);
    std::array<uint8_t, 0x10> live{};
    view.read_bytes(0x301F0, live, 0);
    bool chunks = false;
    view.visit_bytes(0x30180, 0x20, 0, [&](const uint8_t* data, size_t) { chunks = data[0] == 0xEE; });
    view.check(nullptr);
    view.overlay(nullptr);
    check.end();
    test::require(chunks && live[0] == 0xEE, "live reads return the new bytes");
    test::require(check.bad(rthread::kSnapBlock) == 1 && check.first_bad_address() == 0x301F0,
                  "live read of a rewritten shadow range: one bad draw");
    test::require(check.draws() == 3, "draws counted");
}

int main() {
    check_live_overlay();
    check_read_check();
    check_capture_traffic(8);
    check_capture_traffic(12);
    check_compacted_capture_runs(8);
    check_compacted_capture_runs(12);
    check_shared_shader_captures();
    check_shared_vertex_captures(8);
    check_shared_vertex_captures(12);
    check_used_vertex_capture();
    check_lookup_lifetime(8);
    check_lookup_lifetime(12);
    check_range_union(8);
    check_range_union(12);
    check_partial_capture(12);
    check_partial_capture(8);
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
    GuestMemory large_memory;
    constexpr uint32_t large_size = 0x110000;
    large_memory.map(0x100000, large_size, {true, true, false});
    large_memory.fill(0x100000, large_size,
                      std::array<uint8_t, 3>{0x12, 0x34, 0x56}, 0);
    RenderSnapshot large_run(8);
    large_run.add(0x100000, large_size);
    large_run.finalize(large_memory);
    const auto* large_bytes = large_run.flat_span(0x100000, large_size);
    test::require(large_bytes != nullptr,
                  "capture remains contiguous across bulk-copy run limits");
    for (uint32_t i = 0; i < large_size; ++i)
        test::require(large_bytes[i] == std::array<uint8_t, 3>{0x12, 0x34, 0x56}[i % 3],
                      "large captures retain every byte across run boundaries");
}

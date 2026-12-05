// heapscan NWIIU_SCAN_COPY_FAST=1: the scan-copy CPU work must give the same
// bytes as the reference path: the renderer's sRGB encode into a reused
// buffer in parallel bands, the band-parallel de-tile helper, and the in-place
// guest scan-buffer write (GX2CopyColorBufferToScanBuffer through the HLE).
// Synthetic surfaces only. Env is set in main() before any runtime code reads it.
#include "runtime/cafe_runtime.h"
#include "runtime/executor.h"
#include "runtime/gx2_runtime.h"
#include "runtime/gx2_scan_convert.h"
#include "test_support.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {
using nwii::runtime::CPUContext;
using nwii::runtime::CafeRuntime;
using nwii::runtime::ExecutionImage;
using nwii::runtime::Executor;
using nwii::runtime::GuestFault;
using nwii::runtime::HostFormat;

void test_encode_into() {
    std::mt19937 rng(11);
    struct F {
        HostFormat f;
        uint32_t bpt;
    };
    const F formats[] = {{HostFormat::r11g11b10f, 4}, {HostFormat::rgba16f, 8},
                         {HostFormat::rgb10a2, 4},    {HostFormat::rgba8, 4},
                         {HostFormat::r16f, 2},       {HostFormat::rgba32f, 16}};
    for (int table = 0; table < 2; ++table) {
        nwii::runtime::set_scan_rgb10_table_for_test(table == 1);
        for (const auto& fm : formats) {
            for (size_t texels : {size_t{1}, size_t{63}, size_t{255}, size_t{257},
                                  size_t{4096 + 3}, size_t{640 * 360}}) {
                std::vector<uint8_t> raw(texels * fm.bpt);
                for (auto& b : raw) b = static_cast<uint8_t>(rng());
                const auto ref = nwii::runtime::encode_raw_to_srgb_rgba8(fm.f, fm.bpt, raw.data(), texels);
                for (size_t bands : {size_t{1}, size_t{4}, size_t{7}}) {
                    // Reused buffer of another size holding garbage.
                    std::vector<uint8_t> out((texels + 5) * 4 * (bands % 2 ? 1 : 0) + 3, 0xAB);
                    nwii::runtime::encode_raw_to_srgb_rgba8_into(fm.f, fm.bpt, raw.data(), texels,
                                                                 out, bands);
                    test::require(out == ref, "encode_into == encode (format " +
                                                  std::to_string(static_cast<int>(fm.f)) +
                                                  ", texels " + std::to_string(texels) +
                                                  ", bands " + std::to_string(bands) + ")");
                }
            }
        }
    }
    nwii::runtime::set_scan_rgb10_table_for_test(false);
}

void test_offsets_parallel() {
    std::mt19937 rng(12);
    for (int round = 0; round < 40; ++round) {
        const uint32_t w = 1 + rng() % 700;
        const uint32_t h = 1 + rng() % 400;
        const uint32_t pitch = w + (rng() % 3 == 0 ? 0 : rng() % 64);
        const uint32_t src_size = 4 * (1 + rng() % 20000);
        std::vector<uint8_t> src(src_size);
        for (auto& b : src) b = static_cast<uint8_t>(rng());
        std::vector<uint32_t> table(static_cast<size_t>(w) * h);
        for (auto& t : table) t = 4 * (rng() % (src_size / 4));
        const bool bgra = rng() % 2;
        std::vector<uint8_t> ref(static_cast<size_t>(pitch) * h * 4, 0);
        nwii::runtime::scan_apply_offsets(table.data(), src.data(), ref.data(), w, h, pitch, bgra);
        for (size_t bands : {size_t{1}, size_t{4}, size_t{5}}) {
            std::vector<uint8_t> out(ref.size(), 0xCD);  // the guest buffer's old bytes
            nwii::runtime::scan_apply_offsets_parallel(table.data(), src.data(), out.data(), w, h,
                                                       pitch, bgra, bands);
            test::require(out == ref, "parallel de-tile == zeroed scratch + de-tile (incl. padding)");
        }
    }
}

// GX2CopyColorBufferToScanBuffer through the HLE on a synthetic tiled colour
// buffer; reference (fast off) vs fast in two runtimes.
constexpr uint32_t kReturn = 0x02000000;
constexpr uint32_t kSetTv = 0xC00069C8;
constexpr uint32_t kCopy = 0xC0006110;
constexpr uint32_t kColorBuffer = 0x2C000000;
constexpr uint32_t kColorImage = 0x2C010000;
constexpr uint32_t kTv = 0x3C000000;
constexpr uint32_t kTvSize = 0x0012C000;  // 640 x 480 x 4

struct Rig {
    ExecutionImage image;
    std::unique_ptr<CafeRuntime> runtime;
    std::unique_ptr<Executor> executor;
    Rig(uint32_t mode, uint32_t format, uint32_t swizzle, uint32_t color_image, uint32_t seed,
        bool readonly_tv = false) {
        constexpr std::array<uint8_t, 4> branch{0x48, 0, 0, 0};
        image.memory.map(kReturn, 4, {true, false, true}, branch);
        image.memory.map(kColorBuffer, 0x9C, {true, true, false});
        image.memory.map(kColorImage, 0x40000, {true, true, false});
        image.memory.map(kTv, kTvSize, {true, !readonly_tv, false});
        auto& m = image.memory;
        const uint32_t w = 256, h = 128, image_size = w * h * 4;
        m.write32(kColorBuffer + 0x04, w, 0);
        m.write32(kColorBuffer + 0x08, h, 0);
        m.write32(kColorBuffer + 0x0C, 1, 0);
        m.write32(kColorBuffer + 0x10, 1, 0);
        m.write32(kColorBuffer + 0x14, format, 0);
        m.write32(kColorBuffer + 0x20, image_size, 0);
        m.write32(kColorBuffer + 0x24, color_image, 0);
        m.write32(kColorBuffer + 0x30, mode, 0);
        m.write32(kColorBuffer + 0x34, swizzle, 0);
        m.write32(kColorBuffer + 0x3C, w, 0);
        m.write32(kColorBuffer + 0x7C, 1, 0);
        std::mt19937 rng(seed);
        std::vector<uint8_t> pixels(image_size);
        for (auto& b : pixels) b = static_cast<uint8_t>(rng());
        m.write_bytes(color_image, pixels, 0);
        // The scan buffer's previous contents (must be fully overwritten).
        std::vector<uint8_t> old(kTvSize, 0x5A);
        if (color_image != kTv && !readonly_tv) m.write_bytes(kTv, old, 0);
        image.imports.emplace(kSetTv, nwii::runtime::ImportTarget{"gx2", "GX2SetTVBuffer"});
        image.imports.emplace(kCopy, nwii::runtime::ImportTarget{
                                         "gx2", "GX2CopyColorBufferToScanBuffer"});
        runtime = std::make_unique<CafeRuntime>(image);
        executor = std::make_unique<Executor>(image);
        runtime->register_imports(*executor);
        call(kSetTv, kTv, kTvSize, 1, 0x1A, 1);
    }
    nwii::runtime::StopCategory call(uint32_t pc, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0,
                                     uint32_t d = 0, uint32_t e = 0) {
        CPUContext cpu;
        cpu.pc = pc;
        cpu.lr = kReturn;
        cpu.gpr[3] = a;
        cpu.gpr[4] = b;
        cpu.gpr[5] = c;
        cpu.gpr[6] = d;
        cpu.gpr[7] = e;
        return executor->run(cpu, 1).category;
    }
    std::vector<uint8_t> tv() {
        std::vector<uint8_t> out(kTvSize);
        image.memory.read_bytes(kTv, out, 0);
        return out;
    }
};

void test_guest_scan_copy() {
    uint32_t seed = 100;
    for (uint32_t mode : {1u, 2u, 4u}) {
        for (uint32_t format : {0x1Au, 0x19u}) {
            for (uint32_t swizzle : {0u, 0x00050000u}) {
                ++seed;
                nwii::runtime::scan_copy_fast_override() = 0;
                Rig ref(mode, format, swizzle, kColorImage, seed);
                ref.call(kCopy, kColorBuffer, 1);
                nwii::runtime::scan_copy_fast_override() = 1;
                Rig fast(mode, format, swizzle, kColorImage, seed);
                fast.call(kCopy, kColorBuffer, 1);
                fast.call(kCopy, kColorBuffer, 1);  // second copy reuses the table
                test::require(ref.runtime->gx2().scan_copy_fast_count() == 0 &&
                                  fast.runtime->gx2().scan_copy_fast_count() == 2,
                              "fast path taken only when on");
                test::require(ref.tv() == fast.tv(),
                              "in-place guest scan copy == reference bytes (mode " +
                                  std::to_string(mode) + ", format " + std::to_string(format) +
                                  ")");
            }
        }
    }
    // Colour image overlapping the scan buffer: the fast path steps aside
    // (reading while writing would differ) and the reference runs.
    nwii::runtime::scan_copy_fast_override() = 0;
    Rig ref(4, 0x1A, 0, kTv, 7);
    ref.call(kCopy, kColorBuffer, 1);
    nwii::runtime::scan_copy_fast_override() = 1;
    Rig fast(4, 0x1A, 0, kTv, 7);
    fast.call(kCopy, kColorBuffer, 1);
    test::require(fast.runtime->gx2().scan_copy_fast_count() == 0 && ref.tv() == fast.tv(),
                  "overlapping source and scan buffer use the reference path");
    // A scan buffer that is not writable stops the guest the same way on both
    // paths (the write is validated before anything is written).
    std::array<nwii::runtime::StopCategory, 2> stops{};
    for (int on = 0; on < 2; ++on) {
        nwii::runtime::scan_copy_fast_override() = on;
        Rig r(4, 0x1A, 0, kColorImage, 9, true);
        try {
            stops[on] = r.call(kCopy, kColorBuffer, 1);
        } catch (const GuestFault&) {
            stops[on] = nwii::runtime::StopCategory::guest_fault;
        }
        test::require(r.runtime->gx2().scan_copy_fast_count() == 0,
                      "nothing counted as a fast copy when the write faults");
    }
    test::require(stops[0] == stops[1] && stops[0] != nwii::runtime::StopCategory::instruction_budget,
                  "read-only scan buffer: same guest stop on both paths");
    nwii::runtime::scan_copy_fast_override() = -1;
}
}  // namespace

int main() {
    setenv("NWIIU_SCAN_COPY_TABLE", "1", 1);
    setenv("NWIIU_GMEM_FAST", "1", 1);  // the in-place path needs the arena
    test_encode_into();
    test_offsets_parallel();
    test_guest_scan_copy();
    std::puts("scan_copy_fast_test OK");
    return 0;
}

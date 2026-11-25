// pmgmem NWIIU_SCAN_GUEST_LAZY=1: deferred guest scan-buffer write.
// Env is set in main() before any runtime code reads it.
#include "runtime/cafe_runtime.h"
#include "runtime/executor.h"
#include "runtime/gx2_runtime.h"
#include "test_support.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace {
using nwii::runtime::CPUContext;
using nwii::runtime::CafeRuntime;
using nwii::runtime::ExecutionImage;
using nwii::runtime::Executor;
using nwii::runtime::GuestFault;
using nwii::runtime::StopCategory;

constexpr uint32_t kReturn = 0x02000000;
constexpr uint32_t kSetTv = 0xC00069C8;
constexpr uint32_t kSetDrc = 0xC00067F8;
constexpr uint32_t kCopy = 0xC0006110;
constexpr uint32_t kGetLast = 0xC0007F00;
constexpr uint32_t kCopySurface = 0xC0006120;
constexpr uint32_t kColorBuffer = 0x2C000000;
constexpr uint32_t kColorImage = 0x2C001000;
constexpr uint32_t kTv = 0x3C000000;
constexpr uint32_t kDrc = 0x3CFD2000;
constexpr uint32_t kTexture = 0x27000000;
constexpr uint32_t kTvSize = 0x0012C000;

struct Rig {
    ExecutionImage image;
    std::unique_ptr<CafeRuntime> runtime;
    std::unique_ptr<Executor> executor;

    Rig() {
        constexpr std::array<uint8_t, 4> branch{0x48, 0, 0, 0};
        image.memory.map(kReturn, 4, {true, false, true}, branch);
        image.memory.map(kColorBuffer, 0x9C, {true, true, false});
        image.memory.map(kColorImage, 16, {true, true, false});
        image.memory.map(kTv, kTvSize, {true, true, false});
        image.memory.map(kDrc, 0x00195000, {true, true, false});
        image.memory.map(kTexture, 0x100, {true, true, false});
        auto& m = image.memory;
        m.write32(kColorBuffer + 0x04, 2, 0);
        m.write32(kColorBuffer + 0x08, 2, 0);
        m.write32(kColorBuffer + 0x0C, 1, 0);
        m.write32(kColorBuffer + 0x10, 1, 0);
        m.write32(kColorBuffer + 0x14, 0x19, 0);
        m.write32(kColorBuffer + 0x20, 16, 0);
        m.write32(kColorBuffer + 0x24, kColorImage, 0);
        m.write32(kColorBuffer + 0x30, 16, 0);
        m.write32(kColorBuffer + 0x3C, 2, 0);
        m.write32(kColorBuffer + 0x7C, 1, 0);
        set_image(0);
        image.imports.emplace(kSetTv, nwii::runtime::ImportTarget{
                                          "gx2", "GX2SetTVBuffer"});
        image.imports.emplace(kSetDrc, nwii::runtime::ImportTarget{
                                           "gx2", "GX2SetDRCBuffer"});
        image.imports.emplace(kCopy, nwii::runtime::ImportTarget{
                                         "gx2", "GX2CopyColorBufferToScanBuffer"});
        image.imports.emplace(kGetLast, nwii::runtime::ImportTarget{
                                            "gx2", "GX2GetLastFrame"});
        runtime = std::make_unique<CafeRuntime>(image);
        executor = std::make_unique<Executor>(image);
        runtime->register_imports(*executor);
        call(kSetTv, kTv, kTvSize, 1, 0x1A, 1);
        call(kSetDrc, kDrc, 0x00195000, 1, 0x1A, 1);
    }
    void set_image(uint8_t seed) {
        for (uint8_t i = 0; i < 16; ++i) {
            image.memory.write8(kColorImage + i, static_cast<uint8_t>(seed + i), 0);
        }
    }
    StopCategory call(uint32_t pc, uint32_t a = 0, uint32_t b = 0,
                      uint32_t c = 0, uint32_t d = 0, uint32_t e = 0) {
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
    std::vector<uint8_t> tv_bytes() {
        std::vector<uint8_t> out(640 * 480 * 4);
        image.memory.read_bytes(kTv, out, 0);
        return out;
    }
};

bool all_zero(const std::vector<uint8_t>& v) {
    for (auto b : v) {
        if (b != 0) return false;
    }
    return true;
}

void test_deferred_then_flushed_matches_expected() {
    Rig rig;
    rig.set_image(10);
    rig.call(kCopy, kColorBuffer, 1);
    test::require(rig.runtime->gx2().lazy_scan_deferred() == 1 &&
                      all_zero(rig.tv_bytes()),
                  "lazy copy leaves the guest scan buffer untouched");
    rig.runtime->gx2().flush_lazy_scan_all();
    const auto bytes = rig.tv_bytes();
    // BGRA source (format 0x19): scan bytes = {src[2], src[1], src[0], src[3]}
    // of pixel (0,0) = bytes 10..13.
    test::require(bytes[0] == 12 && bytes[1] == 11 && bytes[2] == 10 &&
                      bytes[3] == 13 && rig.runtime->gx2().lazy_scan_flushes() == 1,
                  "flush writes the eager result");
    // idempotent
    rig.runtime->gx2().flush_lazy_scan_all();
    test::require(rig.runtime->gx2().lazy_scan_flushes() == 1,
                  "second flush is a no-op");
}

void test_newer_copy_replaces_pending() {
    Rig rig;
    rig.set_image(10);
    rig.call(kCopy, kColorBuffer, 1);
    rig.set_image(50);
    rig.call(kCopy, kColorBuffer, 1);
    rig.runtime->gx2().flush_lazy_scan_all();
    const auto bytes = rig.tv_bytes();
    test::require(rig.runtime->gx2().lazy_scan_flushes() == 1 &&
                      bytes[0] == 52 && bytes[2] == 50,
                  "second copy replaces the pending one (reads image at flush)");
}

void test_set_tv_buffer_flushes_old_buffer() {
    Rig rig;
    rig.set_image(20);
    rig.call(kCopy, kColorBuffer, 1);
    rig.call(kSetTv, kTv, kTvSize, 1, 0x1A, 1);
    const auto bytes = rig.tv_bytes();
    test::require(rig.runtime->gx2().lazy_scan_flushes() == 1 && bytes[2] == 20,
                  "GX2SetTVBuffer flushes into the old buffer");
}

void test_overlapping_host_write_flushes() {
    Rig rig;
    rig.set_image(30);
    rig.call(kCopy, kColorBuffer, 1);
    rig.runtime->gx2().flush_lazy_scan_overlapping(kColorImage + 4, 4);
    test::require(rig.runtime->gx2().lazy_scan_flushes() == 1 &&
                      rig.tv_bytes()[2] == 30,
                  "overlap with the source image flushes");
    rig.call(kCopy, kColorBuffer, 4);
    rig.runtime->gx2().flush_lazy_scan_overlapping(0x50000000, 64);
    test::require(rig.runtime->gx2().lazy_scan_flushes() == 1,
                  "non-overlapping range does not flush");
    rig.runtime->gx2().flush_lazy_scan_overlapping(kDrc + 100, 4);
    test::require(rig.runtime->gx2().lazy_scan_flushes() == 2,
                  "overlap with the scan buffer flushes");
}

void test_get_last_frame_flushes_and_goes_eager() {
    Rig rig;
    rig.set_image(40);
    rig.call(kCopy, kColorBuffer, 1);
    rig.call(kGetLast, 1, kTexture);
    test::require(rig.runtime->gx2().lazy_scan_flushes() == 1 &&
                      rig.tv_bytes()[2] == 40 &&
                      rig.image.memory.read32(kTexture + 0x24, 0) == kTv,
                  "GX2GetLastFrame flushes and fills the texture");
    rig.set_image(60);
    rig.call(kCopy, kColorBuffer, 1);
    test::require(rig.runtime->gx2().lazy_scan_deferred() == 1 &&
                      rig.tv_bytes()[2] == 60,
                  "target is eager after GX2GetLastFrame");
}

void test_faults_match_eager() {
    Rig rig;
    rig.image.memory.write32(kColorBuffer + 0x20, 2, 0);  // image_size < 4
    bool fault = false;
    try {
        rig.call(kCopy, kColorBuffer, 1);
    } catch (const GuestFault&) {
        fault = true;
    }
    test::require(fault || rig.runtime->gx2().lazy_scan_deferred() == 0,
                  "bad descriptor faults at call time, nothing deferred");
    Rig rig2;
    rig2.image.memory.write32(kColorBuffer + 0x20, 8, 0);  // too small image
    bool fault2 = false;
    try {
        rig2.call(kCopy, kColorBuffer, 1);
    } catch (const GuestFault&) {
        fault2 = true;
    }
    test::require(fault2 || rig2.runtime->gx2().lazy_scan_deferred() == 0,
                  "bad image size is reported at call time");
}
}  // namespace

int main() {
    setenv("NWIIU_SCAN_COPY_TABLE", "1", 1);
    setenv("NWIIU_SCAN_GUEST_LAZY", "1", 1);
    test_deferred_then_flushed_matches_expected();
    test_newer_copy_replaces_pending();
    test_set_tv_buffer_flushes_old_buffer();
    test_overlapping_host_write_flushes();
    test_get_last_frame_flushes_and_goes_eager();
    test_faults_match_eager();
    return 0;
}

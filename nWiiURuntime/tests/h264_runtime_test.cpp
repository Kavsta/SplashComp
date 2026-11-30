// H264DEC* HLE (nWiiURuntime/src/h264_runtime.cpp): drives the registered
// imports exactly as a guest would, using a tiny H.264 clip that the test
// encodes itself with VideoToolbox. No game data is involved.
#include "runtime/cafe_abi.h"
#include "runtime/h264_callback_slots.h"
#include "runtime/machine.h"
#include "runtime/native_movie.h"
#include "test_support.h"

#include <array>
#include <cstdlib>
#include <bit>
#include <cstdint>
#include <cstring>
#include <vector>

#include "runtime/h264_stats.h"

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>
#endif

namespace {
using nwii::runtime::CPUContext;
using nwii::runtime::ExecutionImage;
using nwii::runtime::ImportTarget;
using nwii::runtime::Machine;

constexpr uint32_t kBadStream = 0x1000000;
constexpr uint32_t kInvalidParam = 0x1010000;

constexpr uint32_t kSled = 0x02000000;      // nop sled used as the LR target
constexpr uint32_t kCallback = 0x02001000;  // guest frame callback
constexpr uint32_t kMarker = 0x10001000;    // callback stores r3 here
constexpr uint32_t kWork = 0x10100000;
constexpr uint32_t kWorkSize = 0x20000;
constexpr uint32_t kStream = 0x10200000;
constexpr uint32_t kOutput = 0x10300000;
constexpr uint32_t kUser = 0x10400000;
constexpr uint32_t kExit = 0xC0001000;
constexpr uint32_t kSleep = 0xC0001004;

constexpr uint32_t kInitParam = 0xC0002000;
constexpr uint32_t kSetFptr = 0xC0002004;
constexpr uint32_t kSetUser = 0xC0002008;
constexpr uint32_t kSetPerFrame = 0xC000200C;
constexpr uint32_t kOpen = 0xC0002010;
constexpr uint32_t kBegin = 0xC0002014;
constexpr uint32_t kSetBitstream = 0xC0002018;
constexpr uint32_t kExecute = 0xC000201C;
constexpr uint32_t kEnd = 0xC0002020;
constexpr uint32_t kClose = 0xC0002024;

void map_words(ExecutionImage& image, uint32_t address,
               const std::vector<uint32_t>& words) {
    std::vector<uint8_t> bytes(words.size() * 4);
    for (size_t i = 0; i < words.size(); ++i) {
        bytes[i * 4] = static_cast<uint8_t>(words[i] >> 24);
        bytes[i * 4 + 1] = static_cast<uint8_t>(words[i] >> 16);
        bytes[i * 4 + 2] = static_cast<uint8_t>(words[i] >> 8);
        bytes[i * 4 + 3] = static_cast<uint8_t>(words[i]);
    }
    image.memory.map(address, static_cast<uint32_t>(bytes.size()),
                     {true, false, true}, bytes);
}

ExecutionImage make_image() {
    ExecutionImage image;
    image.stack_base = 0x4FF00000;
    image.stack_top = 0x50000000;
    image.memory.map(image.stack_base, image.stack_top - image.stack_base,
                     {true, true, false});
    std::vector<uint32_t> sled(64, 0x60000000);
    sled.back() = 0x48000000;  // b . (spin; used as the helper thread body)
    map_words(image, kSled, sled);
    // callback: lis r5,0x1000 ; stw r3,0x1000(r5) ; blr
    map_words(image, kCallback,
              {0x3CA01000, 0x90651000, 0x4E800020, 0x60000000});
    image.memory.map(kMarker - 0x1000, 0x2000, {true, true, false});
    image.memory.map(kWork, kWorkSize, {true, true, false});
    image.memory.map(kStream, 0x100000, {true, true, false});
    image.memory.map(kOutput, 0x100000, {true, true, false});
    image.memory.map(kUser, 0x1000, {true, true, false});
    const std::array<std::pair<uint32_t, const char*>, 10> imports{{
        {kInitParam, "H264DECInitParam"},
        {kSetFptr, "H264DECSetParam_FPTR_OUTPUT"},
        {kSetUser, "H264DECSetParam_USER_MEMORY"},
        {kSetPerFrame, "H264DECSetParam_OUTPUT_PER_FRAME"},
        {kOpen, "H264DECOpen"},
        {kBegin, "H264DECBegin"},
        {kSetBitstream, "H264DECSetBitstream"},
        {kExecute, "H264DECExecute"},
        {kEnd, "H264DECEnd"},
        {kClose, "H264DECClose"},
    }};
    for (const auto& [address, name] : imports) {
        image.imports.emplace(address, ImportTarget{"h264", name});
    }
    image.imports.emplace(kExit, ImportTarget{"coreinit", "OSExitThread"});
    image.imports.emplace(kSleep, ImportTarget{"coreinit", "OSSleepTicks"});
    return image;
}

// Calls a guest import like a PPC `bl`, runs until it returns to the sled and
// reports r3.
uint32_t call(Machine& machine, uint32_t import, std::array<uint32_t, 4> args,
              double fpr1 = 0.0) {
    auto& cpu = machine.main_context();
    cpu.running = true;
    cpu.pc = import;
    cpu.lr = kSled;
    for (size_t i = 0; i < args.size(); ++i) cpu.gpr[3 + i] = args[i];
    cpu.fpr[1][0] = std::bit_cast<uint64_t>(fpr1);
    // Execute this import directly: the scheduler may otherwise borrow the
    // main context for a queued callback before the requested import runs.
    machine.executor().run_slice(cpu, cpu.instruction_count + 1,
                                 machine.main_thread_address());
    return cpu.gpr[3];
}

#if defined(__APPLE__)
// Encodes one solid-colour 64x48 keyframe (Y=120 Cb=90 Cr=200, video range)
// and returns it as an Annex B access unit with SPS/PPS in front.
struct Clip {
    std::vector<uint8_t> annexb;
    uint32_t width = 64, height = 48;
};

Clip encode_clip() {
    Clip clip;
    struct Capture {
        std::vector<uint8_t>* out;
        bool ok = false;
    } capture{&clip.annexb};

    VTCompressionSessionRef session{};
    const OSStatus created = VTCompressionSessionCreate(
        nullptr, clip.width, clip.height, kCMVideoCodecType_H264, nullptr,
        nullptr, nullptr,
        [](void* ref, void*, OSStatus status, VTEncodeInfoFlags,
           CMSampleBufferRef sample) {
            auto& cap = *static_cast<Capture*>(ref);
            if (status != 0 || sample == nullptr) return;
            const auto format = CMSampleBufferGetFormatDescription(sample);
            const auto put_nal = [&](const uint8_t* p, size_t n) {
                const uint8_t start[]{0, 0, 0, 1};
                cap.out->insert(cap.out->end(), start, start + 4);
                cap.out->insert(cap.out->end(), p, p + n);
            };
            for (size_t i = 0; i < 2; ++i) {
                const uint8_t* set{};
                size_t size{};
                if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
                        format, i, &set, &size, nullptr, nullptr) == 0) {
                    put_nal(set, size);
                }
            }
            CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample);
            size_t length{};
            char* data{};
            if (CMBlockBufferGetDataPointer(block, 0, nullptr, &length,
                                            &data) != 0) {
                return;
            }
            for (size_t offset = 0; offset + 4 <= length;) {
                uint32_t nal = 0;
                for (int b = 0; b < 4; ++b) {
                    nal = (nal << 8) | static_cast<uint8_t>(data[offset + b]);
                }
                offset += 4;
                if (offset + nal > length) break;
                put_nal(reinterpret_cast<const uint8_t*>(data) + offset, nal);
                offset += nal;
            }
            cap.ok = true;
        },
        &capture, &session);
    test::require(created == 0 && session != nullptr,
                  "VideoToolbox H.264 encoder session for the synthetic clip");
    VTSessionSetProperty(session, kVTCompressionPropertyKey_RealTime,
                         kCFBooleanTrue);
    VTSessionSetProperty(session, kVTCompressionPropertyKey_AllowFrameReordering,
                         kCFBooleanFalse);
    VTSessionSetProperty(session, kVTCompressionPropertyKey_ProfileLevel,
                         kVTProfileLevel_H264_Baseline_AutoLevel);
    VTCompressionSessionPrepareToEncodeFrames(session);

    CVPixelBufferRef pixels{};
    test::require(CVPixelBufferCreate(
                      nullptr, clip.width, clip.height,
                      kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, nullptr,
                      &pixels) == 0,
                  "NV12 source buffer");
    CVPixelBufferLockBaseAddress(pixels, 0);
    for (size_t plane = 0; plane < 2; ++plane) {
        auto* base = static_cast<uint8_t*>(
            CVPixelBufferGetBaseAddressOfPlane(pixels, plane));
        const size_t stride = CVPixelBufferGetBytesPerRowOfPlane(pixels, plane);
        const size_t rows = CVPixelBufferGetHeightOfPlane(pixels, plane);
        for (size_t row = 0; row < rows; ++row) {
            if (plane == 0) {
                std::memset(base + row * stride, 120, clip.width);
            } else {
                for (size_t x = 0; x < clip.width / 2; ++x) {
                    base[row * stride + x * 2] = 90;
                    base[row * stride + x * 2 + 1] = 200;
                }
            }
        }
    }
    CVPixelBufferUnlockBaseAddress(pixels, 0);

    CFMutableDictionaryRef frame_props = CFDictionaryCreateMutable(
        nullptr, 1, &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(frame_props, kVTEncodeFrameOptionKey_ForceKeyFrame,
                         kCFBooleanTrue);
    VTCompressionSessionEncodeFrame(session, pixels,
                                    CMTimeMake(0, 30), CMTimeMake(1, 30),
                                    frame_props, nullptr, nullptr);
    VTCompressionSessionCompleteFrames(session, kCMTimeInvalid);
    CFRelease(frame_props);
    CVPixelBufferRelease(pixels);
    VTCompressionSessionInvalidate(session);
    CFRelease(session);
    test::require(capture.ok && clip.annexb.size() > 16,
                  "the encoder produced an Annex B access unit");
    return clip;
}

void test_decode_delivers_frame_through_callback() {
    const Clip clip = encode_clip();
    auto image = make_image();
    Machine machine(image);
    auto& mem = image.memory;

    test::require(call(machine, kInitParam, {kWorkSize, kWork}) == 0,
                  "H264DECInitParam accepts a sized work buffer");
    test::require(call(machine, kSetFptr, {kWork, kCallback}) == 0,
                  "FPTR_OUTPUT registers the frame callback");
    mem.write32(kUser + 0x800, kUser, 0);
    test::require(call(machine, kSetUser, {kWork, kUser + 0x800}) == 0,
                  "USER_MEMORY is accepted");
    test::require(call(machine, kSetPerFrame, {kWork, 1}) == 0,
                  "OUTPUT_PER_FRAME is accepted");
    test::require(call(machine, kOpen, {kWork}) == 0, "H264DECOpen");
    test::require(call(machine, kBegin, {kWork}) == 0, "H264DECBegin");

    mem.write_bytes(kStream, clip.annexb, 0);
    test::require(call(machine, kSetBitstream,
                       {kWork, kStream,
                        static_cast<uint32_t>(clip.annexb.size()), 0},
                       0.5) == 0,
                  "H264DECSetBitstream");
    // Execute returns (0x80 | 100): frame available, result code 100.
    test::require(call(machine, kExecute, {kWork, kOutput}) == 0xE4,
                  "H264DECExecute decodes a keyframe and reports frame ready");
    test::require(call(machine, kEnd, {kWork}) == 0, "H264DECEnd flushes");
    test::require(call(machine, kClose, {kWork}) == 0, "H264DECClose");

    // The decoded frame is queued as a guest callback; let it run.
    // The callback borrows a ready guest thread once the owner is blocked, so
    // the "game" sleeps like a real movie loop waiting for its frame while a
    // helper thread keeps the scheduler busy.
    // Core 0's default (idle) thread becomes the spinning helper.
    namespace abi = nwii::runtime::abi;
    auto& helper = machine.context(abi::kDefaultThreadCore0);
    helper.pc = kSled;
    helper.running = true;
    machine.resume_thread(abi::kDefaultThreadCore0);
    auto& main = machine.main_context();
    main.running = true;
    main.pc = kSleep;
    main.lr = kSled;
    main.gpr[3] = 0;
    main.gpr[4] = 1000000;
    machine.run(200, 1);
    const uint32_t arg = mem.read32(kMarker, 0);
    test::require(arg != 0, "the guest frame callback ran with an argument");
    // H264OutputCBStruct: frame count, array of result pointers, user param.
    test::require(mem.read32(arg, 0) == 1, "callback reports one frame");
    const uint32_t results = mem.read32(arg + 4, 0);
    const uint32_t frame = mem.read32(results, 0);
    test::require(mem.read32(frame + 0x00, 0) == 100, "frame result code");
    test::require(std::bit_cast<double>(mem.read64(frame + 0x08, 0)) == 0.5,
                  "frame carries the bitstream timestamp");
    test::require(mem.read32(frame + 0x10, 0) == clip.width &&
                      mem.read32(frame + 0x14, 0) == clip.height,
                  "frame width and height");
    const uint32_t pitch = mem.read32(frame + 0x18, 0);
    test::require(pitch >= clip.width && pitch % 256 == 0,
                  "bytes per row is 256-aligned");
    test::require(mem.read32(frame + 0x44, 0) == kOutput,
                  "image pointer is the buffer passed to Execute");

    // NV12 at the output buffer: luma then interleaved CbCr, solid colour.
    const auto near = [](uint8_t value, int expect) {
        return std::abs(static_cast<int>(value) - expect) <= 3;
    };
    test::require(near(mem.read8(kOutput + 5 * pitch + 7, 0), 120) &&
                      near(mem.read8(kOutput + 40 * pitch + 60, 0), 120),
                  "luma plane holds the encoded solid colour");
    const uint32_t chroma = kOutput + pitch * clip.height;
    test::require(near(mem.read8(chroma + 3 * pitch + 6, 0), 90) &&
                      near(mem.read8(chroma + 3 * pitch + 7, 0), 200),
                  "chroma plane holds interleaved Cb/Cr");
}

// Runs Init..End on a fresh machine; returns the callback argument block
// (192 bytes at the first dedicated slot) after `frames` Execute calls.
std::vector<uint8_t> run_session(const Clip& clip, uint32_t frames,
                                 std::vector<uint8_t>* first_output) {
    auto image = make_image();
    Machine machine(image);
    auto& mem = image.memory;
    call(machine, kInitParam, {kWorkSize, kWork});
    call(machine, kSetFptr, {kWork, kCallback});
    mem.write32(kUser + 0x800, kUser, 0);
    call(machine, kSetUser, {kWork, kUser + 0x800});
    call(machine, kSetPerFrame, {kWork, 1});
    call(machine, kOpen, {kWork});
    call(machine, kBegin, {kWork});
    mem.write_bytes(kStream, clip.annexb, 0);
    for (uint32_t i = 0; i < frames; ++i) {
        call(machine, kSetBitstream,
             {kWork, kStream, static_cast<uint32_t>(clip.annexb.size()), 0},
             0.5 + i);
        call(machine, kExecute, {kWork, kOutput});
    }
    call(machine, kEnd, {kWork});
    if (first_output != nullptr) {
        first_output->resize(16);
        mem.read_bytes(kOutput, *first_output, 0);
    }
    std::vector<uint8_t> block(192);
    mem.read_bytes(kWork + 256, block, 0);
    return block;
}

void test_native_movie_tags_and_fallback() {
    namespace nm = nwii::runtime::native_movie;
    const Clip clip = encode_clip();
    nm::set_enabled_for_test(0);
    std::vector<uint8_t> off_out;
    const auto off_block = run_session(clip, 1, &off_out);
    test::require(!nm::decode_tag(off_out).has_value(),
                  "option off: guest buffer holds video, no tag");

    nm::set_enabled_for_test(1);
    nm::set_full_write_for_test(false);
    std::vector<uint8_t> on_out;
    const auto on_block = run_session(clip, 1, &on_out);
    const auto tag = nm::decode_tag(on_out);
    test::require(tag.has_value() && tag->plane == 0, "luma plane tag written");
    const auto frame = nm::store().find(tag->serial);
    test::require(frame != nullptr && frame->width == clip.width &&
                      frame->height == clip.height && frame->timestamp == 0.5 &&
                      frame->output == kOutput,
                  "store holds the frame with size, timestamp and buffer");
    test::require(on_block == off_block,
                  "callback argument block identical to the option-off run");

    // Full-write variant keeps video bytes after the 8 tag bytes.
    nm::set_full_write_for_test(true);
    std::vector<uint8_t> full_out;
    run_session(clip, 1, &full_out);
    test::require(nm::decode_tag(full_out).has_value() &&
                      std::vector<uint8_t>(full_out.begin() + 8, full_out.end()) !=
                          std::vector<uint8_t>(8, 0),
                  "full-write keeps video bytes behind the tag");
    nm::set_full_write_for_test(false);

    // 30 published frames with no identification: later frames are full.
    std::vector<uint8_t> late_out;
    run_session(clip, nm::Store::kFallbackFrames + 2, &late_out);
    test::require(!nm::decode_tag(late_out).has_value(),
                  "after the fallback the frame is written in full, untagged");
    nm::set_enabled_for_test(0);
}
#endif

#if defined(__APPLE__)
void test_buffered_frames_keep_presentation_order_and_flush_tail() {
    const Clip clip = encode_clip();
    auto image = make_image();
    Machine machine(image);
    auto& mem = image.memory;
    call(machine, kInitParam, {kWorkSize, kWork});
    call(machine, kSetFptr, {kWork, kCallback});
    call(machine, kOpen, {kWork});
    call(machine, kBegin, {kWork});
    mem.write_bytes(kStream, clip.annexb, 0);
    // Each keyframe has distinct output storage and an intentionally reordered
    // PTS, so this checks callback metadata as well as buffering and End flush.
    constexpr std::array<double, 9> pts{0, 100, 33, 67, 200, 133, 167, 267, 233};
    for (size_t i = 0; i < pts.size(); ++i) {
        call(machine, kSetBitstream,
             {kWork, kStream, static_cast<uint32_t>(clip.annexb.size())}, pts[i]);
        test::require(call(machine, kExecute,
                           {kWork, kOutput + static_cast<uint32_t>(i) * 0x10000}) == 0xE4,
                      "buffered Execute succeeds");
        if (i < 5) {
            test::require(mem.read32(kWork + 256, 0) == 0,
                          "buffered mode withholds its first five callbacks");
        }
    }
    test::require(mem.read32(kWork + 256 + 4 * 192, 0) == 0,
                  "buffered Execute leaves five frames for End");
    test::require(call(machine, kEnd, {kWork}) == 0, "End flushes buffered tail");
    constexpr std::array<size_t, 9> order{0, 2, 3, 1, 5, 6, 4, 8, 7};
    for (size_t i = 0; i < order.size(); ++i) {
        const uint32_t result = kWork + 256 + static_cast<uint32_t>(i) * 192 + 32;
        test::require(std::bit_cast<double>(mem.read64(result + 8, 0)) == pts[order[i]],
                      "buffered callbacks carry ascending presentation timestamps");
        test::require(mem.read32(result + 0x44, 0) == kOutput + order[i] * 0x10000,
                      "reordering preserves the corresponding output buffer");
    }
    call(machine, kClose, {kWork});
}

// Long movies outlive the callback-argument pool: the smallest legal work
// buffer (4096 bytes) holds 20 slots, so frames 20..24 must reuse slots 0..4
// instead of being dropped (H264-CALLBACK-POOL-EXHAUSTED stalled the movie).
void test_callback_pool_wraps_for_long_movies() {
    namespace h264 = nwii::runtime::h264;
    static_assert(h264::callback_slot_count(4096) == 20);
    static_assert(h264::callback_slot_count(256) == 0);
    static_assert(h264::callback_slot(20, 20) == 0 && h264::callback_slot(24, 20) == 4);
    static_assert(h264::callback_argument(0x1000, 2) == 0x1000 + 256 + 2 * 192);
    const Clip clip = encode_clip();
    auto image = make_image();
    Machine machine(image);
    auto& mem = image.memory;
    constexpr uint32_t kSmallWork = 4096;
    test::require(call(machine, kInitParam, {kSmallWork, kWork}) == 0,
                  "InitParam accepts the minimum work buffer");
    call(machine, kSetFptr, {kWork, kCallback});
    call(machine, kSetPerFrame, {kWork, 1});
    call(machine, kOpen, {kWork});
    call(machine, kBegin, {kWork});
    mem.write_bytes(kStream, clip.annexb, 0);
    constexpr uint32_t kFrames = 25;
    for (uint32_t i = 0; i < kFrames; ++i) {
        call(machine, kSetBitstream,
             {kWork, kStream, static_cast<uint32_t>(clip.annexb.size())},
             static_cast<double>(i));
        test::require(call(machine, kExecute, {kWork, kOutput}) == 0xE4,
                      "per-frame Execute succeeds past the pool size");
    }
    for (uint32_t slot = 0; slot < 5; ++slot) {
        const uint32_t result = h264::callback_argument(kWork, slot) + 32;
        test::require(std::bit_cast<double>(mem.read64(result + 8, 0)) ==
                          static_cast<double>(20 + slot),
                      "frames past the pool reuse the oldest callback slots");
    }
    const uint32_t kept = h264::callback_argument(kWork, 5) + 32;
    test::require(std::bit_cast<double>(mem.read64(kept + 8, 0)) == 5.0,
                  "slots not yet reused keep their frame");
    call(machine, kEnd, {kWork});
    call(machine, kClose, {kWork});
}

void test_synchronous_h264_output_completes_before_execute_returns() {
    const Clip clip = encode_clip();
    auto image = make_image();
    Machine machine(image);
    auto& mem = image.memory;
    call(machine, kInitParam, {kWorkSize, kWork});
    call(machine, kSetFptr, {kWork, kCallback});
    call(machine, kSetPerFrame, {kWork, 1});
    call(machine, kOpen, {kWork});
    call(machine, kBegin, {kWork});
    mem.write_bytes(kStream, clip.annexb, 0);
    call(machine, kSetBitstream,
         {kWork, kStream, static_cast<uint32_t>(clip.annexb.size())}, 33.0);
    auto& cpu = machine.main_context();
    cpu.pc = kExecute;
    cpu.lr = kSled;
    cpu.gpr[3] = kWork;
    cpu.gpr[4] = kOutput;
    const auto stop = machine.run(32, 1);
    test::require(stop.category == nwii::runtime::StopCategory::instruction_budget &&
                      cpu.pc >= kSled && cpu.pc < kSled + 256 && cpu.gpr[3] == 0xE4,
                  "synchronous H264 Execute returns its status to the caller");
    const uint32_t arg = mem.read32(kMarker, 0);
    test::require(arg == kWork + 256 && mem.read32(arg + 32 + 0x44, 0) == kOutput,
                  "H264 output callback finished before decode caller resumed");
    test::require(machine.cancel_pending_callbacks(kCallback) == 0,
                  "synchronous H264 output is absent from the external callback queue");
    call(machine, kEnd, {kWork});
    call(machine, kClose, {kWork});
}
#endif

void test_parameter_and_stream_errors() {
    auto image = make_image();
    Machine machine(image);
    auto& mem = image.memory;
    test::require(call(machine, kInitParam, {16, kWork}) == kInvalidParam,
                  "an undersized work buffer is INVALID_PARAM");
    test::require(call(machine, kInitParam, {kWorkSize, 0}) == kInvalidParam,
                  "a null work buffer is INVALID_PARAM");
    test::require(call(machine, kOpen, {kWork}) == kInvalidParam,
                  "Open on an uninitialised context is INVALID_PARAM");
    test::require(call(machine, kExecute, {kWork, kOutput}) == kInvalidParam,
                  "Execute without a context is INVALID_PARAM");
    test::require(call(machine, kInitParam, {kWorkSize, kWork}) == 0,
                  "InitParam succeeds");
    test::require(call(machine, kExecute, {kWork, kOutput}) == kInvalidParam,
                  "Execute without a bitstream is INVALID_PARAM");
#if defined(__APPLE__)
    const std::array<uint8_t, 16> junk{1, 2, 3, 4, 5, 6, 7, 8,
                                       9, 8, 7, 6, 5, 4, 3, 2};
    mem.write_bytes(kStream, junk, 0);
    test::require(call(machine, kSetBitstream, {kWork, kStream, 16, 0}) == 0,
                  "SetBitstream stores the bitstream");
    test::require(call(machine, kExecute, {kWork, kOutput}) == kBadStream,
                  "a stream without start codes is BAD_STREAM");
#else
    (void)mem;
#endif
    test::require(call(machine, kClose, {kWork}) == 0, "Close is idempotent");
    test::require(call(machine, kOpen, {kWork}) == kInvalidParam,
                  "a closed context is gone");
}
}  // namespace

int main(int argc, char** argv) {
#if defined(__APPLE__)
    if (argc == 2 && std::strcmp(argv[1], "--synchronous") == 0) {
        setenv("NWIIU_H264_SYNC_CALLBACKS", "1", 1);
        test_synchronous_h264_output_completes_before_execute_returns();
        return 0;
    }
#else
    (void)argc;
    (void)argv;
#endif
    test_parameter_and_stream_errors();
    // NWIIU_H264_PREWARM: gate parsing, and the built-in parameter set makes
    // a valid session that is not counted as a decode session.
    unsetenv("NWIIU_H264_PREWARM");
    test::require(!nwii::runtime::h264_prewarm::enabled(), "prewarm off by default");
    setenv("NWIIU_H264_PREWARM", "0", 1);
    test::require(!nwii::runtime::h264_prewarm::enabled(), "prewarm =0 is off");
    setenv("NWIIU_H264_PREWARM", "1", 1);
    test::require(nwii::runtime::h264_prewarm::enabled(), "prewarm =1 is on");
    unsetenv("NWIIU_H264_PREWARM");
#if defined(__APPLE__)
    {
        const uint32_t before = nwii::runtime::h264_stats::sessions.load();
        double ms = -1;
        test::require(nwii::runtime::h264_prewarm::run_once(&ms) == 0 && ms >= 0,
                      "prewarm creates a session from the built-in 1280x720 parameter set");
        test::require(nwii::runtime::h264_stats::sessions.load() == before,
                      "a prewarm session is not counted as a decode session");
    }
#else
    test::require(nwii::runtime::h264_prewarm::run_once() == -1,
                  "prewarm reports VideoToolbox unavailable off Apple");
#endif
#if defined(__APPLE__)
    const uint32_t sessions_before = nwii::runtime::h264_stats::sessions.load();
    test_decode_delivers_frame_through_callback();
    // The decode path creates a VideoToolbox session and reports whether
    // it is hardware backed (Apple silicon has the HW block: must be 1 there).
    test::require(nwii::runtime::h264_stats::sessions.load() > sessions_before,
                  "decoding creates a counted VideoToolbox session");
#if defined(__aarch64__) || defined(__arm64__)
    test::require(nwii::runtime::h264_stats::hardware_sessions.load() > 0,
                  "Apple silicon decodes on the hardware H.264 decoder");
#endif
    test_native_movie_tags_and_fallback();
    test_buffered_frames_keep_presentation_order_and_flush_tail();
    test_callback_pool_wraps_for_long_movies();
#endif
    return 0;
}

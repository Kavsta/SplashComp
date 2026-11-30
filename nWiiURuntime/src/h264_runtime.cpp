#include "runtime/cafe_runtime.h"
#include "runtime/env_cache.h"
#include "runtime/machine.h"
#include "runtime/flightrec.h"
#include "runtime/h264_callback_slots.h"
#include "runtime/h264_stats.h"
#include "runtime/native_movie.h"
#include "runtime/memory.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <deque>
#include <map>
#include <memory>
#include <vector>
#if defined(__APPLE__)
#include <VideoToolbox/VideoToolbox.h>
#endif

namespace nwii::runtime {
namespace h264_stats {
std::atomic<uint32_t> sessions{0};
std::atomic<uint32_t> hardware_sessions{0};
}  // namespace h264_stats
namespace h264_prewarm {
bool enabled() {
    const char* raw = std::getenv("NWIIU_H264_PREWARM");
    return raw != nullptr && raw[0] != '\0' && std::strcmp(raw, "0") != 0;
}
int run_once(double* ms) {
    const auto start = std::chrono::steady_clock::now();
    int result = -1;
#if defined(__APPLE__)
    // SPS/PPS of a 1280x720 High-profile stream (VideoToolbox encoder output).
    static constexpr uint8_t kSps[]{0x27, 0x64, 0x00, 0x1F, 0xAC, 0x56,
                                    0x50, 0x14, 0x01, 0x6E, 0x40};
    static constexpr uint8_t kPps[]{0x28, 0xEE, 0x3C, 0xB0};
    const uint8_t* parameters[]{kSps, kPps};
    const size_t sizes[]{sizeof(kSps), sizeof(kPps)};
    CMVideoFormatDescriptionRef format{};
    result = static_cast<int>(CMVideoFormatDescriptionCreateFromH264ParameterSets(
        kCFAllocatorDefault, 2, parameters, sizes, 4, &format));
    if (result == 0) {
        VTDecompressionSessionRef session{};
        result = static_cast<int>(
            VTDecompressionSessionCreate(nullptr, format, nullptr, nullptr, nullptr, &session));
        if (session != nullptr) {
            VTDecompressionSessionInvalidate(session);
            CFRelease(session);
        }
    }
    if (format != nullptr) CFRelease(format);
#endif
    if (ms != nullptr) {
        *ms = std::chrono::duration<double, std::milli>(
                  std::chrono::steady_clock::now() - start).count();
    }
    return result;
}
}  // namespace h264_prewarm

namespace {
constexpr uint32_t kInvalid = 0x1010000;
constexpr uint32_t kBadStream = 0x1000000;
struct DecodedFrame {
    uint32_t output{}, width{}, height{}, pitch{};
    double timestamp{};
    std::vector<uint8_t> pixels;
};
struct Decoder {
    uint32_t work{}, work_size{}, callback{}, user{}, stream{}, length{};
    double timestamp{};
    uint32_t callback_slot{};
    bool per_frame{};
    std::vector<std::pair<uint32_t, uint32_t>> guest_calls;
    uint64_t last_submit_ms{};
#if defined(__APPLE__)
    CMVideoFormatDescriptionRef format{};
    VTDecompressionSessionRef session{};
    struct Request { uint32_t output; double timestamp; };
    std::deque<Request> requests;
    std::vector<uint8_t> sps, pps;
    std::vector<DecodedFrame> ready;
    uint32_t timing_trace_count{};
    ~Decoder() {
        if (session) { VTDecompressionSessionInvalidate(session); CFRelease(session); }
        if (format) CFRelease(format);
    }
    static void output(void* context, void* request, OSStatus status,
                       VTDecodeInfoFlags, CVImageBufferRef image,
                       CMTime presentation_time, CMTime) {
        if (status || !image || !request) return;
        auto& self = *static_cast<Decoder*>(context);
        auto& req = *static_cast<Request*>(request);
        CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
        const uint32_t width = CVPixelBufferGetWidth(image);
        const uint32_t height = CVPixelBufferGetHeight(image);
        const uint32_t pitch = (width + 255u) & ~255u;
        const double timestamp = CMTIME_IS_VALID(presentation_time)
            ? CMTimeGetSeconds(presentation_time) * 1000.0
            : req.timestamp;
        if (NWII_CACHED_GETENV("NWIIU_H264_TRACE") != nullptr &&
            self.timing_trace_count++ < 160) {
            std::fprintf(stderr,
                         "H264-TIMING input_ms=%.3f output_ms=%.3f valid=%d\n",
                         req.timestamp, timestamp,
                         CMTIME_IS_VALID(presentation_time) ? 1 : 0);
        }
        DecodedFrame frame{req.output, width, height, pitch, timestamp, {}};
        frame.pixels.resize(static_cast<size_t>(pitch) * height * 3 / 2);
        for (size_t plane = 0; plane < 2; ++plane) {
            const auto* data = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(image, plane));
            const size_t stride = CVPixelBufferGetBytesPerRowOfPlane(image, plane);
            const size_t rows = plane == 0 ? height : height / 2;
            const size_t offset = plane == 0 ? 0 : static_cast<size_t>(pitch) * height;
            for (size_t row = 0; row < rows; ++row)
                std::copy_n(data + row * stride, width, frame.pixels.data() + offset + row * pitch);
        }
        CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
        self.ready.push_back(std::move(frame));
    }
    uint32_t decode(std::span<const uint8_t> bytes, uint32_t destination) {
        std::vector<uint8_t> packet;
        // Cafe supplies Annex B access units. VideoToolbox consumes length-prefixed NALs.
        std::vector<std::pair<size_t, size_t>> starts;
        for (size_t i = 0; i + 3 <= bytes.size();) {
            size_t prefix = 0;
            if (i + 4 <= bytes.size() && bytes[i] == 0 && bytes[i+1] == 0 && bytes[i+2] == 0 && bytes[i+3] == 1) prefix = 4;
            else if (bytes[i] == 0 && bytes[i+1] == 0 && bytes[i+2] == 1) prefix = 3;
            if (prefix) { starts.emplace_back(i, prefix); i += prefix; } else ++i;
        }
        if (starts.empty()) return kBadStream;
        for (size_t n = 0; n < starts.size(); ++n) {
            const size_t begin = starts[n].first + starts[n].second;
            size_t end = n + 1 < starts.size() ? starts[n+1].first : bytes.size();
            while (end > begin && bytes[end-1] == 0) --end;
            if (begin == end) continue;
            const uint32_t type = bytes[begin] & 31;
            if (type == 7) sps.assign(bytes.begin()+begin, bytes.begin()+end);
            else if (type == 8) pps.assign(bytes.begin()+begin, bytes.begin()+end);
            else {
                const uint32_t size = end - begin;
                for (int shift = 24; shift >= 0; shift -= 8) packet.push_back(size >> shift);
                packet.insert(packet.end(), bytes.begin()+begin, bytes.begin()+end);
            }
        }
        if (!session) {
            if (sps.empty() || pps.empty()) return kBadStream;
            const uint8_t* parameters[]{sps.data(), pps.data()};
            const size_t sizes[]{sps.size(), pps.size()};
            if (CMVideoFormatDescriptionCreateFromH264ParameterSets(kCFAllocatorDefault, 2, parameters, sizes, 4, &format)) return kBadStream;
            int32_t pixel_format = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
            CFNumberRef number = CFNumberCreate(nullptr, kCFNumberSInt32Type, &pixel_format);
            const void* keys[]{kCVPixelBufferPixelFormatTypeKey};
            const void* values[]{number};
            CFDictionaryRef attributes = CFDictionaryCreate(nullptr, keys, values, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            VTDecompressionOutputCallbackRecord cb{output, this};
            // Ask for the hardware decoder explicitly (allowed, not required:
            // VideoToolbox falls back to software where no HW block exists).
            const void* spec_keys[]{kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder};
            const void* spec_values[]{kCFBooleanTrue};
            CFDictionaryRef spec = CFDictionaryCreate(nullptr, spec_keys, spec_values, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            const auto status = VTDecompressionSessionCreate(nullptr, format, spec, attributes, &cb, &session);
            CFRelease(spec); CFRelease(attributes); CFRelease(number);
            if (status) {
                std::fprintf(stderr, "H264-ERROR create-session status=%d\n", static_cast<int>(status));
                return kBadStream;
            }
            CFBooleanRef hw = nullptr;
            const bool hardware =
                VTSessionCopyProperty(session, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder,
                                      nullptr, &hw) == 0 && hw != nullptr && CFBooleanGetValue(hw);
            if (hw != nullptr) CFRelease(hw);
            ++h264_stats::sessions;
            if (hardware) ++h264_stats::hardware_sessions;
            const auto dims = CMVideoFormatDescriptionGetDimensions(format);
            std::fprintf(stderr, "H264-SESSION decoder=videotoolbox hardware=%d %dx%d native_movie=%d\n",
                         hardware ? 1 : 0, dims.width, dims.height, native_movie::enabled() ? 1 : 0);
        }
        if (packet.empty()) return 0;
        CMBlockBufferRef block{};
        CMSampleBufferRef sample{};
        OSStatus status = CMBlockBufferCreateWithMemoryBlock(nullptr, nullptr, packet.size(), nullptr, nullptr, 0, packet.size(), 0, &block);
        if (!status) status = CMBlockBufferReplaceDataBytes(packet.data(), block, 0, packet.size());
        const size_t size = packet.size();
        if (!status) {
            // H.264 access units arrive in decode order, which can differ
            // from presentation order when the stream contains B-frames.
            // Without the guest PTS, VideoToolbox cannot reorder them and the
            // movie visibly jumps even though every access unit decodes.
            const CMTime presentation_time = std::isfinite(timestamp)
                ? CMTimeMakeWithSeconds(timestamp / 1000.0, 1000000)
                : kCMTimeInvalid;
            const CMSampleTimingInfo timing{
                kCMTimeInvalid, presentation_time, kCMTimeInvalid};
            status = CMSampleBufferCreateReady(
                nullptr, block, format, 1, 1, &timing, 1, &size, &sample);
        }
        if (!status) {
            requests.push_back({destination, timestamp});
            status = VTDecompressionSessionDecodeFrame(session, sample, 0, &requests.back(), nullptr);
            VTDecompressionSessionWaitForAsynchronousFrames(session);
        }
        if (sample) CFRelease(sample);
        if (block) CFRelease(block);
        if (status) std::fprintf(stderr, "H264-ERROR decode status=%d\n", static_cast<int>(status));
        return status ? kBadStream : 0;
    }
#endif
};
}

void register_h264_decoder(CafeRuntime& runtime, Machine*& machine) {
    if (h264_prewarm::enabled()) {
        static std::atomic<bool> started{false};
        if (!started.exchange(true)) {
            std::thread([] {
                double ms = 0;
                const int status = h264_prewarm::run_once(&ms);
                std::fprintf(stderr, "H264-PREWARM status=%d ms=%.1f\n", status, ms);
            }).detach();
        }
    }
    auto decoders = std::make_shared<std::map<uint32_t, std::shared_ptr<Decoder>>>();
    const auto bind = [&](const char* name, auto operation) {
        runtime.register_handler("h264", name,
            [decoders, &machine, operation, name](CPUContext& cpu, GuestMemory& memory) {
                const uint32_t context = cpu.gpr[3];
                cpu.gpr[3] = operation(cpu, memory, *decoders, machine);
                if (NWII_CACHED_GETENV("NWIIU_H264_TRACE"))
                    std::fprintf(stderr, "H264-CALL %s context=%08X result=%08X\n", name, context, cpu.gpr[3]);
                const auto decoder = decoders->find(context);
                if (machine != nullptr && decoder != decoders->end() &&
                    !decoder->second->guest_calls.empty()) {
                    auto calls = std::move(decoder->second->guest_calls);
                    decoder->second->guest_calls.clear();
                    if (machine->call_guest_callbacks(cpu, std::move(calls))) {
                        return HleAction::reschedule;
                    }
                }
                return HleAction::return_to_lr;
            });
    };
    bind("H264DECInitParam", [](auto& cpu, auto& memory, auto& decoders, auto*) -> uint32_t {
        if (cpu.gpr[3] < 4096 || cpu.gpr[4] == 0) return kInvalid;
        memory.validate_range(cpu.gpr[4], cpu.gpr[3], cpu.pc, MemoryAccess::write);
        auto decoder = std::make_shared<Decoder>();
        decoder->work = cpu.gpr[4]; decoder->work_size = cpu.gpr[3];
        decoders[decoder->work] = std::move(decoder);
        return 0;
    });
    const auto find = [](auto& cpu, auto& decoders) -> Decoder* {
        auto it = decoders.find(cpu.gpr[3]);
        return it == decoders.end() ? nullptr : it->second.get();
    };
    bind("H264DECOpen", [find](auto& cpu, auto&, auto& decoders, auto*) -> uint32_t { return find(cpu, decoders) ? 0 : kInvalid; });
    bind("H264DECBegin", [find](auto& cpu, auto&, auto& decoders, auto*) -> uint32_t {
        if (!find(cpu, decoders)) return kInvalid;
        if (native_movie::enabled()) native_movie::store().begin_session();
        return 0;
    });
    bind("H264DECClose", [](auto& cpu, auto&, auto& decoders, auto*) -> uint32_t {
        if (decoders.erase(cpu.gpr[3]) != 0 && native_movie::enabled()) native_movie::store().end_session();
        return 0;
    });
    bind("H264DECSetParam_FPTR_OUTPUT", [find](auto& cpu, auto&, auto& decoders, auto*) -> uint32_t {
        auto* d = find(cpu, decoders); if (!d) return kInvalid; d->callback = cpu.gpr[4]; return 0;
    });
    bind("H264DECSetParam_OUTPUT_PER_FRAME", [find](auto& cpu, auto&, auto& decoders, auto*) -> uint32_t {
        auto* d = find(cpu, decoders); if (!d) return kInvalid; d->per_frame = cpu.gpr[4] != 0; return 0;
    });
    bind("H264DECSetParam_USER_MEMORY", [find](auto& cpu, auto& memory, auto& decoders, auto*) -> uint32_t {
        auto* d = find(cpu, decoders); if (!d) return kInvalid; d->user = memory.read32(cpu.gpr[4], cpu.pc); return 0;
    });
    bind("H264DECSetBitstream", [find](auto& cpu, auto&, auto& decoders, auto*) -> uint32_t {
        auto* d = find(cpu, decoders); if (!d) return kInvalid;
        d->stream = cpu.gpr[4]; d->length = cpu.gpr[5];
        d->timestamp = std::bit_cast<double>(cpu.fpr[1][0]); return 0;
    });
    bind("H264DECSetParam", [find](auto& cpu, auto& memory, auto& decoders, auto*) -> uint32_t {
        auto* d = find(cpu, decoders); if (!d) return kInvalid;
        switch (cpu.gpr[4]) {
        case 1: d->callback = cpu.gpr[5]; break;
        case 0x70000001: d->user = cpu.gpr[5]; break;
        case 0x20000002: d->per_frame = memory.read8(cpu.gpr[5], cpu.pc) != 0; break;
        case 0x20000030: break;
        default: return kInvalid;
        }
        return 0;
    });
    const auto deliver = [](Decoder& d, GuestMemory& memory, Machine* host,
                            uint32_t pc, bool flush = false) {
#if defined(__APPLE__)
        // Cemu H264DECExecute retains five frames in buffered mode. Cafe
        // supplies B-frames in decode order; VideoToolbox's immediate output
        // must be reordered before the guest sees the presentation queue.
        // OUTPUT_PER_FRAME deliberately keeps its immediate callback behavior.
        if (!d.per_frame) {
            std::stable_sort(d.ready.begin(), d.ready.end(),
                             [](const DecodedFrame& a, const DecodedFrame& b) {
                                 return a.timestamp < b.timestamp;
                             });
        }
        constexpr size_t kBufferedFrames = 5;
        const size_t count = flush || d.per_frame
            ? d.ready.size()
            : (d.ready.size() > kBufferedFrames
                   ? d.ready.size() - kBufferedFrames : 0);
        for (size_t index = 0; index < count; ++index) {
            auto& frame = d.ready[index];
            if (native_movie::enabled() && !native_movie::store().fallback()) {
                // Keep the frame on the host; the guest buffer gets a tag per
                // plane, which the game copies into its textures.
                if (native_movie::keep_full_write()) memory.write_bytes(frame.output, frame.pixels, pc);
                const uint32_t serial = native_movie::store().publish(
                    frame.output, frame.width, frame.height, frame.pitch, frame.timestamp, std::move(frame.pixels));
                memory.write_bytes(frame.output, native_movie::encode_tag(0, serial), pc);
                memory.write_bytes(frame.output + frame.pitch * frame.height, native_movie::encode_tag(1, serial), pc);
                flightrec::rec(flightrec::EvMovie, serial, 1, 0);
            } else {
                if (native_movie::enabled()) {
                    static bool logged = false;
                    if (!logged) { logged = true; std::fprintf(stderr, "NATIVE-MOVIE fallback: no tagged texture seen, writing full frames\n"); }
                    flightrec::rec(flightrec::EvMovie, 0, 4, 0);
                }
                memory.write_bytes(frame.output, frame.pixels, pc);
            }
            if (host && d.callback) {
                // Cafe callbacks can queue faster than guest threads drain
                // them. Give every frame a distinct argument block instead
                // of overwriting entries still waiting in the callback queue;
                // the pool is a ring so long movies keep their callbacks.
                using h264::kCallbackArgumentBytes;
                const uint32_t slots = h264::callback_slot_count(d.work_size);
                if (slots == 0) {
                    std::fprintf(stderr,
                                 "H264-CALLBACK-POOL-EMPTY work=%08X size=%08X\n",
                                 d.work, d.work_size);
                    continue;
                }
                if (d.callback_slot == slots &&
                    NWII_CACHED_GETENV("NWIIU_H264_TRACE"))
                    std::fprintf(stderr,
                                 "H264-CALLBACK-POOL-WRAP work=%08X slots=%u\n",
                                 d.work, slots);
                const uint32_t slot = h264::callback_slot(d.callback_slot++, slots);
                const uint32_t arg = h264::callback_argument(d.work, slot);
                for (uint32_t off = 0; off < kCallbackArgumentBytes; off += 4)
                    memory.write32(arg + off, 0, pc);
                const uint32_t result = arg + 32;
                memory.write32(arg, 1, pc);
                memory.write32(arg + 4, arg + 16, pc);
                memory.write32(arg + 8, d.user, pc);
                memory.write32(arg + 16, result, pc);
                memory.write32(result, 100, pc);
                memory.write64(result + 8,
                               std::bit_cast<uint64_t>(frame.timestamp), pc);
                memory.write32(result + 16, frame.width, pc);
                memory.write32(result + 20, frame.height, pc);
                memory.write32(result + 24, frame.pitch, pc);
                memory.write32(result + 0x44, frame.output, pc);
                const char* sync = NWII_CACHED_GETENV("NWIIU_H264_SYNC_CALLBACKS");
                if (sync != nullptr && sync[0] == '1') {
                    d.guest_calls.emplace_back(d.callback, arg);
                } else {
                    host->queue_callback(d.callback, arg, true);
                }
                if (NWII_CACHED_GETENV("NWIIU_H264_TRACE"))
                    std::fprintf(stderr,
                                 "H264-FRAME %ux%u pitch=%u output=%08X "
                                 "callback=%08X callback_arg=%08X slot=%u "
                                 "timestamp=%g wall_ms=%llu\n",
                                 frame.width, frame.height, frame.pitch,
                                 frame.output, d.callback, arg, slot,
                                 frame.timestamp,
                                 static_cast<unsigned long long>(
                                     std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch()).count()));
            }
        }
        d.ready.erase(d.ready.begin(), d.ready.begin() + count);
#else
        (void)d; (void)memory; (void)host; (void)pc; (void)flush;
#endif
    };
    bind("H264DECExecute", [find, deliver](auto& cpu, auto& memory, auto& decoders, auto* host) -> uint32_t {
        auto* d = find(cpu, decoders); if (!d || !host || !d->length || d->length > 32*1024*1024) return kInvalid;
#if defined(__APPLE__)
        host->watch_movie_thread();
        if (NWII_CACHED_GETENV("NWIIU_MOVIE_THREAD_TRACE") != nullptr) {
            const uint64_t now = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count());
            std::fprintf(stderr,
                         "MOVIE-SUBMIT wall_ms=%llu thread=%08X pts_ms=%.3f gap_ms=%llu\n",
                         static_cast<unsigned long long>(now), host->current_thread_address(),
                         d->timestamp, static_cast<unsigned long long>(
                             d->last_submit_ms == 0 ? 0 : now - d->last_submit_ms));
            d->last_submit_ms = now;
        }
        std::vector<uint8_t> bytes(d->length);
        memory.read_bytes(d->stream, bytes, cpu.pc);
        const auto status = d->decode(bytes, cpu.gpr[4]);
        deliver(*d, memory, host, cpu.pc);
        return status ? status : 0xE4;
#else
        (void)memory; (void)deliver;
        return kInvalid;
#endif
    });
    bind("H264DECEnd", [find, deliver](auto& cpu, auto& memory, auto& decoders, auto* host) -> uint32_t {
        auto* d = find(cpu, decoders); if (!d) return kInvalid;
#if defined(__APPLE__)
        if (d->session) { VTDecompressionSessionFinishDelayedFrames(d->session); VTDecompressionSessionWaitForAsynchronousFrames(d->session); }
#endif
        deliver(*d, memory, host, cpu.pc, true); return 0;
    });
}
}

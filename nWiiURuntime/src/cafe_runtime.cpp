#include "runtime/gx2_lean.h"
#include "runtime/startup_trace.h"
#include <string_view>
#include "runtime/cafe_runtime.h"
#include "runtime/env_cache.h"
#include "runtime/flightrec.h"
#include "runtime/machine.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <fstream>
#include <chrono>
#include <stdexcept>
#include <string>
#include <vector>
#include <memory>
#include <utility>
#include <zlib.h>
#include "runtime/pad_script.h"

namespace nwii::runtime {
void register_lzma920(CafeRuntime& runtime);

namespace {
bool stub_missing_hle() {
    const char* value = std::getenv("NWIIU_STUB_MISSING_HLE");
    return value != nullptr && value[0] != '\0' && value[0] != '0';
}

HleHandler missing_hle_stub(const ImportTarget& target) {
    return [name = target.module + "::" + target.symbol,
            calls = std::make_shared<uint64_t>(0)](CPUContext& cpu,
                                                   GuestMemory&) {
        if ((*calls)++ == 0) {
            std::fprintf(stderr, "STUB-HLE %s first call lr=%08X r3=%08X r4=%08X\n",
                         name.c_str(), cpu.lr, cpu.gpr[3], cpu.gpr[4]);
        }
        cpu.gpr[3] = 0;
        return HleAction::return_to_lr;
    };
}
}  // namespace

// Opt-in local PCM evidence. A capture.start marker begins one bounded capture;
// ordinary playback does no file I/O. Samples precede host mute/device gain.
struct AxCapture {
    std::filesystem::path directory;
    std::map<std::string, std::ofstream> files;
    std::array<std::vector<int32_t>, 96> source;
    std::ofstream metadata;
    uint32_t frame{};
    uint32_t events{};
    uint64_t host_ns{};
    size_t bytes{};
    bool active{}, done{};
    explicit AxCapture(std::filesystem::path path) : directory(std::move(path)) {}
    void begin() {
        if (done) return;
        if (!active) {
            std::error_code error;
            if (!std::filesystem::exists(directory / "capture.start", error)) return;
            std::filesystem::create_directories(directory, error);
            if (error) { done = true; return; }
            metadata.open(directory / "frames.tsv");
            metadata << "frame\thost_ns\tvoice\tdata\toffset\tend\tloop\tratio\tvolume\tformat\n";
            active = true;
            std::fprintf(stderr, "AUDIO-PCM begin directory=%s frames=4000 max_bytes=67108864\n", directory.c_str());
        }
        if (++frame > 4000 || bytes >= 64 * 1024 * 1024) {
            active = false; done = true;
            files.clear(); metadata.close();
            std::fprintf(stderr, "AUDIO-PCM completed frames=%u bytes=%zu\n", frame - 1, bytes);
        }
        host_ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
        for (auto& samples : source) samples.clear();
    }
    void write(const std::string& name, std::span<const int32_t> samples,
               uint32_t rate, uint32_t channels) {
        if (!active || samples.empty() || done) return;
        if (bytes + samples.size_bytes() > 64 * 1024 * 1024) {
            active = false; done = true; files.clear(); metadata.close(); return;
        }
        const std::string key = name + "-" + std::to_string(rate) + "-" + std::to_string(channels);
        auto found = files.find(key);
        if (found == files.end()) {
            if (files.size() >= 128) return;
            found = files.try_emplace(key, directory / (key + ".s32le"), std::ios::binary).first;
        }
        if constexpr (std::endian::native == std::endian::little) {
            found->second.write(reinterpret_cast<const char*>(samples.data()), samples.size_bytes());
        } else {
            for (auto sample : samples) {
                const uint32_t value = NWII_BSWAP32(static_cast<uint32_t>(sample));
                found->second.write(reinterpret_cast<const char*>(&value), sizeof(value));
            }
        }
        if (!found->second) { active = false; done = true; files.clear(); metadata.close(); return; }
        bytes += samples.size_bytes();
    }
    void planes(const char* stage, const GuestMemory& memory, uint32_t base,
                uint32_t count, uint32_t rate) {
        if (!active) return;
        std::array<int32_t, 288> stereo{};
        for (uint32_t channel = 0; channel < 2; ++channel)
            for (uint32_t i = 0; i < count; ++i)
                stereo[i * 2 + channel] = static_cast<int32_t>(memory.read32(base + channel * 144 * 4 + i * 4, 0));
        write(stage, std::span<const int32_t>(stereo).first(count * 2), rate, 2);
    }
};

namespace {
// scripted pad: NWIIU_PAD_SCRIPT=file, see runtime/pad_script.h
const PadScript& scripted_pad() {
    static const PadScript script = [] {
        PadScript out;
        const char* path = NWII_CACHED_GETENV("NWIIU_PAD_SCRIPT");
        if (path != nullptr) out.load_file(path);
        return out;
    }();
    return script;
}
uint32_t scripted_pad_buttons(uint32_t swap) { return scripted_pad().buttons(swap); }

constexpr std::array<uint32_t, 2> kAxFinalMixData{0x0101D000, 0x0101E000};
constexpr std::array<uint16_t, 2> kAxChannels{6, 4};
constexpr std::array<uint16_t, 2> kAxDevices{1, 2};
constexpr uint16_t kAxSamples = 144;
constexpr uint32_t kAxSampleStride = kAxSamples * sizeof(uint32_t);
constexpr uint32_t kAxSamplesOffset = 0x100;
constexpr uint32_t kAxVoiceBase = 0x01012000;
constexpr uint32_t kAxVoiceSize = 0x58;
// Separate from the fixed Cafe system page, voices and final-mix buffers.
constexpr uint32_t kAxAuxBase = 0x01020000;
constexpr uint32_t kAxAuxStride = 0x1000;
constexpr uint32_t kAxAuxInfo = 0x20;
constexpr uint32_t ax_slot(uint32_t device, uint32_t id) {
    return device == 0 ? 0 : 1 + id;
}
constexpr uint32_t ax_aux_data(uint32_t device, uint32_t id, uint32_t bus) {
    return kAxAuxBase + (ax_slot(device, id) * 3 + bus) * kAxAuxStride;
}
constexpr bool ax_valid_device(uint32_t device, uint32_t id) {
    return device < kAxDevices.size() && id < kAxDevices[device];
}

using AxPlane = std::array<int32_t, kAxSamples>;
uint32_t ax_relative_offset(uint32_t address, uint32_t offset,
                            uint32_t reference, uint16_t format) {
    const int64_t bytes = static_cast<int64_t>(address) - reference;
    const int64_t units = format == 0 ? bytes * 2 : format == 0x0A ? bytes / 2 : bytes;
    return static_cast<uint32_t>(static_cast<int64_t>(offset) + units);
}
AxPlane read_ax_plane(const GuestMemory& memory, uint32_t address, bool bulk) {
    AxPlane samples{};
    if (bulk) {
        std::array<uint32_t, kAxSamples> raw{};
        memory.read_bytes(address, {reinterpret_cast<uint8_t*>(raw.data()), sizeof(raw)}, 0);
        for (size_t i = 0; i < samples.size(); ++i) samples[i] = static_cast<int32_t>(NWII_BSWAP32(raw[i]));
    } else {
        for (size_t i = 0; i < samples.size(); ++i) samples[i] = static_cast<int32_t>(memory.read32(address + i * 4, 0));
    }
    return samples;
}
void write_ax_plane(GuestMemory& memory, uint32_t address, const AxPlane& samples, bool bulk) {
    if (bulk) {
        std::array<uint32_t, kAxSamples> raw{};
        for (size_t i = 0; i < samples.size(); ++i) raw[i] = NWII_BSWAP32(static_cast<uint32_t>(samples[i]));
        memory.write_bytes(address, {reinterpret_cast<const uint8_t*>(raw.data()), sizeof(raw)}, 0);
    } else {
        for (size_t i = 0; i < samples.size(); ++i) memory.write32(address + i * 4, static_cast<uint32_t>(samples[i]), 0);
    }
}
}

void CafeRuntime::set_vpad_input(VpadInput input) {
    std::lock_guard lock(vpad_input_mutex_);
    vpad_input_ = input;
}

void CafeRuntime::set_vpad_buttons(uint32_t buttons) {
    std::lock_guard lock(vpad_input_mutex_);
    vpad_input_.buttons = buttons;
}

void CafeRuntime::set_vpad_sticks(float lx, float ly, float rx, float ry) {
    std::array sticks{lx, ly, rx, ry};
    normalize_vpad_sticks(sticks);
    std::lock_guard lock(vpad_input_mutex_);
    vpad_input_.sticks = sticks;
}

void CafeRuntime::queue_vpad_touch(uint16_t x, uint16_t y, bool down,
                                   bool motion, uint64_t arrival_us) {
    const VpadTouch touch{x, y, down, motion, arrival_us};
    std::lock_guard lock(vpad_touch_mutex_);
    if (motion && vpad_touch_count_ != 0) {
        VpadTouch& back =
            vpad_touch_ring_[(vpad_touch_head_ + vpad_touch_count_ - 1) % kVpadTouchRing];
        if (back.motion) {
            back = touch;
            return;
        }
    }
    // Cap the backlog if a title stops polling. Resume with the newest event.
    if (vpad_touch_count_ == kVpadTouchRing) {
        vpad_touch_count_ = 0;
    }
    vpad_touch_ring_[(vpad_touch_head_ + vpad_touch_count_) % kVpadTouchRing] = touch;
    ++vpad_touch_count_;
    vpad_touch_pending_.store(true, std::memory_order_release);
}

void CafeRuntime::cancel_vpad_touch() {
    std::lock_guard lock(vpad_touch_mutex_);
    vpad_touch_count_ = 0;
    vpad_touch_cancel_ = true;  // applied to the consumer-owned sample on its next read
    vpad_touch_pending_.store(true, std::memory_order_release);
}

bool CafeRuntime::next_vpad_touch() {
    if (!vpad_touch_pending_.load(std::memory_order_acquire)) {
        return false;
    }
    std::lock_guard lock(vpad_touch_mutex_);
    if (vpad_touch_cancel_) {
        vpad_touch_.down = false;
        vpad_touch_cancel_ = false;
    }
    bool taken = false;
    if (vpad_touch_count_ != 0) {
        vpad_touch_ = vpad_touch_ring_[vpad_touch_head_];
        vpad_touch_head_ = (vpad_touch_head_ + 1) % kVpadTouchRing;
        --vpad_touch_count_;
        taken = true;
    }
    vpad_touch_pending_.store(vpad_touch_count_ != 0, std::memory_order_release);
    return taken;
}

CafeRuntime::CafeRuntime(ExecutionImage& image)
    : image_(image), proc_ui_(image), gx2_(image) {
    if (const char* path = NWII_CACHED_GETENV("NWIIU_AUDIO_CAPTURE_DIR"); path && *path)
        audio_capture_ = std::make_shared<AxCapture>(path);
    image_.memory.map(kAxAuxBase, 9 * kAxAuxStride, {true, true, false});
    proc_ui_.register_handlers(*this);
    padscore_.register_handlers(*this);
    act_.register_handlers(*this);
    gx2_.register_handlers(*this);
    register_handler(
        "vpad", "VPADControlMotor",
        [](CPUContext&, GuestMemory&) { return HleAction::return_to_lr; });
    register_handler(
        "vpad", "VPADStopMotor",
        [](CPUContext&, GuestMemory&) { return HleAction::return_to_lr; });
    register_handler(
        "mic", "MICInit",
        [](CPUContext& cpu, GuestMemory& memory) {
            if (cpu.gpr[6] != 0) {
                memory.write32(cpu.gpr[6], static_cast<uint32_t>(-5),
                               cpu.pc);
            }
            cpu.gpr[3] = static_cast<uint32_t>(-1);
            return HleAction::return_to_lr;
        });
    for (const char* symbol : {"MICOpen", "MICGetStatus", "MICClose",
                               "MICSetDataConsumed", "MICUninit"}) {
        register_handler(
            "mic", symbol,
            [](CPUContext& cpu, GuestMemory&) {
                cpu.gpr[3] = static_cast<uint32_t>(-2);
                return HleAction::return_to_lr;
            });
    }
    register_handler(
        "zlib125", "crc32",
        [](CPUContext& cpu, GuestMemory& memory) {
            uLong checksum = cpu.gpr[3];
            const uint32_t address = cpu.gpr[4];
            memory.validate_range(address, cpu.gpr[5], cpu.pc,
                                  MemoryAccess::read);
            for (uint32_t offset = 0; offset < cpu.gpr[5]; ++offset) {
                const Bytef byte = memory.read8(address + offset, cpu.pc);
                checksum = ::crc32(checksum, &byte, 1);
            }
            cpu.gpr[3] = static_cast<uint32_t>(checksum);
            return HleAction::return_to_lr;
        });
    const auto init_audio = [this](CPUContext&, GuestMemory&) {
        ax_voices_.fill({});
        audio_renderer_samples_ = 96; // AXInit defaults to the 32 kHz renderer.
        device_upsample_stages_.clear();
        aux_callbacks_.clear();
        for (auto& volumes : aux_return_volume_) volumes.fill(0x8000);
        ++audio_generation_;
        audio_sample_phase_ = 0;
        audio_host_ns_ = audio_host_fraction_ = 0;
        audio_read_ = audio_write_ = audio_count_ = 0;
        return HleAction::return_to_lr;
    };
    for (auto& volumes : aux_return_volume_) volumes.fill(0x8000);
    register_handler("snd_core", "AXInit", init_audio);
    register_handler("snd_core", "AXInitProfile", init_audio);
    register_handler(
        "sndcore2", "AXInitWithParams",
        [this, init_audio](CPUContext& cpu, GuestMemory& memory) {
            constexpr int32_t kInitInvalidRenderer = -2;
            constexpr int32_t kInitInvalidFrameSize = -3;
            constexpr int32_t kInitInvalidPipeline = -4;
            if (cpu.gpr[3] == 0) {
                cpu.gpr[3] = static_cast<uint32_t>(kInitInvalidRenderer);
                return HleAction::return_to_lr;
            }
            memory.validate_range(cpu.gpr[3], 12, cpu.pc,
                                 MemoryAccess::read);
            const uint32_t renderer = memory.read32(cpu.gpr[3], cpu.pc);
            const uint32_t frame_size =
                memory.read32(cpu.gpr[3] + 4, cpu.pc);
            const uint32_t pipeline =
                memory.read32(cpu.gpr[3] + 8, cpu.pc);
            if (renderer > 1) {
                cpu.gpr[3] = static_cast<uint32_t>(kInitInvalidRenderer);
            } else if (frame_size != 0) {
                cpu.gpr[3] = static_cast<uint32_t>(kInitInvalidFrameSize);
            } else if (pipeline > 1) {
                cpu.gpr[3] = static_cast<uint32_t>(kInitInvalidPipeline);
            } else {
                init_audio(cpu, memory);
                audio_renderer_samples_ = renderer == 0 ? 96 : 144;
                if (NWII_CACHED_GETENV("NWIIU_AUDIO_TRACE") != nullptr) {
                    std::fprintf(stderr, "AUDIO_INIT renderer=%u hz=%u samples=%u\n",
                        renderer, audio_renderer_samples_ * 1000 / 3, audio_renderer_samples_);
                }
                cpu.gpr[3] = 0;
            }
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXQuit",
        [this](CPUContext&, GuestMemory&) {
            ax_voices_.fill({});
            aux_callbacks_.clear();
            ++audio_generation_;
            audio_read_ = audio_write_ = audio_count_ = 0;
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXAcquireVoiceEx",
        [this](CPUContext& cpu, GuestMemory& memory) {
            for (uint32_t index = 0; index < ax_voices_.size(); ++index) {
                auto& state = ax_voices_[index];
                if (state.acquired) {
                    continue;
                }
                state = {};
                state.acquired = true;
                const uint32_t voice = kAxVoiceBase + index * kAxVoiceSize;
                for (uint32_t offset = 0; offset < kAxVoiceSize; ++offset) {
                    memory.write8(voice + offset, 0, cpu.pc);
                }
                memory.write32(voice, index, cpu.pc);
                memory.write32(voice + 0x1C, cpu.gpr[3], cpu.pc);
                memory.write32(voice + 0x24, cpu.gpr[5], cpu.pc);
                memory.write32(voice + 0x48, cpu.gpr[4], cpu.pc);
                if (NWII_CACHED_GETENV("NWIIU_AUDIO_TRACE") != nullptr &&
                    index < 8) {
                    std::fprintf(stderr,
                                 "AUDIO_HLE acquire_ex voice=%08X "
                                 "priority=%08X callback=%08X\n",
                                 voice, cpu.gpr[3], cpu.gpr[5]);
                }
                cpu.gpr[3] = voice;
                return HleAction::return_to_lr;
            }
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXAcquireVoice",
        [this](CPUContext& cpu, GuestMemory& memory) {
            for (uint32_t index = 0; index < ax_voices_.size(); ++index) {
                auto& state = ax_voices_[index];
                if (state.acquired) {
                    continue;
                }
                state = {};
                state.acquired = true;
                const uint32_t voice = kAxVoiceBase + index * kAxVoiceSize;
                for (uint32_t offset = 0; offset < kAxVoiceSize; ++offset) {
                    memory.write8(voice + offset, 0, cpu.pc);
                }
                memory.write32(voice, index, cpu.pc);
                memory.write32(voice + 0x1C, cpu.gpr[3], cpu.pc);
                memory.write32(voice + 0x24, cpu.gpr[5], cpu.pc);
                memory.write32(voice + 0x48, cpu.gpr[4], cpu.pc);
                if (NWII_CACHED_GETENV("NWIIU_AUDIO_TRACE") != nullptr &&
                    index < 8) {
                    std::fprintf(stderr,
                                 "AUDIO_HLE acquire voice=%08X "
                                 "priority=%08X callback=%08X\n",
                                 voice, cpu.gpr[3], cpu.gpr[5]);
                }
                cpu.gpr[3] = voice;
                return HleAction::return_to_lr;
            }
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXFreeVoice",
        [this](CPUContext& cpu, GuestMemory& memory) {
            auto& voice = ax_voice(cpu.gpr[3]);
            voice = {};
            memory.write32(cpu.gpr[3] + 4, 0, cpu.pc);
            return HleAction::return_to_lr;
        });
    // snduser2 (MIX / AXFX effects) accepted as no-ops. There is no
    // mixer yet; the guest only needs the calls to succeed. GetMemSize reports
    // a small buffer so the guest allocates something non-null.
    for (const char* name :
         {"MIXInit", "MIXQuit", "MIXReleaseChannel", "MIXUpdateSettings",
          "AXFXSetHooks", "AXFXGetHooks"}) {
        register_handler("snduser2", name,
                         [name](CPUContext& cpu, GuestMemory&) {
                             if (NWII_CACHED_GETENV("NWIIU_AUDIO_TRACE") !=
                                 nullptr) {
                                 static std::atomic<uint64_t> calls{};
                                 const uint64_t sequence =
                                     calls.fetch_add(
                                         1, std::memory_order_relaxed) + 1;
                                 if (sequence <= 128) {
                                     std::fprintf(
                                         stderr,
                                         "AUDIO_HLE snduser2_stub seq=%llu "
                                         "symbol=%s args=%08X/%08X/%08X\n",
                                         static_cast<unsigned long long>(
                                             sequence),
                                         name, cpu.gpr[3], cpu.gpr[4],
                                         cpu.gpr[5]);
                                 }
                             }
                             cpu.gpr[3] = 0;
                             return HleAction::return_to_lr;
                         });
    }
    for (const char* fx : {"ChorusExp", "DelayExp", "ReverbHiExp",
                           "ReverbStdExp"}) {
        const std::string base = std::string("AXFX") + fx;
        for (const char* suffix : {"Init", "Shutdown", "Settings",
                                   "SettingsUpdate", "Callback"}) {
            register_handler("snduser2", base + suffix,
                             [](CPUContext& cpu, GuestMemory&) {
                                 cpu.gpr[3] = 1;
                                 return HleAction::return_to_lr;
                             });
        }
        register_handler("snduser2", base + "GetMemSize",
                         [](CPUContext& cpu, GuestMemory&) {
                             cpu.gpr[3] = 0x100;
                             return HleAction::return_to_lr;
                         });
    }
    register_handler(
        "sndcore2", "AXVoiceBegin",
        [this](CPUContext& cpu, GuestMemory&) {
            ax_voice(cpu.gpr[3]).protected_state = true;
            return HleAction::return_to_lr;
        });
    register_handler(
        "sndcore2", "AXVoiceEnd",
        [this](CPUContext& cpu, GuestMemory&) {
            ax_voice(cpu.gpr[3]).protected_state = false;
            return HleAction::return_to_lr;
        });
    register_handler(
        "sndcore2", "AXVoiceIsProtected",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = ax_voice(cpu.gpr[3]).protected_state;
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceOffsets",
        [this](CPUContext& cpu, GuestMemory& memory) {
            auto& voice = ax_voice(cpu.gpr[3]);
            trace_audio_voice("offsets", cpu, voice);
            const uint32_t offsets = cpu.gpr[4];
            memory.validate_range(offsets, 0x14, cpu.pc, MemoryAccess::read);
            voice.format = memory.read16(offsets, cpu.pc);
            voice.looping = memory.read16(offsets + 2, cpu.pc) != 0;
            voice.loop_offset = memory.read32(offsets + 4, cpu.pc);
            voice.end_offset = memory.read32(offsets + 8, cpu.pc);
            voice.current_offset = memory.read32(offsets + 0xC, cpu.pc);
            voice.data = memory.read32(offsets + 0x10, cpu.pc);
            voice.sample_data = voice.loop_data = voice.end_data = voice.data;
            if (NWII_CACHED_GETENV("NWIIU_AUDIO_TRACE") != nullptr) {
                static std::atomic<uint64_t> calls{};
                const uint64_t sequence =
                    calls.fetch_add(1, std::memory_order_relaxed) + 1;
                if (sequence <= 32) {
                    std::fprintf(stderr,
                                 "AUDIO_HLE offsets seq=%llu voice=%08X "
                                 "format=%04X loop=%u start=%08X "
                                 "end=%08X data=%08X\n",
                                 static_cast<unsigned long long>(sequence),
                                 cpu.gpr[3], voice.format, voice.looping,
                                 voice.current_offset, voice.end_offset,
                                 voice.data);
                }
            }
            for (uint32_t offset = 0; offset < 0x14; offset += 2) {
                memory.write16(cpu.gpr[3] + 0x34 + offset,
                               memory.read16(offsets + offset, cpu.pc), cpu.pc);
            }
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXGetVoiceOffsets",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const auto& voice = ax_voice(cpu.gpr[3]);
            const uint32_t offsets = cpu.gpr[4];
            memory.write16(offsets, voice.format, cpu.pc);
            memory.write16(offsets + 2, voice.looping, cpu.pc);
            memory.write32(offsets + 4, ax_relative_offset(voice.loop_data, voice.loop_offset, voice.data, voice.format), cpu.pc);
            memory.write32(offsets + 8, ax_relative_offset(voice.end_data, voice.end_offset, voice.data, voice.format), cpu.pc);
            memory.write32(offsets + 0xC, ax_relative_offset(voice.sample_data, voice.current_offset, voice.data, voice.format), cpu.pc);
            memory.write32(offsets + 0x10, voice.data, cpu.pc);
            return HleAction::return_to_lr;
        });
    register_handler(
        "sndcore2", "AXCheckVoiceOffsets",
        [](CPUContext& cpu, GuestMemory& memory) {
            memory.validate_range(cpu.gpr[3], 0x14, cpu.pc,
                                  MemoryAccess::read);
            cpu.gpr[3] = 1;
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXGetVoiceCurrentOffsetEx",
        [this](CPUContext& cpu, GuestMemory&) {
            const auto& voice = ax_voice(cpu.gpr[3]);
            cpu.gpr[3] = ax_relative_offset(voice.sample_data, voice.current_offset, cpu.gpr[4], voice.format);
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXGetVoiceLoopCount",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = ax_voice(cpu.gpr[3]).loop_count;
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceEndOffsetEx",
        [this](CPUContext& cpu, GuestMemory& memory) {
            auto& voice = ax_voice(cpu.gpr[3]);
            trace_audio_voice("end-ex", cpu, voice);
            voice.end_offset = cpu.gpr[4];
            voice.end_data = cpu.gpr[5];
            memory.write32(cpu.gpr[3] + 0x3C, ax_relative_offset(voice.end_data, voice.end_offset, voice.data, voice.format), cpu.pc);
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceEndOffset",
        [this](CPUContext& cpu, GuestMemory& memory) {
            trace_audio_voice("end", cpu, ax_voice(cpu.gpr[3]));
            auto& voice = ax_voice(cpu.gpr[3]);
            voice.end_offset = cpu.gpr[4];
            voice.end_data = voice.data;
            memory.write32(cpu.gpr[3] + 0x3C, cpu.gpr[4], cpu.pc);
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceLoopOffsetEx",
        [this](CPUContext& cpu, GuestMemory& memory) {
            auto& voice = ax_voice(cpu.gpr[3]);
            trace_audio_voice("loop-ex", cpu, voice);
            voice.loop_offset = cpu.gpr[4];
            // The next block must not replace samples still playing now.
            voice.loop_data = cpu.gpr[5];
            memory.write32(cpu.gpr[3] + 0x38, ax_relative_offset(voice.loop_data, voice.loop_offset, voice.data, voice.format), cpu.pc);
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceLoopOffset",
        [this](CPUContext& cpu, GuestMemory& memory) {
            trace_audio_voice("loop", cpu, ax_voice(cpu.gpr[3]));
            auto& voice = ax_voice(cpu.gpr[3]);
            voice.loop_offset = cpu.gpr[4];
            voice.loop_data = voice.data;
            memory.write32(cpu.gpr[3] + 0x38, cpu.gpr[4], cpu.pc);
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceSamplesAddr",
        [this](CPUContext& cpu, GuestMemory& memory) {
            trace_audio_voice("samples", cpu, ax_voice(cpu.gpr[3]));
            auto& voice = ax_voice(cpu.gpr[3]);
            voice.data = cpu.gpr[4];
            memory.write32(cpu.gpr[3] + 0x38, ax_relative_offset(voice.loop_data, voice.loop_offset, voice.data, voice.format), cpu.pc);
            memory.write32(cpu.gpr[3] + 0x3C, ax_relative_offset(voice.end_data, voice.end_offset, voice.data, voice.format), cpu.pc);
            memory.write32(cpu.gpr[3] + 0x40, ax_relative_offset(voice.sample_data, voice.current_offset, voice.data, voice.format), cpu.pc);
            memory.write32(cpu.gpr[3] + 0x44, cpu.gpr[4], cpu.pc);
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceVeDelta",
        [this](CPUContext& cpu, GuestMemory& memory) {
            ax_voice(cpu.gpr[3]).volume_delta =
                static_cast<int16_t>(cpu.gpr[4]);
            memory.write16(cpu.gpr[3] + 0x0A,
                           static_cast<uint16_t>(cpu.gpr[4]), cpu.pc);
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceLoop",
        [this](CPUContext& cpu, GuestMemory& memory) {
            auto& voice = ax_voice(cpu.gpr[3]);
            voice.looping = cpu.gpr[4] != 0;
            memory.write16(cpu.gpr[3] + 0x36, voice.looping, cpu.pc);
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceState",
        [this](CPUContext& cpu, GuestMemory& memory) {
            auto& voice = ax_voice(cpu.gpr[3]);
            if (NWII_CACHED_GETENV("NWIIU_AUDIO_TRACE") != nullptr &&
                cpu.gpr[4] != 0) {
                static std::atomic<uint64_t> calls{};
                const uint64_t sequence =
                    calls.fetch_add(1, std::memory_order_relaxed) + 1;
                if (sequence <= 64 || sequence % 120 == 0) {
                    std::fprintf(stderr,
                                 "AUDIO_HLE play seq=%llu voice=%08X "
                                 "format=%04X data=%08X offset=%08X "
                                 "end=%08X volume=%u mix=%04X/%04X\n",
                                 static_cast<unsigned long long>(sequence),
                                 cpu.gpr[3], voice.format, voice.data,
                                 voice.current_offset, voice.end_offset,
                                 voice.volume, voice.mix[0][0][0].volume[0], voice.mix[0][0][1].volume[0]);
                }
            }
            voice.playing = cpu.gpr[4] != 0;
            memory.write32(cpu.gpr[3] + 4, voice.playing, cpu.pc);
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceType",
        [this](CPUContext& cpu, GuestMemory&) {
            ax_voice(cpu.gpr[3]).streaming = cpu.gpr[4] != 0;
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoicePriority",
        [this](CPUContext& cpu, GuestMemory& memory) {
            ax_voice(cpu.gpr[3]);
            memory.write32(cpu.gpr[3] + 0x1C, cpu.gpr[4], cpu.pc);
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceMixerSelect",
        [this](CPUContext& cpu, GuestMemory& memory) {
            ax_voice(cpu.gpr[3]);
            const uint32_t previous = memory.read32(cpu.gpr[3] + 0xC, cpu.pc);
            memory.write32(cpu.gpr[3] + 0xC, cpu.gpr[4], cpu.pc);
            cpu.gpr[3] = previous;
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceDeviceMix",
        [this](CPUContext& cpu, GuestMemory& memory) {
            auto& voice = ax_voice(cpu.gpr[3]);
            const uint32_t device = cpu.gpr[4], id = cpu.gpr[5];
            const bool apply_mix = ax_valid_device(device, id) && cpu.gpr[6] != 0;
            if (apply_mix) {
                memory.validate_range(cpu.gpr[6], kAxChannels[device] * 16,
                                      cpu.pc, MemoryAccess::read);
                for (uint32_t channel = 0; channel < kAxChannels[device]; ++channel) {
                    auto& mix = voice.mix[device][id][channel];
                    for (uint32_t bus = 0; bus < 4; ++bus) {
                        const uint32_t at = cpu.gpr[6] + channel * 16 + bus * 4;
                        mix.volume[bus] = memory.read16(at, cpu.pc);
                        mix.delta[bus] = static_cast<int16_t>(memory.read16(at + 2, cpu.pc));
                    }
                }
            }
            if (NWII_CACHED_GETENV("NWIIU_AUDIO_TRACE") != nullptr) {
                static std::atomic<uint64_t> calls{};
                const uint64_t sequence =
                    calls.fetch_add(1, std::memory_order_relaxed) + 1;
                if (sequence <= 64) {
                    std::fprintf(stderr,
                                 "AUDIO_HLE device_mix seq=%llu voice=%08X "
                                 "device=%08X bus=%08X ptr=%08X applied=%u "
                                 "mix=%04X/%04X\n",
                                 static_cast<unsigned long long>(sequence),
                                 cpu.gpr[3], cpu.gpr[4], cpu.gpr[5], cpu.gpr[6],
                                 apply_mix ? 1u : 0u, voice.mix[0][0][0].volume[0], voice.mix[0][0][1].volume[0]);
                    if (NWII_CACHED_GETENV("NWIIU_MUSIC_TRACE") != nullptr &&
                        cpu.gpr[6] != 0) {
                        std::fprintf(stderr, "MUSIC-ROUTE voice=%08X lr=%08X words=",
                                     cpu.gpr[3], cpu.lr);
                        const uint32_t channels = cpu.gpr[4] == 0 ? 6u :
                                                  cpu.gpr[4] == 1 ? 4u : 1u;
                        for (uint32_t word = 0; word < std::min(channels, 3u) * 8; ++word) {
                            std::fprintf(stderr, "%s%04X", word == 0 ? "" : "/",
                                         memory.read16(cpu.gpr[6] + word * 2, cpu.pc));
                        }
                        std::fprintf(stderr, "\n");
                    }
                }
            }
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceVe",
        [this](CPUContext& cpu, GuestMemory& memory) {
            auto& voice = ax_voice(cpu.gpr[3]);
            voice.volume = memory.read16(cpu.gpr[4], cpu.pc);
            voice.volume_delta =
                static_cast<int16_t>(memory.read16(cpu.gpr[4] + 2, cpu.pc));
            memory.write32(cpu.gpr[3] + 8, voice.volume, cpu.pc);
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceSrc",
        [this](CPUContext& cpu, GuestMemory& memory) {
            ax_voice(cpu.gpr[3]).ratio = memory.read32(cpu.gpr[4], cpu.pc);
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceSrcRatio",
        [this](CPUContext& cpu, GuestMemory&) {
            const double ratio = std::bit_cast<double>(cpu.fpr[1][0]);
            if (ratio < 0.0) {
                cpu.gpr[3] = static_cast<uint32_t>(-1);
                return HleAction::return_to_lr;
            }
            ax_voice(cpu.gpr[3]).ratio = static_cast<uint32_t>(
                std::min<double>(ratio * 65536.0, UINT32_MAX));
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceAdpcm",
        [this](CPUContext& cpu, GuestMemory& memory) {
            auto& voice = ax_voice(cpu.gpr[3]);
            for (uint32_t index = 0; index < voice.coefficients.size();
                 ++index) {
                voice.coefficients[index] = static_cast<int16_t>(
                    memory.read16(cpu.gpr[4] + index * 2, cpu.pc));
            }
            voice.pred_scale = memory.read16(cpu.gpr[4] + 0x22, cpu.pc);
            voice.previous[0] = static_cast<int16_t>(
                memory.read16(cpu.gpr[4] + 0x24, cpu.pc));
            voice.previous[1] = static_cast<int16_t>(
                memory.read16(cpu.gpr[4] + 0x26, cpu.pc));
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceAdpcmLoop",
        [this](CPUContext& cpu, GuestMemory& memory) {
            auto& voice = ax_voice(cpu.gpr[3]);
            voice.loop_pred_scale = memory.read16(cpu.gpr[4], cpu.pc);
            voice.loop_previous[0] = static_cast<int16_t>(
                memory.read16(cpu.gpr[4] + 2, cpu.pc));
            voice.loop_previous[1] = static_cast<int16_t>(
                memory.read16(cpu.gpr[4] + 4, cpu.pc));
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXRegisterDeviceFinalMixCallback",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t device = cpu.gpr[3];
            const uint32_t callback = cpu.gpr[4];
            if (device >= final_mix_callbacks_.size()) {
                throw GuestFault("invalid AX device", device, 4, cpu.pc,
                                 MemoryAccess::read);
            }
            if (callback != 0) {
                if ((callback & 3) != 0) {
                    throw GuestFault("invalid AX callback", callback, 4,
                                     cpu.pc, MemoryAccess::execute);
                }
                memory.validate(callback, 4, cpu.pc, MemoryAccess::execute);
            }
            const uint32_t data = kAxFinalMixData[device];
            const uint16_t channels = kAxChannels[device];
            const uint16_t devices = kAxDevices[device];
            memory.write32(data, data + 0x10, cpu.pc);
            memory.write16(data + 4, channels, cpu.pc);
            memory.write16(data + 6, kAxSamples, cpu.pc);
            memory.write16(data + 8, devices, cpu.pc);
            memory.write16(data + 10, channels, cpu.pc);
            for (uint32_t slot = 0; slot < channels * devices; ++slot) {
                const uint32_t samples =
                    data + kAxSamplesOffset + slot * kAxSampleStride;
                memory.write32(data + 0x10 + slot * 4, samples, cpu.pc);
                for (uint32_t index = 0; index < kAxSamples; ++index) {
                    memory.write32(samples + index * 4, 0, cpu.pc);
                }
            }
            final_mix_callbacks_[device] = callback;
            if (machine_ != nullptr) {
                machine_->queue_callback(callback, data);
            }
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXRegisterAppFrameCallback",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t callback = cpu.gpr[3];
            if (callback == 0) {
                cpu.gpr[3] = static_cast<uint32_t>(-17);
                return HleAction::return_to_lr;
            }
            if ((callback & 3) != 0) {
                throw GuestFault("invalid AX callback", callback, 4,
                                 cpu.pc, MemoryAccess::execute);
            }
            memory.validate(callback, 4, cpu.pc, MemoryAccess::execute);
            const auto free = std::find(app_frame_callbacks_.begin(),
                                        app_frame_callbacks_.end(), 0);
            if (free == app_frame_callbacks_.end()) {
                cpu.gpr[3] = static_cast<uint32_t>(-15);
                return HleAction::return_to_lr;
            }
            // Cemu ax_ist.cpp keeps 64 independent app registrations. A movie
            // callback must not replace the sound engine's existing callback.
            *free = callback;
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    register_handler(
        "sndcore2", "AXRegisterFrameCallback",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t callback = cpu.gpr[3];
            if (callback != 0) {
                if ((callback & 3) != 0) {
                    throw GuestFault("invalid AX frame callback", callback,
                                     4, cpu.pc, MemoryAccess::execute);
                }
                memory.validate(callback, 4, cpu.pc,
                                MemoryAccess::execute);
            }
            cpu.gpr[3] = std::exchange(frame_callback_, callback);
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXRegisterAuxCallback",
        [this](CPUContext& cpu, GuestMemory& memory) {
            if (!ax_valid_device(cpu.gpr[3], cpu.gpr[4]) || cpu.gpr[5] >= 3) {
                cpu.gpr[3] = static_cast<uint32_t>(-1);
                return HleAction::return_to_lr;
            }
            if (cpu.gpr[6] != 0) {
                memory.validate(cpu.gpr[6], 4, cpu.pc, MemoryAccess::execute);
            }
            const auto key =
                std::make_tuple(cpu.gpr[3], cpu.gpr[4], cpu.gpr[5]);
            if (cpu.gpr[6] == 0) {
                aux_callbacks_.erase(key);
            } else {
                aux_callbacks_[key] = {cpu.gpr[6], cpu.gpr[7]};
            }
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetAuxReturnVolume",
        [this](CPUContext& cpu, GuestMemory&) {
            if (!ax_valid_device(cpu.gpr[3], cpu.gpr[4]) || cpu.gpr[5] >= 3) {
                cpu.gpr[3] = static_cast<uint32_t>(-1);
            } else {
                aux_return_volume_[ax_slot(cpu.gpr[3], cpu.gpr[4])][cpu.gpr[5]] =
                    static_cast<uint16_t>(cpu.gpr[6]);
                cpu.gpr[3] = 0;
            }
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXGetAuxCallback",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const auto callback = aux_callbacks_.find(
                std::make_tuple(cpu.gpr[3], cpu.gpr[4], cpu.gpr[5]));
            if (cpu.gpr[6] != 0) {
                memory.write32(cpu.gpr[6],
                               callback == aux_callbacks_.end()
                                   ? 0
                                   : callback->second.first,
                               cpu.pc);
            }
            if (cpu.gpr[7] != 0) {
                memory.write32(cpu.gpr[7],
                               callback == aux_callbacks_.end()
                                   ? 0
                                   : callback->second.second,
                               cpu.pc);
            }
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXUserBegin",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = static_cast<uint32_t>(audio_protect_depth_++);
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXUserEnd",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = static_cast<uint32_t>(audio_protect_depth_--);
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXUserIsProtected",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = audio_protect_depth_ > 0;
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXGetDeviceFinalMixCallback",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t device = cpu.gpr[3];
            if (device >= final_mix_callbacks_.size()) {
                throw GuestFault("invalid AX device", device, 4, cpu.pc,
                                 MemoryAccess::read);
            }
            if (cpu.gpr[4] != 0) {
                memory.write32(cpu.gpr[4], final_mix_callbacks_[device],
                               cpu.pc);
            }
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXDeregisterAppFrameCallback",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t callback = cpu.gpr[3];
            if (callback == 0) {
                cpu.gpr[3] = static_cast<uint32_t>(-17);
                return HleAction::return_to_lr;
            }
            const auto registered = std::find(app_frame_callbacks_.begin(),
                                              app_frame_callbacks_.end(), callback);
            if (registered == app_frame_callbacks_.end()) {
                cpu.gpr[3] = static_cast<uint32_t>(-16);
                return HleAction::return_to_lr;
            }
            *registered = 0;
            if (machine_ != nullptr &&
                std::find(app_frame_callbacks_.begin(), app_frame_callbacks_.end(),
                          callback) == app_frame_callbacks_.end() &&
                frame_callback_ != callback) {
                machine_->cancel_pending_callbacks(callback);
            }
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetDRCVSMode",
        [this](CPUContext& cpu, GuestMemory&) {
            drcvs_mode_ = cpu.gpr[3];
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXGetDRCVSMode",
        [this](CPUContext& cpu, GuestMemory& memory) {
            if (cpu.gpr[3] != 0) {
                memory.write32(cpu.gpr[3], drcvs_mode_, cpu.pc);
            }
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    const char* const audio_success[] = {
        "AXSetDefaultMixerSelect", "AXSetDeviceLinearUpsampler",
        "AXSetDeviceCompressor",
        "AXSetDRCVSLC",
        "AXSetDRCVSDownmixBalance", "AXSetDRCVSLimiter",
        "AXSetDRCVSLimiterThreshold", "AXSetDRCVSOutputGain",
        "AXSetDRCVSSpeakerPosition", "AXSetDRCVSSurroundDepth",
        "AXSetDRCVSSurroundLevelGain", "AXGetSwapProfile",
        "DRCVS_Process", "DRCVS_SetOutputMode"};
    for (const char* symbol : audio_success) {
        register_handler("snd_core", symbol,
                         [](CPUContext& cpu, GuestMemory&) {
                             cpu.gpr[3] = 0;
                             return HleAction::return_to_lr;
                         });
    }
    register_handler(
        "snd_core", "AXSetDeviceUpsampleStage",
        [this](CPUContext& cpu, GuestMemory&) {
            device_upsample_stages_[cpu.gpr[3]] = cpu.gpr[4];
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXGetDeviceUpsampleStage",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t device = cpu.gpr[3];
            if (cpu.gpr[4] != 0) {
                const auto stage = device_upsample_stages_.find(device);
                memory.write32(cpu.gpr[4],
                               stage == device_upsample_stages_.end()
                                   ? 0
                                   : stage->second,
                               cpu.pc);
            }
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    const char* const audio_void[] = {
        "AXComputeLpfCoefs", "AXDecodeAdpcmData", "AXRmtAdvancePtr",
        "AXSetVoiceBiquad", "AXSetVoiceBiquadCoefs", "AXSetVoiceLpf",
        "AXSetVoiceLpfCoefs", "AXSetVoiceRmtIIR",
        "AXSetVoiceRmtIIRCoefs", "AXSetVoiceRmtOn",
        "AXSetVoiceSrcType"};
    for (const char* symbol : audio_void) {
        register_handler(
            "snd_core", symbol,
            [](CPUContext&, GuestMemory&) {
                return HleAction::return_to_lr;
            });
    }
    for (const char* symbol :
         {"AXRmtGetSamples", "AXRmtGetSamplesLeft"}) {
        register_handler(
            "snd_core", symbol,
            [](CPUContext& cpu, GuestMemory&) {
                cpu.gpr[3] = 0;
                return HleAction::return_to_lr;
            });
    }
    const char* const audio_zero_output[] = {"AXGetDeviceMode"};
    for (const char* symbol : audio_zero_output) {
        register_handler(
            "snd_core", symbol,
            [](CPUContext& cpu, GuestMemory& memory) {
                if (cpu.gpr[4] != 0) {
                    memory.write32(cpu.gpr[4], 0, cpu.pc);
                }
                cpu.gpr[3] = 0;
                return HleAction::return_to_lr;
            });
    }
    register_handler(
        "vpad", "VPADRead",
        [this](CPUContext& cpu, GuestMemory& memory) {
            constexpr uint32_t kVpadStatusSize = 0xAC;
            const uint32_t channel = cpu.gpr[3];
            const bool script_only =
                NWII_CACHED_GETENV("NWIIU_PAD_SCRIPT_ONLY") != nullptr;
            VpadInput host;
            if (channel == 0 && !script_only && cpu.gpr[5] != 0) {
                std::lock_guard lock(vpad_input_mutex_);
                host = vpad_input_;
            }
            uint32_t samples = 0;
            uint32_t error = 0xFFFFFFFF;
            if (cpu.gpr[5] != 0) {
                if (cpu.gpr[3] < 2) {
                    memory.validate_range(cpu.gpr[4], kVpadStatusSize, cpu.pc,
                                          MemoryAccess::write);
                    for (uint32_t offset = 0; offset < kVpadStatusSize;
                         ++offset) {
                        memory.write8(cpu.gpr[4] + offset, 0, cpu.pc);
                    }
                    if (cpu.gpr[3] == 0) {
                        // pad 0 is always connected (Cemu VPADRead);
                        // NWIIU_PAD_SCRIPT adds scripted presses by swap.
                        const uint32_t input_swap = gx2_.state().swap_count;
                        const uint32_t scripted = scripted_pad_buttons(input_swap);
                        const uint32_t host_buttons = host.buttons;
                        const uint32_t held = host_buttons | scripted;
                        memory.write32(cpu.gpr[4], held, cpu.pc);
                        {
                            // VPADStatus lStick +0x0C/+0x10, rStick +0x14/+0x18 (floats)
                            float lx = host.sticks[0];
                            float ly = host.sticks[1];
                            float rx = host.sticks[2];
                            float ry = host.sticks[3];
                            const uint32_t mask = scripted_pad().mask(gx2_.state().swap_count);
                            float slx, sly, srx, sry;
                            PadScript::sticks(mask, slx, sly, srx, sry);
                            if (mask & (PadScript::kLSU | PadScript::kLSD |
                                        PadScript::kLSL | PadScript::kLSR)) {
                                lx = slx; ly = sly;
                            }
                            if (mask & (PadScript::kRSU | PadScript::kRSD |
                                        PadScript::kRSL | PadScript::kRSR)) {
                                rx = srx; ry = sry;
                            }
                            scripted_pad().left_stick(gx2_.state().swap_count, lx, ly);
                            const float axes[4] = {lx, ly, rx, ry};
                            if (NWII_CACHED_GETENV("NWIIU_PAD_EVENT_TRACE") != nullptr) {
                                static std::array<float, 4> previous_axes{};
                                static uint32_t previous_buttons{}, events{};
                                if (held != previous_buttons ||
                                    !std::equal(std::begin(axes), std::end(axes),
                                                previous_axes.begin())) {
                                    if (events++ < 512) {
                                        std::fprintf(stderr,
                                            "PAD-EVENT swap=%llu thread=%08X lr=%08X "
                                            "held=%08X lx=%.2f ly=%.2f rx=%.2f ry=%.2f\n",
                                            static_cast<unsigned long long>(gx2_.state().swap_count),
                                            machine_ == nullptr ? 0 : machine_->current_thread_address(),
                                            cpu.lr, held, lx, ly, rx, ry);
                                    }
                                    previous_buttons = held;
                                    std::copy(std::begin(axes), std::end(axes), previous_axes.begin());
                                }
                            }
                            for (uint32_t i = 0; i < 4; ++i) {
                                uint32_t bits;
                                std::memcpy(&bits, &axes[i], 4);
                                memory.write32(cpu.gpr[4] + 0x0C + 4 * i, bits, cpu.pc);
                            }
                        }
                        memory.write32(cpu.gpr[4] + 4,
                                       held & ~vpad_last_buttons_, cpu.pc);
                        memory.write32(cpu.gpr[4] + 8,
                                       vpad_last_buttons_ & ~held, cpu.pc);
                        const bool pointer_sample = !script_only && next_vpad_touch();
                        if (pointer_sample) {
                            if (vpad_touch_.arrival_us != 0) {
                                const auto read_us = std::chrono::duration_cast<
                                    std::chrono::microseconds>(
                                    std::chrono::steady_clock::now().time_since_epoch()).count();
                                std::fprintf(stderr, "DRC-TOUCH-READ swap=%u down=%u motion=%u "
                                                     "raw=%u,%u arrival_us=%llu read_us=%lld\n",
                                             input_swap, unsigned(vpad_touch_.down),
                                             unsigned(vpad_touch_.motion), unsigned(vpad_touch_.x),
                                             unsigned(vpad_touch_.y),
                                             static_cast<unsigned long long>(vpad_touch_.arrival_us),
                                             static_cast<long long>(read_us));
                            }
                        }
                        for (uint32_t i = 0; i < 3; ++i) {
                            uint32_t acceleration, gyro;
                            std::memcpy(&acceleration, &host.acceleration[i], sizeof(acceleration));
                            std::memcpy(&gyro, &host.gyro[i], sizeof(gyro));
                            memory.write32(cpu.gpr[4] + 0x1C + 4 * i, acceleration, cpu.pc);
                            memory.write32(cpu.gpr[4] + 0x38 + 4 * i, gyro, cpu.pc);
                        }
                        // Preserve every captured mouse press, motion and release.
                        // Use hardware touch when the pointer is idle.
                        VpadTouch touch;
                        if (!script_only) {
                            if (pointer_sample || vpad_touch_.down) {
                                touch = vpad_touch_;
                                vpad_dsu_touch_ = {};
                            } else if (host.touch.down) {
                                vpad_dsu_touch_ = host.touch;
                                touch = {host.touch.x, host.touch.y, true};
                            } else if (vpad_dsu_touch_.down) {
                                // Release at the last hardware position, including on disconnect.
                                touch = {vpad_dsu_touch_.x, vpad_dsu_touch_.y, false};
                                vpad_dsu_touch_ = {};
                            } else {
                                touch = vpad_touch_;
                            }
                        }
                        // wwhd3: scripted GamePad touch (pad script TOUCH:x:y) wins
                        // while held (also under NWIIU_PAD_SCRIPT_ONLY); released
                        // (down=0) once its frames end.
                        if (float tx = 0.f, ty = 0.f;
                            scripted_pad().touch_point(input_swap, tx, ty)) {
                            uint16_t rx = 0, ry = 0;
                            PadScript::touch_raw(tx, ty, rx, ry);
                            touch = VpadTouch{rx, ry, true, false, 0};
                        }
                        // The normal and two filtered slots share one sample.
                        for (const uint32_t offset : {0x52u, 0x5Au, 0x62u}) {
                            if (touch.x != 0 || touch.y != 0 || touch.down) {
                                memory.write16(cpu.gpr[4] + offset, touch.x, cpu.pc);
                                memory.write16(cpu.gpr[4] + offset + 2, touch.y, cpu.pc);
                                memory.write16(cpu.gpr[4] + offset + 4, touch.down ? 1 : 0, cpu.pc);
                            }
                            memory.write16(cpu.gpr[4] + offset + 6, touch.down ? 0 : 3, cpu.pc);
                        }
                        // Neutral orientation for keyboard and pointer input.
                        memory.write32(cpu.gpr[4] + 0x6C, 0x3F800000, cpu.pc);
                        memory.write32(cpu.gpr[4] + 0x7C, 0x3F800000, cpu.pc);
                        memory.write32(cpu.gpr[4] + 0x8C, 0x3F800000, cpu.pc);
                        memory.write8(cpu.gpr[4] + 0xA1, 0xC0, cpu.pc);
                        if (NWII_CACHED_GETENV("NWIIU_PAD_TRACE") != nullptr) {
                            static uint32_t last_swap = ~0u, calls = 0;
                            const uint32_t sw = gx2_.state().swap_count;
                            if (sw != last_swap) {
                                if (last_swap != ~0u && (last_swap % 20) == 0)
                                    std::fprintf(stderr, "PADCALLS swap=%u calls=%u count=%u\n",
                                                 last_swap, calls, cpu.gpr[5]);
                                last_swap = sw; calls = 0;
                            }
                            ++calls;
                        }
                        if (NWII_CACHED_GETENV("NWIIU_PAD_TRACE") != nullptr) {
                            static uint32_t previous_host = ~0u;
                            static uint32_t previous_script = ~0u;
                            if (host_buttons != previous_host ||
                                scripted != previous_script) {
                                std::fprintf(stderr,
                                             "PAD state=%08X host=%08X "
                                             "script=%08X swap=%u lr=%08X\n",
                                             held, host_buttons, scripted,
                                             input_swap, cpu.lr);
                                previous_host = host_buttons;
                                previous_script = scripted;
                            }
                        }
                        vpad_last_buttons_ = held;
                        samples = 1;
                        error = 0;
                    } else {
                        error = 0xFFFFFFFE;
                    }
                } else {
                    error = 0xFFFFFFFE;
                }
            }
            if (cpu.gpr[6] != 0) {
                memory.write32(cpu.gpr[6], error, cpu.pc);
            }
            cpu.gpr[3] = samples;
            static uint32_t vpad_trace_count = 0;
            if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr &&
                vpad_trace_count++ < 32) {
                std::fprintf(stderr,
                             "VPAD_READ caller=%08X channel=%u buttons=%08X "
                             "connected=%u samples=%u error=%08X\n",
                             cpu.lr, channel, host.buttons,
                             unsigned(channel == 0), samples, error);
            }
            return HleAction::return_to_lr;
        });
    for (const char* symbol : {"Initialize__Q2_2nn2acFv",
                               "Connect__Q2_2nn2acFv",
                               "Finalize__Q2_2nn2acFv",
                               "Close__Q2_2nn2acFv"}) {
        register_handler(
            "nn_ac", symbol,
            [](CPUContext& cpu, GuestMemory&) {
                cpu.gpr[3] = 0;
                return HleAction::return_to_lr;
            });
    }
    register_handler(
        "nn_ac", "GetLastErrorCode__Q2_2nn2acFPUi",
        [](CPUContext& cpu, GuestMemory& memory) {
            if (cpu.gpr[3] != 0) {
                memory.write32(cpu.gpr[3], UINT32_MAX, cpu.pc);
            }
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    for (const char* symbol : {"socket_lib_init", "socket_lib_finish",
                               "NSSLInit", "NSSLFinish"}) {
        register_handler(
            "nsysnet", symbol,
            [](CPUContext& cpu, GuestMemory&) {
                cpu.gpr[3] = 0;
                return HleAction::return_to_lr;
            });
    }
    for (const char* symbol : {"curl_global_init_mem",
                               "curl_global_cleanup"}) {
        register_handler(
            "nlibcurl", symbol,
            [](CPUContext& cpu, GuestMemory&) {
                cpu.gpr[3] = 0;
                return HleAction::return_to_lr;
            });
    }
    register_handler(
        "vpad", "VPADGetTPCalibratedPoint",
        [](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t output = cpu.gpr[4];
            const uint32_t input = cpu.gpr[5];
            memory.validate_range(output, 8, cpu.pc, MemoryAccess::write);
            memory.validate_range(input, 8, cpu.pc, MemoryAccess::read);
            const uint16_t x = memory.read16(input, cpu.pc);
            const uint16_t y = memory.read16(input + 2, cpu.pc);
            const uint16_t touched = memory.read16(input + 4, cpu.pc);
            const uint16_t validity = memory.read16(input + 6, cpu.pc);
            memory.write16(output,
                           static_cast<uint16_t>(static_cast<float>(x) *
                                                 (1280.0f / 4096.0f)),
                           cpu.pc);
            memory.write16(output + 2,
                           static_cast<uint16_t>((4096.0f - y) *
                                                 (720.0f / 4096.0f)),
                           cpu.pc);
            memory.write16(output + 4, touched, cpu.pc);
            memory.write16(output + 6, validity, cpu.pc);
            return HleAction::return_to_lr;
        });
    for (const char* symbol :
         {"Initialize__Q2_2nn4bossFv", "Finalize__Q2_2nn4bossFv",
          "Initialize__Q3_2nn4boss17PlayReportSettingFPvUi",
          "Set__Q3_2nn4boss17PlayReportSettingFPCcUi",
          "Initialize__Q3_2nn4boss4TaskFPCcUi",
          "Initialize__Q3_2nn4boss4TaskFPCc",
          "Register__Q3_2nn4boss4TaskFRQ3_2nn4boss11TaskSetting",
          "Set__Q3_2nn4boss17PlayReportSettingFUiT1",
          "StartScheduling__Q3_2nn4boss4TaskFb",
          "Unregister__Q3_2nn4boss4TaskFv"}) {
        register_handler(
            "nn_boss", symbol,
            [](CPUContext& cpu, GuestMemory&) {
                cpu.gpr[3] = 0;
                return HleAction::return_to_lr;
            });
    }
    // SpotPass tasks never exist (offline; WWHD fails nn_boss init), so
    // every task query reports zero / no result and clears its out-parameter.
    for (const char* symbol :
         {"GetContentLength__Q3_2nn4boss4TaskCFPUi",
          "GetHttpStatusCode__Q3_2nn4boss4TaskCFPUi",
          "GetProcessedLength__Q3_2nn4boss4TaskCFPUi",
          "GetResult__Q3_2nn4boss4TaskCFPUi",
          "GetTurnState__Q3_2nn4boss4TaskCFPUi"}) {
        register_handler(
            "nn_boss", symbol,
            [](CPUContext& cpu, GuestMemory& memory) {
                if (cpu.gpr[4] != 0) {
                    memory.write32(cpu.gpr[4], 0, cpu.pc);
                }
                cpu.gpr[3] = 0;
                return HleAction::return_to_lr;
            });
    }
    // Browser launch is unavailable on this runtime.
    register_handler(
        "sysapp", "SYSSwitchToBrowserForViewer",
        [](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    register_lzma920(*this);
    register_handler(
        "nn_boss", "IsInitialized__Q2_2nn4bossFv",
        [](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = 1;
            return HleAction::return_to_lr;
        });
    register_handler(
        "nn_boss", "IsRegistered__Q3_2nn4boss4TaskCFv",
        [](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    for (const char* symbol :
         {"__ct__Q3_2nn4boss17PlayReportSettingFv",
          "__ct__Q3_2nn4boss4TaskFv",
          "__dt__Q3_2nn4boss17PlayReportSettingFv",
          "__dt__Q3_2nn4boss4TaskFv"}) {
        register_handler(
            "nn_boss", symbol,
            [](CPUContext&, GuestMemory&) {
                return HleAction::return_to_lr;
            });
    }
    // Offline stubs for system services Wind Waker HD reaches during boot but
    // which have no local meaning (no network, no Miiverse, no account UI).
    // Each returns the "nothing here / not available" answer and never
    // touches guest memory beyond the documented out-parameter.
    for (const char* symbol :
         {"VPADBASEGetHeadphoneStatus", "WPADGetBatteryLevel",
          "SYSLaunchAccount", "SYSLaunchSettings",
          "GetPrincipalId__Q2_2nn3actFv"}) {
        const char* module =
            std::string_view(symbol) == "VPADBASEGetHeadphoneStatus"
                ? "vpadbase"
            : std::string_view(symbol) == "WPADGetBatteryLevel" ? "padscore"
            : std::string_view(symbol).starts_with("SYSLaunch") ? "sysapp"
                                                                : "nn_act";
        register_handler(module, symbol,
                         [](CPUContext& cpu, GuestMemory&) {
                             cpu.gpr[3] = 0;
                             return HleAction::return_to_lr;
                         });
    }
    register_handler("padscore", "WPADControlMotor",
                     [](CPUContext&, GuestMemory&) {
                         return HleAction::return_to_lr;
                     });
    // WPADProbe(chan, type*): no Wii remote is ever attached (-1).
    register_handler(
        "padscore", "WPADProbe",
        [](CPUContext& cpu, GuestMemory& memory) {
            if (cpu.gpr[4] != 0) {
                memory.write32(cpu.gpr[4], 0xFFu, cpu.pc);
            }
            cpu.gpr[3] = 0xFFFFFFFFu;
            return HleAction::return_to_lr;
        });
    // ENVGetEnvironmentVariable(name, buffer, size): the environment is empty.
    register_handler(
        "coreinit", "ENVGetEnvironmentVariable",
        [](CPUContext& cpu, GuestMemory& memory) {
            if (cpu.gpr[4] != 0 && cpu.gpr[5] != 0) {
                memory.write8(cpu.gpr[4], 0, cpu.pc);
            }
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    // Miiverse (nn_olv): offline. Parameter setters, accessors and
    // constructors are inert; operations that would talk to the server fail.
    for (const char* symbol : {
          "GetAppData__Q3_2nn3olv18DownloadedDataBaseCFPUcPUiUi",
          "GetBodyMemo__Q3_2nn3olv18DownloadedDataBaseCFPUcPUiUi",
          "GetBodyText__Q3_2nn3olv18DownloadedDataBaseCFPwUi",
          "GetCommentCount__Q3_2nn3olv18DownloadedPostDataCFv",
          "GetEmpathyCount__Q3_2nn3olv18DownloadedPostDataCFv",
          "GetErrorCode__Q2_2nn3olvFRCQ2_2nn6Result",
          "GetExternalImageDataSize__Q3_2nn3olv18DownloadedDataBaseCFv",
          "GetMiiNickname__Q3_2nn3olv18DownloadedDataBaseCFv",
          "GetPostDate__Q3_2nn3olv18DownloadedDataBaseCFv",
          "GetPostId__Q3_2nn3olv18DownloadedDataBaseCFv",
          "GetResultByPostApp__Q2_2nn3olvFv",
          "GetTopicTag__Q3_2nn3olv18DownloadedDataBaseCFv",
          "GetUserPid__Q3_2nn3olv18DownloadedDataBaseCFv",
          "SetAppData__Q3_2nn3olv15UploadParamBaseFPCUcUi",
          "SetBodyTextMaxLength__Q3_2nn3olv28UploadPostDataByPostAppParamFUi",
          "SetExternalImageData__Q3_2nn3olv15UploadParamBaseFPCUcUi",
          "SetFlags__Q3_2nn3olv25DownloadPostDataListParamFUi",
          "SetFlags__Q3_2nn3olv28UploadPostDataByPostAppParamFUi",
          "SetPostDataMaxNum__Q3_2nn3olv25DownloadPostDataListParamFUi",
          "SetPostId__Q3_2nn3olv19StartPortalAppParamFPCc",
          "SetPostId__Q3_2nn3olv28UploadEmpathyToPostDataParamFPCc",
          "SetSearchKey__Q3_2nn3olv15UploadParamBaseFPCwUc",
          "SetSearchKey__Q3_2nn3olv25DownloadPostDataListParamFPCwUc",
          "SetTopicTag__Q3_2nn3olv15UploadParamBaseFPCw",
          "SetUserPid__Q3_2nn3olv19StartPortalAppParamFUi",
          "TestFlags__Q3_2nn3olv18DownloadedDataBaseCFUi",
          "__ct__Q3_2nn3olv19StartPortalAppParamFv",
          "__ct__Q3_2nn3olv28UploadEmpathyToPostDataParamFv",
          "__ct__Q3_2nn3olv28UploadPostDataByPostAppParamFv",
          "__dt__Q3_2nn3olv15UploadParamBaseFv",
          "__dt__Q3_2nn3olv18DownloadedDataBaseFv"}) {
        register_handler("nn_olv", symbol,
                         [](CPUContext& cpu, GuestMemory&) {
                             cpu.gpr[3] = 0;
                             return HleAction::return_to_lr;
                         });
    }
    for (const char* symbol : {
          "Cancel__Q2_2nn3olvFv",
          "DownloadExternalImageData__Q3_2nn3olv18DownloadedDataBaseCFPvPUiUi",
          "DownloadPostDataList__Q2_2nn3olvFPQ3_2nn3olv19DownloadedTopicDataPQ3_2nn3olv18DownloadedPostDataPUiUiPCQ3_2nn3olv25DownloadPostDataListParam",
          "StartPortalApp__Q2_2nn3olvFPCQ3_2nn3olv19StartPortalAppParam",
          "UploadEmpathyToPostData__Q2_2nn3olvFPCQ3_2nn3olv28UploadEmpathyToPostDataParam",
          "UploadPostDataByPostApp__Q2_2nn3olvFPCQ3_2nn3olv28UploadPostDataByPostAppParam"}) {
        register_handler("nn_olv", symbol,
                         [](CPUContext& cpu, GuestMemory&) {
                             cpu.gpr[3] = 0xA1103000u;  // failure result
                             return HleAction::return_to_lr;
                         });
    }
}

CafeRuntime::AxVoice& CafeRuntime::ax_voice(uint32_t address) {
    if (address < kAxVoiceBase ||
        address >= kAxVoiceBase + ax_voices_.size() * kAxVoiceSize ||
        (address - kAxVoiceBase) % kAxVoiceSize != 0) {
        throw GuestFault("invalid AX voice", address, kAxVoiceSize, 0,
                         MemoryAccess::read);
    }
    auto& voice = ax_voices_[(address - kAxVoiceBase) / kAxVoiceSize];
    if (!voice.acquired) {
        throw GuestFault("unacquired AX voice", address, kAxVoiceSize, 0,
                         MemoryAccess::read);
    }
    return voice;
}

void CafeRuntime::trace_audio_voice(const char* operation, const CPUContext& cpu, const AxVoice& voice) {
    if (!audio_capture_ || audio_capture_->done || audio_capture_->events >= 4096) return;
    ++audio_capture_->events;
    std::fprintf(stderr,
        "AUDIO-VOICE-UPDATE frame=%u op=%s voice=%08X lr=%08X arg4=%08X arg5=%08X data=%08X offset=%u end=%u loop=%u loops=%u\n",
        audio_capture_->frame, operation, cpu.gpr[3], cpu.lr, cpu.gpr[4], cpu.gpr[5],
        voice.sample_data, voice.current_offset, voice.end_offset, voice.loop_offset, voice.loop_count);
}

int16_t CafeRuntime::decode_audio_sample(AxVoice& voice) {
    if (voice.sample_data == 0) {
        return 0;
    }
    if (voice.format == 0x0A) {
        return static_cast<int16_t>(
            image_.memory.read16(voice.sample_data + voice.current_offset * 2, 0));
    }
    if (voice.format == 0x19) {
        return static_cast<int16_t>(
            image_.memory.read8(voice.sample_data + voice.current_offset, 0) << 8);
    }
    if (voice.format != 0) {
        return 0;
    }
    if ((voice.current_offset & 0xF) < 2) {
        voice.pred_scale =
            image_.memory.read8(voice.sample_data + voice.current_offset / 2, 0);
        voice.current_offset += 2;
    }
    const uint8_t packed =
        image_.memory.read8(voice.sample_data + voice.current_offset / 2, 0);
    int32_t nibble =
        (voice.current_offset & 1) == 0 ? packed >> 4 : packed & 0xF;
    if (nibble >= 8) {
        nibble -= 16;
    }
    const uint32_t coefficient = (voice.pred_scale >> 4) & 7;
    const int32_t decoded =
        ((1 << (voice.pred_scale & 0xF)) * nibble) +
        ((0x400 + voice.coefficients[coefficient * 2] * voice.previous[0] +
          voice.coefficients[coefficient * 2 + 1] * voice.previous[1]) >>
         11);
    return static_cast<int16_t>(
        std::clamp(decoded, int32_t{INT16_MIN}, int32_t{INT16_MAX}));
}

bool CafeRuntime::advance_audio_voice(AxVoice& voice) {
    const int16_t sample = decode_audio_sample(voice);
    if (audio_capture_ && audio_capture_->active) {
        auto& samples = audio_capture_->source[static_cast<size_t>(&voice - ax_voices_.data())];
        // Ratios are guest-controlled; bound diagnostics even for malformed SRC.
        if (samples.size() < 4096) samples.push_back(sample);
    }
    voice.previous[1] = voice.previous[0];
    voice.previous[0] = sample;
    if (voice.current_offset == ax_relative_offset(voice.end_data, voice.end_offset, voice.sample_data, voice.format)) {
        ++voice.loop_count;
        if (!voice.looping) {
            voice.playing = false;
            return false;
        }
        voice.current_offset = voice.loop_offset;
        voice.sample_data = voice.loop_data;
        voice.pred_scale = voice.loop_pred_scale;
        if (!voice.streaming) {
            voice.previous = voice.loop_previous;
        }
        return true;
    }
    ++voice.current_offset;
    if (voice.format == 0 && (voice.current_offset & 0xF) < 2) {
        voice.pred_scale =
            image_.memory.read8(voice.sample_data + voice.current_offset / 2, 0);
        voice.current_offset += 2;
    }
    return true;
}

void CafeRuntime::mix_audio_frame() {
    if (audio_capture_) audio_capture_->begin();
    // Slot (TV / DRC0 / DRC1), bus (main / Aux A/B/C), channel, sample.
    using Channels = std::array<std::array<int64_t, kAxSamples>, 6>;
    std::array<std::array<Channels, 4>, 3> buses{};
    const bool trace_music = NWII_CACHED_GETENV("NWIIU_MUSIC_TRACE") != nullptr;
    const bool trace_audio =
        NWII_CACHED_GETENV("NWIIU_AUDIO_TRACE") != nullptr;
    uint32_t active_voices = 0;
    uint32_t playing_voices = 0;
    uint32_t voices_with_data = 0;
    uint32_t voices_with_volume = 0;
    uint32_t voices_with_route = 0;
    for (uint32_t index = 0; index < ax_voices_.size(); ++index) {
        auto& voice = ax_voices_[index];
        if (!voice.acquired || !voice.playing) {
            continue;
        }
        if (audio_capture_ && audio_capture_->active) {
            audio_capture_->metadata << audio_capture_->frame << '\t' << audio_capture_->host_ns << '\t' << index << '\t'
                << voice.sample_data << '\t' << voice.current_offset << '\t' << voice.end_offset << '\t'
                << voice.loop_offset << '\t' << voice.ratio << '\t' << voice.volume << '\t' << voice.format << '\n';
        }
        ++active_voices;
        ++playing_voices;
        voices_with_data += voice.sample_data != 0;
        voices_with_volume += voice.volume != 0;
        voices_with_route += voice.mix[0][0][0].volume[0] != 0 || voice.mix[0][0][1].volume[0] != 0;
        int32_t source_peak = 0;
        std::array<int64_t, kAxSamples> voice_samples{};
        uint32_t voice_sample_count = 0;
        for (uint32_t sample_index = 0;
             sample_index < audio_renderer_samples_ && voice.playing; ++sample_index) {
            const int16_t decoded = decode_audio_sample(voice);
            if (trace_music) {
                source_peak = std::max(source_peak, std::abs(static_cast<int32_t>(decoded)));
            }
            const int64_t sample = static_cast<int64_t>(decoded) * voice.volume / 0x8000;
            voice_samples[sample_index] = sample;
            ++voice_sample_count;
            voice.volume = static_cast<uint16_t>(std::clamp<int32_t>(
                static_cast<int32_t>(voice.volume) + voice.volume_delta, 0,
                UINT16_MAX));
            voice.fraction += voice.ratio;
            while (voice.fraction >= 0x10000 && voice.playing) {
                voice.fraction -= 0x10000;
                advance_audio_voice(voice);
            }
        }
        for (uint32_t device = 0; device < kAxDevices.size(); ++device) {
            for (uint32_t id = 0; id < kAxDevices[device]; ++id) {
                for (uint32_t channel = 0; channel < kAxChannels[device]; ++channel) {
                    auto& mix = voice.mix[device][id][channel];
                    for (uint32_t bus = 0; bus < 4; ++bus) {
                        auto& gain = mix.volume[bus];
                        const int16_t delta = mix.delta[bus];
                        if (gain == 0 && delta == 0) continue;
                        auto& output = buses[ax_slot(device, id)][bus][channel];
                        for (uint32_t i = 0; i < voice_sample_count; ++i) {
                            output[i] += voice_samples[i] * gain / 0x8000;
                            gain = static_cast<uint16_t>(std::clamp<int32_t>(
                                static_cast<int32_t>(gain) + delta, 0, UINT16_MAX));
                        }
                    }
                }
            }
        }
        if (audio_capture_ && audio_capture_->active) {
            const uint32_t rate = audio_renderer_samples_ * 1000 / 3;
            const auto name = "voice" + std::to_string(index);
            audio_capture_->write(name + "-source", audio_capture_->source[index],
                static_cast<uint32_t>(static_cast<uint64_t>(rate) * voice.ratio / 0x10000), 1);
            AxPlane output{};
            for (size_t i = 0; i < output.size(); ++i) output[i] = static_cast<int32_t>(voice_samples[i]);
            audio_capture_->write(name + "-src-gain", std::span<const int32_t>(output).first(audio_renderer_samples_), rate, 1);
        }
        if (trace_music) {
            static std::atomic<uint64_t> observations{};
            static std::atomic<uint32_t> reports{};
            const uint64_t sequence = observations.fetch_add(1, std::memory_order_relaxed) + 1;
            if ((sequence <= 8 || sequence % 1000 == 0) &&
                reports.fetch_add(1, std::memory_order_relaxed) < 128) {
                std::fprintf(stderr,
                    "MUSIC-SOURCE voice=%08X format=%04X data=%08X offset=%08X "
                    "peak=%d volume=%u route=%04X/%04X ratio=%08X\n",
                    kAxVoiceBase + index * kAxVoiceSize, voice.format, voice.sample_data,
                    voice.current_offset, source_peak, voice.volume,
                    voice.mix[0][0][0].volume[0], voice.mix[0][0][1].volume[0], voice.ratio);
            }
        }
        const uint32_t address = kAxVoiceBase + index * kAxVoiceSize;
        image_.memory.write32(address + 4, voice.playing, 0);
        image_.memory.write32(address + 0x40, ax_relative_offset(voice.sample_data, voice.current_offset, voice.data, voice.format), 0);
    }
    uint32_t nonzero = 0;
    int64_t peak = 0;
    for (uint32_t device = 0; device < kAxDevices.size(); ++device) {
        for (uint32_t id = 0; id < kAxDevices[device]; ++id) {
            const uint32_t slot = ax_slot(device, id);
            for (uint32_t bus = 0; bus < 4; ++bus) {
                const uint32_t base = bus == 0 ? kAxFinalMixData[device] :
                    ax_aux_data(device, id, bus - 1);
                if (bus != 0) {
                    // The real guest callback reads planar s32* channels through r3,
                    // user data in r4, and {u32 channels, u32 samples} through r5.
                    image_.memory.write32(base + kAxAuxInfo, kAxChannels[device], 0);
                    image_.memory.write32(base + kAxAuxInfo + 4, audio_renderer_samples_, 0);
                }
                for (uint32_t channel = 0; channel < kAxChannels[device]; ++channel) {
                    const uint32_t index = bus == 0 ? id * kAxChannels[device] + channel : channel;
                    const uint32_t samples = base + kAxSamplesOffset + index * kAxSampleStride;
                    if (bus != 0) image_.memory.write32(base + channel * 4, samples, 0);
                    AxPlane output{};
                    for (uint32_t i = 0; i < kAxSamples; ++i) {
                        const int64_t raw = buses[slot][bus][channel][i];
                        output[i] = static_cast<int32_t>(std::clamp<int64_t>(raw, INT32_MIN, INT32_MAX));
                        if (device == 0 && bus == 0 && channel < 2) {
                            nonzero += raw != 0;
                            peak = std::max(peak, std::abs(raw));
                        }
                    }
                    write_ax_plane(image_.memory, samples, output, audio_bulk_);
                }
            }
        }
    }
    if (audio_capture_) {
        const uint32_t rate = audio_renderer_samples_ * 1000 / 3;
        audio_capture_->planes("tv-main-input", image_.memory, kAxFinalMixData[0] + kAxSamplesOffset, audio_renderer_samples_, rate);
        audio_capture_->planes("tv-auxc-before", image_.memory, ax_aux_data(0, 0, 2) + kAxSamplesOffset, audio_renderer_samples_, rate);
    }
    if (trace_audio) {
        static std::atomic<uint64_t> frames{};
        const uint64_t sequence = frames.fetch_add(1, std::memory_order_relaxed) + 1;
        if (sequence <= 128 || sequence % 120 == 0) {
            std::fprintf(stderr,
                "AUDIO_MIX seq=%llu playing=%u data=%u volume=%u route=%u nonzero=%u peak=%lld\n",
                static_cast<unsigned long long>(sequence), playing_voices,
                voices_with_data, voices_with_volume, voices_with_route, nonzero,
                static_cast<long long>(peak));
        }
    }
}

void CafeRuntime::finish_audio_device(size_t device) {
    const auto configured = device_upsample_stages_.find(static_cast<uint32_t>(device));
    const bool before_final = configured == device_upsample_stages_.end() || configured->second == 0;
    const uint32_t count = before_final ? kAxSamples : audio_renderer_samples_;
    image_.memory.write16(kAxFinalMixData[device] + 6, static_cast<uint16_t>(count), 0);
    for (uint32_t id = 0; id < kAxDevices[device]; ++id) {
        for (uint32_t channel = 0; channel < kAxChannels[device]; ++channel) {
            const uint32_t main = kAxFinalMixData[device] + kAxSamplesOffset +
                (id * kAxChannels[device] + channel) * kAxSampleStride;
            std::array<int32_t, kAxSamples> input{};
            auto output = read_ax_plane(image_.memory, main, audio_bulk_);
            std::array<AxPlane, 3> returns{};
            for (uint32_t bus = 0; bus < 3; ++bus) {
                if (!aux_processed_[ax_slot(device, id)][bus]) continue;
                const uint32_t samples = ax_aux_data(device, id, bus) +
                    kAxSamplesOffset + channel * kAxSampleStride;
                returns[bus] = read_ax_plane(image_.memory, samples, audio_bulk_);
            }
            for (uint32_t i = 0; i < audio_renderer_samples_; ++i) {
                int64_t mixed = output[i];
                for (uint32_t bus = 0; bus < 3; ++bus) {
                    if (!aux_processed_[ax_slot(device, id)][bus]) continue;
                    mixed += static_cast<int64_t>(returns[bus][i]) *
                        aux_return_volume_[ax_slot(device, id)][bus] / 0x8000;
                }
                input[i] = static_cast<int32_t>(std::clamp<int64_t>(mixed, INT16_MIN, INT16_MAX));
            }
            for (uint32_t i = 0; i < count; ++i) {
                const uint32_t position = i * audio_renderer_samples_;
                const uint32_t index = position / count;
                const uint32_t next = std::min(index + 1, static_cast<uint32_t>(audio_renderer_samples_ - 1));
                const int64_t value = (static_cast<int64_t>(input[index]) * (count - position % count) +
                    static_cast<int64_t>(input[next]) * (position % count)) / count;
                output[i] = static_cast<int32_t>(value);
            }
            write_ax_plane(image_.memory, main, output, audio_bulk_);
        }
    }
    if (device == 0 && audio_capture_)
        audio_capture_->planes("tv-prefinal", image_.memory, kAxFinalMixData[0] + kAxSamplesOffset, count, count * 1000 / 3);
}

bool CafeRuntime::audio_callback_current(AudioCallbackStage stage, uint32_t data,
                                         uint32_t function, uint32_t user_data) const {
    if (stage == AudioCallbackStage::aux) {
        for (const auto& [key, callback] : aux_callbacks_) {
            const auto [device, id, bus] = key;
            if (ax_aux_data(device, id, bus) == data) return callback.first == function && callback.second == user_data;
        }
        return false;
    }
    if (stage == AudioCallbackStage::final) {
        for (size_t device = 0; device < kAxFinalMixData.size(); ++device) {
            if (kAxFinalMixData[device] == data) return final_mix_callbacks_[device] == function;
        }
        return false;
    }
    return true;
}

void CafeRuntime::begin_audio_callback(AudioCallbackStage stage, uint32_t data) {
    if (stage == AudioCallbackStage::begin) {
        aux_processed_ = {};
        mix_audio_frame();
    }
    if (stage == AudioCallbackStage::final) {
        for (size_t device = 0; device < kAxFinalMixData.size(); ++device) {
            if (kAxFinalMixData[device] == data) finish_audio_device(device);
        }
    }
}

void CafeRuntime::end_audio_callback(AudioCallbackStage stage, uint32_t data) {
    if (stage == AudioCallbackStage::aux) {
        if (audio_capture_ && data == ax_aux_data(0, 0, 2))
            audio_capture_->planes("tv-auxc-after", image_.memory, data + kAxSamplesOffset, audio_renderer_samples_, audio_renderer_samples_ * 1000 / 3);
        for (uint32_t slot = 0; slot < 3; ++slot) {
            for (uint32_t bus = 0; bus < 3; ++bus) {
                if (data == kAxAuxBase + (slot * 3 + bus) * kAxAuxStride) {
                    aux_processed_[slot][bus] = true;
                }
            }
        }
        if (NWII_CACHED_GETENV("NWIIU_MUSIC_TRACE") != nullptr) {
            static std::atomic<uint64_t> frames{};
            const uint64_t sequence = frames.fetch_add(1, std::memory_order_relaxed) + 1;
            if (sequence <= 8 || sequence % 1000 == 0) {
                std::fprintf(stderr, "MUSIC-AUX completed=%llu data=%08X\n",
                    static_cast<unsigned long long>(sequence), data);
            }
        }
    }
    if (stage == AudioCallbackStage::final) capture_audio_frame(data);
}

void CafeRuntime::prepare_audio_frame(uint32_t data) {
    if (data == kAxFinalMixData[0]) {
        aux_processed_ = {};
        mix_audio_frame();
        finish_audio_device(0);
    }
}

void CafeRuntime::capture_audio_frame(uint32_t data) {
    size_t device = 0;
    while (device < kAxFinalMixData.size() &&
           kAxFinalMixData[device] != data) {
        ++device;
    }
    if (device == kAxFinalMixData.size()) {
        return;
    }

    if (device == 0) {
        auto& frame = audio_frames_[audio_write_];
        uint32_t nonzero_samples = 0;
        int32_t peak = 0;
        const uint32_t count = image_.memory.read16(data + 6, 0);
        const uint32_t input_count = count == 96 ? 96 : kAxSamples;
        if (audio_capture_)
            audio_capture_->planes("tv-postfinal", image_.memory, data + kAxSamplesOffset, input_count, input_count * 1000 / 3);
        const std::array<AxPlane, 2> planes{
            read_ax_plane(image_.memory, data + kAxSamplesOffset, audio_bulk_),
            read_ax_plane(image_.memory, data + kAxSamplesOffset + kAxSampleStride, audio_bulk_)};
        for (uint32_t index = 0; index < kAxSamples; ++index) {
            for (uint32_t channel = 0; channel < 2; ++channel) {
                const uint32_t position = index * input_count;
                const uint32_t first = position / kAxSamples;
                const uint32_t next = std::min(first + 1, input_count - 1);
                const int32_t a = static_cast<int16_t>(planes[channel][first]);
                const int32_t b = static_cast<int16_t>(planes[channel][next]);
                const auto sample = static_cast<int16_t>((static_cast<int64_t>(a) * (kAxSamples - position % kAxSamples) +
                    static_cast<int64_t>(b) * (position % kAxSamples)) / kAxSamples);
                frame[index * 2 + channel] = sample;
                nonzero_samples += sample != 0;
                peak = std::max(peak, std::abs(static_cast<int32_t>(sample)));
            }
        }
        if (NWII_CACHED_GETENV("NWIIU_AUDIO_TRACE") != nullptr) {
            static std::atomic<uint64_t> captured_frames{};
            const uint64_t sequence =
                captured_frames.fetch_add(1, std::memory_order_relaxed) + 1;
            if (sequence <= 128 || sequence % 120 == 0) {
                std::fprintf(stderr,
                             "AUDIO_CAPTURE seq=%llu nonzero=%u peak=%d "
                             "queued=%zu\n",
                             static_cast<unsigned long long>(sequence),
                             nonzero_samples, peak, audio_count_);
            }
        }
        if (audio_capture_ && audio_capture_->active) {
            std::array<int32_t, kAudioFrameSamples> output{};
            std::copy(frame.begin(), frame.end(), output.begin());
            audio_capture_->write("host-output", output, 48000, 2);
        }
        audio_write_ = (audio_write_ + 1) % audio_frames_.size();
        if (audio_count_ == audio_frames_.size()) {
            audio_read_ = (audio_read_ + 1) % audio_frames_.size();
        } else {
            ++audio_count_;
        }
    }

    for (uint32_t slot = 0;
         slot < kAxChannels[device] * kAxDevices[device]; ++slot) {
        const uint32_t samples =
            data + kAxSamplesOffset + slot * kAxSampleStride;
        write_ax_plane(image_.memory, samples, {}, audio_bulk_);
    }
}

bool CafeRuntime::pop_audio_frame(
    std::array<int16_t, kAudioFrameSamples>& samples) {
    if (audio_count_ == 0) {
        return false;
    }
    samples = audio_frames_[audio_read_];
    if (NWII_CACHED_GETENV("NWIIU_AUDIO_TRACE") != nullptr) {
        static std::atomic<uint64_t> popped_frames{};
        const uint64_t sequence =
            popped_frames.fetch_add(1, std::memory_order_relaxed) + 1;
        if (sequence <= 128 || sequence % 120 == 0) {
            uint32_t nonzero_samples = 0;
            int32_t peak = 0;
            for (const int16_t sample : samples) {
                nonzero_samples += sample != 0;
                peak = std::max(peak, std::abs(static_cast<int32_t>(sample)));
            }
            std::fprintf(stderr,
                         "AUDIO_POP seq=%llu nonzero=%u peak=%d queued=%zu\n",
                         static_cast<unsigned long long>(sequence),
                         nonzero_samples, peak, audio_count_);
        }
    }
    audio_read_ = (audio_read_ + 1) % audio_frames_.size();
    --audio_count_;
    return true;
}

void CafeRuntime::service_audio_frame() {
    if (machine_ == nullptr) {
        return;
    }
    // 800 stereo samples cover one 60 Hz vblank. Color Splash requests a
    // swap interval of two (30 Hz), so its audio callbacks must advance twice
    // as far per rendered frame to keep Cafe audio at 48 kHz.
    const uint32_t interval =
        std::clamp(gx2_.state().swap_interval, 1u, 4u);
    queue_audio_samples(800 * interval);
}

void CafeRuntime::service_audio_clock(uint64_t monotonic_ns) {
    if (machine_ == nullptr) return;
    if (audio_host_ns_ == 0) {
        audio_host_ns_ = monotonic_ns;
        // Prime one video interval, then produce solely by elapsed host time.
        queue_audio_samples(800 * std::clamp(gx2_.state().swap_interval, 1u, 4u));
        return;
    }
    const uint64_t elapsed = monotonic_ns >= audio_host_ns_ ? monotonic_ns - audio_host_ns_ : 0;
    audio_host_ns_ = monotonic_ns;
    // Do not replay seconds of old sound after a paused/debugged process.
    const uint64_t bounded = std::min<uint64_t>(elapsed, 100'000'000);
    const uint64_t numerator = bounded * 48000 + audio_host_fraction_;
    audio_host_fraction_ = numerator % 1'000'000'000;
    queue_audio_samples(static_cast<uint32_t>(numerator / 1'000'000'000));
}

void CafeRuntime::queue_audio_samples(uint32_t samples) {
    audio_sample_phase_ += samples;
    while (audio_sample_phase_ >= kAxSamples) {
        audio_sample_phase_ -= kAxSamples;
        machine_->queue_callback(frame_callback_, 0, true);
        for (const uint32_t callback : app_frame_callbacks_) {
            machine_->queue_callback(callback, 0, true);
        }
        machine_->queue_audio_callback(0, {}, AudioCallbackStage::begin);
        if (audio_aux_enabled_) {
        for (const auto& [key, callback] : aux_callbacks_) {
            const auto [device, id, bus] = key;
            const uint32_t data = ax_aux_data(device, id, bus);
            machine_->queue_audio_callback(callback.first,
                {data, callback.second, data + kAxAuxInfo}, AudioCallbackStage::aux);
        }
        }
        for (size_t device = 0; device < final_mix_callbacks_.size(); ++device) {
            machine_->queue_audio_callback(final_mix_callbacks_[device],
                {kAxFinalMixData[device], 0, 0}, AudioCallbackStage::final);
        }
    }
}

void CafeRuntime::register_handler(std::string module, std::string symbol,
                                   HleHandler handler) {
    if (NWII_CACHED_GETENV("NWIIU_MUSIC_TRACE") != nullptr &&
        (module == "snd_core" || module == "sndcore2") &&
        (symbol == "AXRegisterAuxCallback" || symbol == "AXSetAuxReturnVolume" ||
         symbol == "AXRegisterDeviceFinalMixCallback")) {
        handler = [name = module + "::" + symbol, inner = std::move(handler)](
                      CPUContext& cpu, GuestMemory& memory) {
            static std::atomic<uint32_t> reports{};
            if (reports.fetch_add(1, std::memory_order_relaxed) < 128) {
                std::fprintf(stderr,
                    "MUSIC-CALL symbol=%s lr=%08X args=%08X/%08X/%08X/%08X/%08X\n",
                    name.c_str(), cpu.lr, cpu.gpr[3], cpu.gpr[4], cpu.gpr[5],
                    cpu.gpr[6], cpu.gpr[7]);
            }
            return inner(cpu, memory);
        };
    }
    const bool is_gx2_query_or_setup =
        symbol.starts_with("GX2Get") || symbol.starts_with("GX2Calc") ||
        symbol.starts_with("GX2Init") || symbol.starts_with("GX2Query") ||
        symbol.starts_with("GX2Temp") || symbol.starts_with("GX2Sample") ||
        symbol.starts_with("GX2GPUTime") ||
        symbol.starts_with("GX2DebugTag") ||
        symbol == "GX2SurfaceIsCompressed" ||
        symbol == "GX2SetDefaultAllocator" ||
        symbol == "GX2CopyDisplayList" ||
        symbol == "GX2SetSurfaceSwizzle" ||
        symbol == "GX2Flush" ||
        symbol == "GX2DrawDone" || symbol == "GX2WaitForVsync" ||
        symbol == "GX2SwapScanBuffers" || symbol == "GX2SetTVBuffer" ||
        symbol == "GX2SetDRCBuffer" || symbol == "GX2SetTVEnable" ||
        symbol == "GX2SetDRCEnable" || symbol == "GX2SetTVScale" ||
        symbol == "GX2SetDRCScale" || symbol == "GX2SetSwapInterval" ||
        symbol == "GX2SetDRCGamma" || symbol == "GX2Shutdown" ||
        // tphd-gx2: setup / debug calls and the tiling aperture (returns values)
        symbol == "GX2SetTVGamma" || symbol == "GX2SetMiscParam" ||
        symbol == "GX2PrintGPUStatus" || symbol == "GX2RSetAllocator" ||
        symbol == "GX2RGetDebugOptions" ||
        symbol == "GX2AllocateTilingApertureEx" ||
        symbol == "GX2FreeTilingAperture";
    const bool records_display_command =
        module == "gx2" && symbol != "GX2BeginDisplayListEx" &&
        symbol != "GX2GetCurrentDisplayList" &&
        symbol != "GX2EndDisplayList" &&
        symbol != "GX2PatchDisplayList" &&
        // Queries, setup routines, and list-copy helpers execute immediately;
        // only GPU state/draw calls belong in the deferred command stream.
        !is_gx2_query_or_setup;
    if (records_display_command) {
        const uint32_t command =
            gx2_.register_display_list_handler(symbol, handler);
        if (gx2lean::on(gx2lean::kRecord)) {
            // gx2lean: the recorder only reads the context; no copy.
            handler = [this, command, handler = std::move(handler)](
                          CPUContext& cpu, GuestMemory& memory) {
                if (gx2_.record_display_list_command(command, cpu)) {
                    return HleAction::return_to_lr;
                }
                return handler(cpu, memory);
            };
        } else {
            handler = [this, command, handler = std::move(handler)](
                          CPUContext& cpu, GuestMemory& memory) {
                const CPUContext recorded = cpu;
                if (gx2_.record_display_list_command(command, recorded)) {
                    return HleAction::return_to_lr;
                }
                return handler(cpu, memory);
            };
        }
    }
    // Flight recorder: GX2 calls (verbose) and H264 calls (light) record the
    // symbol hash and the first three argument registers. The wrapper is
    // installed only when the recorder is on, so off costs nothing.
    if (flightrec::on() && (module == "gx2" || module == "h264")) {
        const bool light = module != "gx2";
        if (light || flightrec::verbose()) {
            const uint64_t name_hash = flightrec::hash_str(symbol.c_str());
            const uint16_t ev =
                light ? flightrec::EvImportCall : flightrec::EvGx2Call;
            handler = [name_hash, ev, handler = std::move(handler)](
                          CPUContext& cpu, GuestMemory& memory) {
                flightrec::rec(ev, name_hash, cpu.gpr[3], cpu.gpr[4],
                               cpu.gpr[5]);
                return handler(cpu, memory);
            };
        }
    }
    if (startup_trace::enabled()) {
        handler = [name = module + "::" + symbol, inner = std::move(handler)](CPUContext& cpu, GuestMemory& memory) {
            startup_trace::Operation timing(name);
            return inner(cpu, memory);
        };
    }
    auto module_it = handlers_.try_emplace(std::move(module)).first;
    if (module_it->first == "snd_core") {
        auto& compatibility_handlers = handlers_["sndcore2"];
        if (!compatibility_handlers.contains(symbol)) {
            compatibility_handlers.emplace(symbol, handler);
        }
    }
    const auto [handler_it, inserted] =
        module_it->second.emplace(std::move(symbol), std::move(handler));
    if (!inserted) {
        throw std::invalid_argument("Cafe handler pair already registered: " +
                                    module_it->first + "::" +
                                    handler_it->first);
    }
}

void CafeRuntime::register_imports(Executor& executor) const {
    size_t missing_count = 0;

    for (const auto& [address, target] : image_.imports) {
        if (target.guest_target != 0) {
            executor.register_hle(address, [pc = target.guest_target](
                CPUContext& cpu, GuestMemory&) {
                cpu.pc = pc;
                return HleAction::reschedule;
            });
            continue;
        }
        // _iob is data, initialized by CafeCoreinit at its import address.
        if (target.module == "coreinit" &&
            (target.symbol == "_iob" || target.symbol == "environ" ||
             target.symbol == "__gh_FOPEN_MAX" ||
             target.symbol == "__cpp_exception_init_ptr" ||
             target.symbol == "__cpp_exception_cleanup_ptr")) {
            continue;  // data, initialized by CafeCoreinit
        }
        const auto module = handlers_.find(target.module);

        if (module != handlers_.end()) {
            const auto handler = module->second.find(target.symbol);

            if (handler != module->second.end()) {
                executor.register_hle(address, handler->second);
                continue;
            }
        }

        ++missing_count;
        std::cout << "MISSING HLE: " << target.module << "::"
                  << target.symbol << " at 0x" << std::hex << address
                  << std::dec << '\n';
        // Bring-up aid (default off): NWIIU_STUB_MISSING_HLE=1 installs a stub
        // that returns 0 in r3 and logs its first call, so one run lists every
        // missing import a title reaches instead of stopping at the first.
        if (stub_missing_hle()) {
            executor.register_hle(address, missing_hle_stub(target));
        }
    }

    std::cout << "Total missing HLE imports: " << missing_count << '\n';
}
} // namespace nwii::runtime

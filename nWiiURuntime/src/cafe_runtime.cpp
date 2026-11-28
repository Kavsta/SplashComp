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
#include <stdexcept>
#include <string>
#include <vector>
#include <utility>
#include <zlib.h>
#include "runtime/pad_script.h"

namespace nwii::runtime {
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
}

void CafeRuntime::set_vpad_sticks(float lx, float ly, float rx, float ry) {
    vpad_connected_ = true;
    vpad_sticks_ = {lx, ly, rx, ry};
    for (size_t i = 0; i < vpad_sticks_.size(); i += 2) {
        auto& x = vpad_sticks_[i];
        auto& y = vpad_sticks_[i + 1];
        x = std::isfinite(x) ? std::clamp(x, -1.0f, 1.0f) : 0.0f;
        y = std::isfinite(y) ? std::clamp(y, -1.0f, 1.0f) : 0.0f;
        const float length = std::sqrt(x * x + y * y);
        if (length > 1.0f) { x /= length; y /= length; }
    }
}

CafeRuntime::CafeRuntime(ExecutionImage& image)
    : image_(image), proc_ui_(image), gx2_(image) {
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
        device_upsample_stages_.clear();
        aux_callbacks_.clear();
        return HleAction::return_to_lr;
    };
    register_handler("snd_core", "AXInit", init_audio);
    register_handler("snd_core", "AXInitProfile", init_audio);
    register_handler(
        "sndcore2", "AXInitWithParams",
        [init_audio](CPUContext& cpu, GuestMemory& memory) {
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
                cpu.gpr[3] = 0;
            }
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXQuit",
        [this](CPUContext&, GuestMemory&) {
            ax_voices_.fill({});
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
            const uint32_t offsets = cpu.gpr[4];
            memory.validate_range(offsets, 0x14, cpu.pc, MemoryAccess::read);
            voice.format = memory.read16(offsets, cpu.pc);
            voice.looping = memory.read16(offsets + 2, cpu.pc) != 0;
            voice.loop_offset = memory.read32(offsets + 4, cpu.pc);
            voice.end_offset = memory.read32(offsets + 8, cpu.pc);
            voice.current_offset = memory.read32(offsets + 0xC, cpu.pc);
            voice.data = memory.read32(offsets + 0x10, cpu.pc);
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
            memory.write32(offsets + 4, voice.loop_offset, cpu.pc);
            memory.write32(offsets + 8, voice.end_offset, cpu.pc);
            memory.write32(offsets + 0xC, voice.current_offset, cpu.pc);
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
            cpu.gpr[3] = ax_voice(cpu.gpr[3]).current_offset;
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
            voice.end_offset = cpu.gpr[4];
            voice.data = cpu.gpr[5];
            memory.write32(cpu.gpr[3] + 0x3C, voice.end_offset, cpu.pc);
            memory.write32(cpu.gpr[3] + 0x44, voice.data, cpu.pc);
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceEndOffset",
        [this](CPUContext& cpu, GuestMemory& memory) {
            ax_voice(cpu.gpr[3]).end_offset = cpu.gpr[4];
            memory.write32(cpu.gpr[3] + 0x3C, cpu.gpr[4], cpu.pc);
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceLoopOffsetEx",
        [this](CPUContext& cpu, GuestMemory& memory) {
            auto& voice = ax_voice(cpu.gpr[3]);
            voice.loop_offset = cpu.gpr[4];
            voice.data = cpu.gpr[5];
            memory.write32(cpu.gpr[3] + 0x38, voice.loop_offset, cpu.pc);
            memory.write32(cpu.gpr[3] + 0x44, voice.data, cpu.pc);
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceLoopOffset",
        [this](CPUContext& cpu, GuestMemory& memory) {
            ax_voice(cpu.gpr[3]).loop_offset = cpu.gpr[4];
            memory.write32(cpu.gpr[3] + 0x38, cpu.gpr[4], cpu.pc);
            return HleAction::return_to_lr;
        });
    register_handler(
        "snd_core", "AXSetVoiceSamplesAddr",
        [this](CPUContext& cpu, GuestMemory& memory) {
            ax_voice(cpu.gpr[3]).data = cpu.gpr[4];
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
                                 voice.volume, voice.mix[0], voice.mix[1]);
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
            const bool apply_mix =
                cpu.gpr[4] == 0 && cpu.gpr[5] == 0 && cpu.gpr[6] != 0;
            if (apply_mix) {
                voice.mix[0] = memory.read16(cpu.gpr[6], cpu.pc);
                voice.mix[1] = memory.read16(cpu.gpr[6] + 0x10, cpu.pc);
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
                                 apply_mix ? 1u : 0u, voice.mix[0], voice.mix[1]);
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
        "sndcore2", "AXRegisterAuxCallback",
        [this](CPUContext& cpu, GuestMemory&) {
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
        "sndcore2", "AXGetAuxCallback",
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
        "AXRegisterAuxCallback", "AXSetAuxReturnVolume",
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
                        // Keep benchmark inputs independent of window focus and
                        // keys pressed in other applications.
                        const bool script_only =
                            NWII_CACHED_GETENV("NWIIU_PAD_SCRIPT_ONLY") != nullptr;
                        const uint32_t host_buttons =
                            script_only ? 0u : vpad_buttons_;
                        const uint32_t held = host_buttons | scripted;
                        memory.write32(cpu.gpr[4], held, cpu.pc);
                        {
                            // VPADStatus lStick +0x0C/+0x10, rStick +0x14/+0x18 (floats)
                            float lx = script_only ? 0.f : vpad_sticks_[0];
                            float ly = script_only ? 0.f : vpad_sticks_[1];
                            float rx = script_only ? 0.f : vpad_sticks_[2];
                            float ry = script_only ? 0.f : vpad_sticks_[3];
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
                        // touch validity 3 (INVALID_XY), identity dir matrix
                        memory.write16(cpu.gpr[4] + 0x58, 3, cpu.pc);
                        memory.write16(cpu.gpr[4] + 0x60, 3, cpu.pc);
                        memory.write16(cpu.gpr[4] + 0x68, 3, cpu.pc);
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
                             cpu.lr, channel, vpad_buttons_,
                             vpad_connected_, samples, error);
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
    // STOP list: lzma920 is a game-supplied library with no Cemu or WWHD
    // stub; these need a real LZMA decoder (or loading the RPL).
    for (const char* symbol :
         {"Lzma2Dec_AllocateProbs", "Lzma2Dec_DecodeToDic", "Lzma2Dec_Init",
          "LzmaDec_AllocateProbs", "LzmaDec_DecodeToDic", "LzmaDec_FreeProbs",
          "LzmaDec_Init"}) {
        register_handler(
            "lzma920", symbol,
            [name = std::string(symbol)](CPUContext& cpu,
                                         GuestMemory&) -> HleAction {
                throw GuestFault("STOP unsupported HLE lzma920::" + name +
                                     " (needs an LZMA decoder)",
                                 cpu.lr, 4, cpu.pc, MemoryAccess::read);
            });
    }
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
    register_handler("coreinit", "OSDynLoad_Release",
                     [](CPUContext&, GuestMemory&) {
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

int16_t CafeRuntime::decode_audio_sample(AxVoice& voice) {
    if (voice.data == 0) {
        return 0;
    }
    if (voice.format == 0x0A) {
        return static_cast<int16_t>(
            image_.memory.read16(voice.data + voice.current_offset * 2, 0));
    }
    if (voice.format == 0x19) {
        return static_cast<int16_t>(
            image_.memory.read8(voice.data + voice.current_offset, 0) << 8);
    }
    if (voice.format != 0) {
        return 0;
    }
    if ((voice.current_offset & 0xF) < 2) {
        voice.pred_scale =
            image_.memory.read8(voice.data + voice.current_offset / 2, 0);
        voice.current_offset += 2;
    }
    const uint8_t packed =
        image_.memory.read8(voice.data + voice.current_offset / 2, 0);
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
    voice.previous[1] = voice.previous[0];
    voice.previous[0] = sample;
    if (voice.current_offset == voice.end_offset) {
        ++voice.loop_count;
        if (!voice.looping) {
            voice.playing = false;
            return false;
        }
        voice.current_offset = voice.loop_offset;
        voice.pred_scale = voice.loop_pred_scale;
        if (!voice.streaming) {
            voice.previous = voice.loop_previous;
        }
        return true;
    }
    ++voice.current_offset;
    if (voice.format == 0 && (voice.current_offset & 0xF) < 2) {
        voice.pred_scale =
            image_.memory.read8(voice.data + voice.current_offset / 2, 0);
        voice.current_offset += 2;
    }
    return true;
}

void CafeRuntime::mix_audio_frame() {
    std::array<int64_t, kAudioFrameSamples> mixed{};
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
        ++active_voices;
        ++playing_voices;
        voices_with_data += voice.data != 0;
        voices_with_volume += voice.volume != 0;
        voices_with_route += voice.mix[0] != 0 || voice.mix[1] != 0;
        for (uint32_t sample_index = 0;
             sample_index < kAxSamples && voice.playing; ++sample_index) {
            const int64_t sample =
                static_cast<int64_t>(decode_audio_sample(voice)) *
                voice.volume / 0x8000;
            mixed[sample_index * 2] += sample * voice.mix[0] / 0x8000;
            mixed[sample_index * 2 + 1] += sample * voice.mix[1] / 0x8000;
            voice.volume = static_cast<uint16_t>(std::clamp<int32_t>(
                static_cast<int32_t>(voice.volume) + voice.volume_delta, 0,
                UINT16_MAX));
            voice.fraction += voice.ratio;
            while (voice.fraction >= 0x10000 && voice.playing) {
                voice.fraction -= 0x10000;
                advance_audio_voice(voice);
            }
        }
        const uint32_t address = kAxVoiceBase + index * kAxVoiceSize;
        image_.memory.write32(address + 4, voice.playing, 0);
        image_.memory.write32(address + 0x40, voice.current_offset, 0);
    }
    for (uint32_t slot = 0; slot < kAxChannels[0] * kAxDevices[0]; ++slot) {
        const uint32_t samples =
            kAxFinalMixData[0] + kAxSamplesOffset + slot * kAxSampleStride;
        for (uint32_t index = 0; index < kAxSamples; ++index) {
            int32_t sample = 0;
            if (slot < 2) {
                const int64_t raw = mixed[index * 2 + slot];
                if (trace_audio) {
                    static uint32_t frames = 0;
                    static uint32_t active_voice_total = 0;
                    static uint64_t clipped_sample_total = 0;
                    static uint64_t peak_total = 0;
                    const uint64_t magnitude = static_cast<uint64_t>(
                        raw < 0 ? -raw : raw);
                    peak_total = std::max(peak_total, magnitude);
                    clipped_sample_total += raw < INT16_MIN || raw > INT16_MAX;
                    if (index == 0 && slot == 0) {
                        active_voice_total += active_voices;
                    }
                    if (index == kAxSamples - 1 && slot == 1 &&
                        ++frames == 100) {
                        std::fprintf(
                            stderr,
                            "AUDIO-MIX frames=%u active-voices-avg=%u "
                            "clipped-samples=%llu peak=%llu\n",
                            frames, active_voice_total / frames,
                            static_cast<unsigned long long>(clipped_sample_total),
                            static_cast<unsigned long long>(peak_total));
                        frames = active_voice_total = 0;
                        clipped_sample_total = peak_total = 0;
                    }
                }
                sample = static_cast<int32_t>(std::clamp<int64_t>(
                    raw, INT16_MIN, INT16_MAX));
            }
            image_.memory.write32(samples + index * 4,
                                  static_cast<uint32_t>(sample), 0);
        }
    }
    if (NWII_CACHED_GETENV("NWIIU_AUDIO_TRACE") != nullptr) {
        static std::atomic<uint64_t> mixed_frames{};
        const uint64_t sequence =
            mixed_frames.fetch_add(1, std::memory_order_relaxed) + 1;
        if (sequence <= 128 || sequence % 120 == 0) {
            uint32_t nonzero_samples = 0;
            int64_t peak = 0;
            for (const int64_t sample : mixed) {
                nonzero_samples += sample != 0;
                peak = std::max(peak, std::abs(sample));
            }
            std::fprintf(stderr,
                         "AUDIO_MIX seq=%llu playing=%u data=%u volume=%u "
                         "route=%u nonzero=%u peak=%lld\n",
                         static_cast<unsigned long long>(sequence),
                         playing_voices, voices_with_data, voices_with_volume,
                         voices_with_route, nonzero_samples,
                         static_cast<long long>(peak));
        }
    }
}

void CafeRuntime::prepare_audio_frame(uint32_t data) {
    if (data == kAxFinalMixData[0]) {
        mix_audio_frame();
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
        for (uint32_t index = 0; index < kAxSamples; ++index) {
            for (uint32_t channel = 0; channel < 2; ++channel) {
                const uint32_t address =
                    data + kAxSamplesOffset +
                    channel * kAxSampleStride + index * 4;
                const auto sample =
                    static_cast<int16_t>(image_.memory.read32(address, 0));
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
        for (uint32_t index = 0; index < kAxSamples; ++index) {
            image_.memory.write32(samples + index * 4, 0, 0);
        }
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
    audio_sample_phase_ += 800 * interval;
    while (audio_sample_phase_ >= kAxSamples) {
        audio_sample_phase_ -= kAxSamples;
        machine_->queue_callback(frame_callback_, 0, true);
        for (const uint32_t callback : app_frame_callbacks_) {
            machine_->queue_callback(callback, 0, true);
        }
        for (size_t device = 0; device < final_mix_callbacks_.size();
             ++device) {
            machine_->queue_callback(final_mix_callbacks_[device],
                                     kAxFinalMixData[device], true);
        }
    }
}

void CafeRuntime::register_handler(std::string module, std::string symbol,
                                   HleHandler handler) {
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
        symbol == "GX2CopySurface" || symbol == "GX2Flush" ||
        symbol == "GX2DrawDone" || symbol == "GX2WaitForVsync" ||
        symbol == "GX2SwapScanBuffers" || symbol == "GX2SetTVBuffer" ||
        symbol == "GX2SetDRCBuffer" || symbol == "GX2SetTVEnable" ||
        symbol == "GX2SetDRCEnable" || symbol == "GX2SetTVScale" ||
        symbol == "GX2SetDRCScale" || symbol == "GX2SetSwapInterval" ||
        symbol == "GX2SetDRCGamma" || symbol == "GX2Shutdown";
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
        handler = [this, command, handler = std::move(handler)](
                      CPUContext& cpu, GuestMemory& memory) {
            const CPUContext recorded = cpu;
            if (gx2_.record_display_list_command(command, recorded)) {
                return HleAction::return_to_lr;
            }
            return handler(cpu, memory);
        };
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
    }

    std::cout << "Total missing HLE imports: " << missing_count << '\n';
}
} // namespace nwii::runtime

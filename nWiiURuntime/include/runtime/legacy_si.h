#pragma once

// tphd-render NWIIU_SI_MODEL=1 (default off; on in NWIIU_PROFILE=tphd): the
// legacy GameCube serial interface (SI, physical 0x0D006400) behind coreinit
// __OSReadRegister32Ex / __OSWriteRegister32Ex interface 6, register = word
// index. Games that link the SDK's GameCube PAD library poll it (Twilight
// Princess HD; Color Splash links it too). Without a model every read returned
// 0, so SISR never reported "no response" and all four GameCube ports looked
// connected with no buttons pressed (Twilight Princess HD then counts port 3
// as its debug pad and draws the JUTProcBar CPU/GPU meter over the picture).
// Cemu HW_SI semantics: every channel enabled in SIPOLL latches NOREP when SISR
// is read (no controller ever answers); a SISR write with NOREPn set clears
// that latch; SICOMCSR reads 0 (TSTART never stays set, transfers complete at
// once); SIxCOUTBUF keep what was written; input buffers read 0.

#include <array>
#include <atomic>
#include <cstdint>

namespace nwii::runtime::legacy_si {

inline constexpr uint32_t kInterfaceSi = 6;
// register = byte offset / 4
inline constexpr uint32_t kRegPoll = 12;     // 0x30 SIPOLL
inline constexpr uint32_t kRegComCsr = 13;   // 0x34 SICOMCSR
inline constexpr uint32_t kRegStatus = 14;   // 0x38 SISR

// SIPOLL EN field: bits 4..7, channel 0 = bit 7 (MSB first, as Cemu notes).
constexpr bool poll_enabled(uint32_t sipoll, uint32_t channel) {
    return channel < 4 && ((sipoll >> (7 - channel)) & 1u) != 0;
}
// SISR NOREPn: channel 0 bit 27, 1 bit 19, 2 bit 11, 3 bit 3.
constexpr uint32_t norep_bit(uint32_t channel) {
    return channel < 4 ? 1u << (27 - 8 * channel) : 0u;
}
// SIxCOUTBUF: word 0 / 3 / 6 / 9 (0x00, 0x0C, 0x18, 0x24); -1 = not an output buffer.
constexpr int out_buffer_channel(uint32_t reg) {
    return reg < 12 && reg % 3 == 0 ? static_cast<int>(reg / 3) : -1;
}

inline bool si_model_enabled(const char* value) {
    return value != nullptr && value[0] != '\0' && value[0] != '0';
}

class SiModel {
public:
    uint32_t read(uint32_t reg) {
        if (reg == kRegStatus) {
            const uint32_t poll = poll_.load(std::memory_order_relaxed);
            uint32_t latched = norep_.load(std::memory_order_relaxed);
            for (uint32_t c = 0; c < 4; ++c) {
                if (poll_enabled(poll, c)) {
                    latched |= 1u << c;
                }
            }
            norep_.store(latched, std::memory_order_relaxed);
            uint32_t sisr = 0;
            for (uint32_t c = 0; c < 4; ++c) {
                if ((latched >> c) & 1u) {
                    sisr |= norep_bit(c);
                }
            }
            return sisr;
        }
        if (reg == kRegPoll) {
            return poll_.load(std::memory_order_relaxed);
        }
        if (const int c = out_buffer_channel(reg); c >= 0) {
            return out_[static_cast<size_t>(c)].load(std::memory_order_relaxed);
        }
        return 0;  // SICOMCSR, input buffers, SIEXILK
    }

    void write(uint32_t reg, uint32_t value) {
        if (reg == kRegPoll) {
            poll_.store(value, std::memory_order_relaxed);
        } else if (reg == kRegStatus) {
            uint32_t latched = norep_.load(std::memory_order_relaxed);
            for (uint32_t c = 0; c < 4; ++c) {
                if ((value & norep_bit(c)) != 0) {
                    latched &= ~(1u << c);
                }
            }
            norep_.store(latched, std::memory_order_relaxed);
        } else if (const int c = out_buffer_channel(reg); c >= 0) {
            out_[static_cast<size_t>(c)].store(value, std::memory_order_relaxed);
        }
        // SICOMCSR: TCINT clear / TSTART are no-ops (nothing is ever pending)
    }

private:
    std::atomic<uint32_t> poll_{0};
    std::atomic<uint32_t> norep_{0};  // bit c = channel c "no response" latch
    std::array<std::atomic<uint32_t>, 4> out_{};
};

}  // namespace nwii::runtime::legacy_si

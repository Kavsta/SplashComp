#pragma once

// Pure PM4 display-list decode + GX2 shader-object word synthesis.
//
// The Color Splash runtime binds shaders from raw PM4 display lists
// (SET_CONTEXT_REG packets patched with the program address). This module is
// the memory-free core of that path: it works on host-endian words only and is
// shared by the guest runtime (gx2_runtime.cpp wraps it) and the offline shader
// scanner, so both derive byte-identical GX2VertexShader / PixelShader /
// FetchShader words and therefore identical shader cache keys.

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <vector>

namespace nwii::runtime::pm4 {

struct UniformBlockPacket {
    bool pixel{};
    uint32_t index{}, address{}, size{};
    bool operator==(const UniformBlockPacket&) const = default;
};

struct DecodedList {
    std::map<uint32_t, uint32_t> ctx;  // context register offset (reg - 0xA000) -> value
    std::vector<UniformBlockPacket> uniform_blocks;
    bool bad = false;  // truncated / non type-3 packet ended the decode early

    uint32_t reg(uint32_t r) const {
        const auto f = ctx.find(r);
        return f == ctx.end() ? 0 : f->second;
    }
    bool has(uint32_t r) const { return ctx.count(r) != 0; }
    // number of consecutive registers set from `first` (at most `limit`)
    uint32_t run(uint32_t first, uint32_t limit) const {
        uint32_t n = 0;
        while (n < limit && ctx.count(first + n)) {
            ++n;
        }
        return n;
    }
};

// Decodes SET_CONTEXT_REG (0x69) and the uniform-block IT_SET_RESOURCE (0x6D)
// packets; type-0 and type-2 packets are skipped. Registers decoded before a
// bad packet are kept (the runtime has always used them).
DecodedList decode_list(std::span<const uint32_t> words);

// Big-endian file bytes -> host words (a trailing partial word is dropped).
std::vector<uint32_t> words_from_be_bytes(std::span<const uint8_t> bytes);

struct BlendRegs {
    uint32_t color_control{};  // reg 0x1E0
    uint32_t blend_control{};  // reg 0x202
    uint32_t target_mask{};    // reg 0x08E
    uint32_t valid{};          // bit0/1/2 = respective register present
};
BlendRegs blend_regs(const DecodedList& list);

// A synthesised GX2 shader object. `size_word` holds the program size in
// bytes, `ptr_word` the (unpatched) program address; neither is a key input.
struct ShaderObject {
    std::vector<uint32_t> words;
    uint32_t size_word{};
    uint32_t ptr_word{};
    uint32_t program_address() const { return words[ptr_word]; }
    uint32_t program_size() const { return words[size_word]; }
};

inline constexpr uint32_t kVsRegWords = 52;  // GX2VertexShader regs hashed by the cache
inline constexpr uint32_t kPsRegWords = 41;  // GX2PixelShader regs hashed by the cache
inline constexpr uint32_t kMaxProgramBytes = 0x10000;

std::optional<ShaderObject> synth_vertex(const DecodedList& list);   // needs reg 0x216
std::optional<ShaderObject> synth_pixel(const DecodedList& list);    // needs reg 0x210
std::optional<ShaderObject> synth_fetch(const DecodedList& list);    // needs reg 0x225

// Translator-input views of a synthesised object (the leading regs words).
std::span<const uint32_t> vs_regs(const ShaderObject& o);
std::span<const uint32_t> ps_regs(const ShaderObject& o);

}  // namespace nwii::runtime::pm4

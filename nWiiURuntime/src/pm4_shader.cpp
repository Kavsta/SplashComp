#include "runtime/pm4_shader.h"

#include <algorithm>

namespace nwii::runtime::pm4 {

DecodedList decode_list(std::span<const uint32_t> words) {
    DecodedList out;
    constexpr uint32_t kPsBlocks = 0x250, kVsBlocks = 0x7E0;
    size_t pos = 0;  // in words
    const size_t total = words.size();
    while (pos + 1 <= total) {
        const uint32_t w = words[pos];
        const uint32_t type = w >> 30;
        if (type == 2) {  // type-2 filler
            pos += 1;
            continue;
        }
        const uint32_t cnt = ((w >> 16) & 0x3FFF) + 1;
        if (type == 0) {
            pos += 1 + static_cast<size_t>(cnt);
            continue;
        }
        if (type != 3 || pos + 1 + static_cast<size_t>(cnt) > total) {
            out.bad = true;
            break;
        }
        const uint32_t op = (w >> 8) & 0xFF;
        if (op == 0x69 && cnt >= 2) {  // IT_SET_CONTEXT_REG
            const uint32_t reg = words[pos + 1];
            for (uint32_t i = 1; i < cnt; ++i) {
                out.ctx[reg + i - 1] = words[pos + 1 + i];
            }
        } else if (op == 0x6D && cnt >= 8) {  // IT_SET_RESOURCE
            const uint32_t first = words[pos + 1];
            for (uint32_t group = 0; (group + 1) * 7 + 1 <= cnt; ++group) {
                const uint32_t reg = first + group * 7;
                const bool ps = reg >= kPsBlocks && reg < kPsBlocks + 7 * 16;
                const bool vs = reg >= kVsBlocks && reg < kVsBlocks + 7 * 16;
                if (!ps && !vs) {
                    continue;
                }
                const uint32_t base = ps ? kPsBlocks : kVsBlocks;
                if ((reg - base) % 7 != 0) {
                    continue;
                }
                const size_t at = pos + 2 + static_cast<size_t>(group) * 7;
                out.uniform_blocks.push_back(
                    {ps, (reg - base) / 7, words[at], words[at + 1] + 1});
            }
        }
        pos += 1 + static_cast<size_t>(cnt);
    }
    return out;
}

std::vector<uint32_t> words_from_be_bytes(std::span<const uint8_t> bytes) {
    std::vector<uint32_t> words(bytes.size() / 4);
    for (size_t i = 0; i < words.size(); ++i) {
        words[i] = (static_cast<uint32_t>(bytes[i * 4]) << 24) |
                   (static_cast<uint32_t>(bytes[i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(bytes[i * 4 + 2]) << 8) |
                   static_cast<uint32_t>(bytes[i * 4 + 3]);
    }
    return words;
}

BlendRegs blend_regs(const DecodedList& list) {
    BlendRegs b;
    if (list.has(0x1E0)) {
        b.valid |= 1u;
        b.color_control = list.reg(0x1E0);
    }
    if (list.has(0x202)) {
        b.valid |= 2u;
        b.blend_control = list.reg(0x202);
    }
    if (list.has(0x08E)) {
        b.valid |= 4u;
        b.target_mask = list.reg(0x08E);
    }
    return b;
}

std::optional<ShaderObject> synth_vertex(const DecodedList& l) {
    if (!l.has(0x216)) {
        return std::nullopt;
    }
    ShaderObject o;
    o.words.assign(0x134 / 4, 0);
    auto& w = o.words;
    w[0] = l.reg(0x216 + 4);
    w[1] = l.reg(0x2A1);
    w[2] = l.reg(0x1B1);
    const uint32_t n_out = l.run(0x185, 10);
    w[3] = n_out;
    for (uint32_t i = 0; i < n_out; ++i) {
        w[4 + i] = l.reg(0x185 + i);
    }
    w[0x38 / 4] = l.reg(0x207);
    const uint32_t n_sem = l.run(0xE0, 32);
    w[0x40 / 4] = n_sem;
    for (uint32_t i = 0; i < n_sem; ++i) {
        w[0x44 / 4 + i] = l.reg(0xE0 + i);
    }
    o.size_word = 0xD0 / 4;
    o.ptr_word = 0xD4 / 4;
    w[o.size_word] = l.reg(0x217) << 3;
    w[o.ptr_word] = l.reg(0x216) << 8;
    return o;
}

std::optional<ShaderObject> synth_pixel(const DecodedList& l) {
    if (!l.has(0x210)) {
        return std::nullopt;
    }
    ShaderObject o;
    o.words.assign(0xE8 / 4, 0);
    auto& w = o.words;
    w[0] = l.reg(0x210 + 4);
    w[2] = l.reg(0x1B3);
    w[3] = l.reg(0x1B4);
    const uint32_t n_in = l.run(0x191, 32);
    w[4] = n_in;
    for (uint32_t i = 0; i < n_in; ++i) {
        w[5 + i] = l.reg(0x191 + i);
    }
    w[37] = l.reg(0x8F);
    w[38] = l.reg(0x1E8);
    w[39] = l.reg(0x203);
    w[40] = l.reg(0x1B6);
    o.size_word = 0xA4 / 4;
    o.ptr_word = 0xA8 / 4;
    w[o.size_word] = l.reg(0x211) << 3;
    w[o.ptr_word] = l.reg(0x210) << 8;
    return o;
}

std::optional<ShaderObject> synth_fetch(const DecodedList& l) {
    if (!l.has(0x225)) {
        return std::nullopt;
    }
    ShaderObject o;
    o.words.assign(0x20 / 4, 0);
    auto& w = o.words;
    w[1] = l.reg(0x225 + 4);
    o.size_word = 2;
    o.ptr_word = 3;
    w[o.size_word] = l.reg(0x226) << 3;
    w[o.ptr_word] = l.reg(0x225) << 8;
    return o;
}

std::span<const uint32_t> vs_regs(const ShaderObject& o) {
    return std::span<const uint32_t>(o.words).first(
        std::min<size_t>(kVsRegWords, o.words.size()));
}

std::span<const uint32_t> ps_regs(const ShaderObject& o) {
    return std::span<const uint32_t>(o.words).first(
        std::min<size_t>(kPsRegWords, o.words.size()));
}

}  // namespace nwii::runtime::pm4

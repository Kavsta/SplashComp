#pragma once
// Synthetic RPX (big-endian ELF with RPL sections) builder for tests: only what the shader
// scanner reads (section headers, optionally zlib-compressed PROGBITS sections).
#include <zlib.h>

#include <cstdint>
#include <vector>

namespace rpx_fx {

struct Section {
    uint32_t type = 1;        // SHT_PROGBITS
    uint32_t flags = 3;       // write | alloc
    uint32_t address = 0;
    std::vector<uint8_t> data;
    bool compress = false;    // SHF_RPL_ZLIB: 4-byte inflated size + zlib stream
};

inline void put32(std::vector<uint8_t>& o, uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) o.push_back(static_cast<uint8_t>(v >> s));
}
inline void set32(std::vector<uint8_t>& o, size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) o[at + i] = static_cast<uint8_t>(v >> (24 - 8 * i));
}

inline std::vector<uint8_t> build(const std::vector<Section>& sections) {
    std::vector<uint8_t> o(0x40, 0);
    o[0] = 0x7f; o[1] = 'E'; o[2] = 'L'; o[3] = 'F'; o[4] = 1; o[5] = 2; o[6] = 1;
    struct Placed { uint32_t off, size, flags; };
    std::vector<Placed> placed;
    for (const auto& s : sections) {
        std::vector<uint8_t> body = s.data;
        uint32_t flags = s.flags;
        if (s.compress) {
            uLongf n = compressBound(static_cast<uLong>(s.data.size()));
            std::vector<uint8_t> z(n);
            compress(z.data(), &n, s.data.data(), static_cast<uLong>(s.data.size()));
            z.resize(n);
            body.clear();
            put32(body, static_cast<uint32_t>(s.data.size()));
            body.insert(body.end(), z.begin(), z.end());
            flags |= 0x08000000;
        }
        while (o.size() % 0x40 != 0) o.push_back(0);
        placed.push_back({static_cast<uint32_t>(o.size()), static_cast<uint32_t>(body.size()), flags});
        o.insert(o.end(), body.begin(), body.end());
    }
    while (o.size() % 0x40 != 0) o.push_back(0);
    const uint32_t shoff = static_cast<uint32_t>(o.size());
    for (size_t i = 0; i < sections.size(); ++i) {
        put32(o, 0); put32(o, sections[i].type); put32(o, placed[i].flags); put32(o, sections[i].address);
        put32(o, placed[i].off); put32(o, placed[i].size); put32(o, 0); put32(o, 0); put32(o, 4); put32(o, 0);
    }
    set32(o, 0x20, shoff);
    o[0x2e] = 0; o[0x2f] = 40;
    o[0x30] = static_cast<uint8_t>(sections.size() >> 8); o[0x31] = static_cast<uint8_t>(sections.size());
    return o;
}

// Vertex struct registers (52 words) with GX2's unused-slot fill: `n_out` used out ids (word 4..), `n_sem` semantics.
inline std::vector<uint32_t> vs_regs(uint32_t n_out, uint32_t n_sem, uint32_t w0 = 2) {
    std::vector<uint32_t> w(52, 0);
    w[0] = w0;
    w[3] = n_out;
    for (uint32_t i = 0; i < 10; ++i) w[4 + i] = i < n_out ? 0xFFFFFF00u + i : 0xFFFFFFFFu;
    w[16] = n_sem;
    for (uint32_t i = 0; i < 32; ++i) w[17 + i] = i < n_sem ? i : 0xFFu;
    return w;
}

// A static GX2 shader struct (`words` registers, size, pointer) followed by nothing else.
inline std::vector<uint8_t> struct_bytes(const std::vector<uint32_t>& regs, uint32_t size_word,
                                         uint32_t psize, uint32_t program_ptr, uint32_t total_words) {
    std::vector<uint32_t> w(total_words, 0);
    for (size_t i = 0; i < regs.size(); ++i) w[i] = regs[i];
    w[size_word] = psize;
    w[size_word + 1] = program_ptr;
    std::vector<uint8_t> o;
    for (const auto v : w) put32(o, v);
    return o;
}

}  // namespace rpx_fx

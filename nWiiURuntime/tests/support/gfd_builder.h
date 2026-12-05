#pragma once
// Synthetic Gfx2 (GFD) container builder for tests: header + BLK{ blocks, big-endian.
#include <cstdint>
#include <vector>

namespace gfd_fx {

inline void be32(std::vector<uint8_t>& o, uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) o.push_back(static_cast<uint8_t>(v >> s));
}
inline void block(std::vector<uint8_t>& o, uint32_t type, const std::vector<uint8_t>& data, uint32_t index = 0) {
    for (char c : {'B', 'L', 'K', '{'}) o.push_back(static_cast<uint8_t>(c));
    be32(o, 0x20); be32(o, 1); be32(o, 0); be32(o, type); be32(o, static_cast<uint32_t>(data.size()));
    be32(o, 0); be32(o, index);
    o.insert(o.end(), data.begin(), data.end());
}
// struct header: `regs` words then size, ptr (word indexes size_word / ptr_word), padded to `total` words
inline std::vector<uint8_t> header(const std::vector<uint32_t>& regs, uint32_t size_word, uint32_t psize,
                                   uint32_t total) {
    std::vector<uint32_t> w(total, 0);
    for (size_t i = 0; i < regs.size() && i < w.size(); ++i) w[i] = regs[i];
    w[size_word] = psize;
    w[size_word + 1] = 0x30001000;  // the pointer: must not matter
    std::vector<uint8_t> o;
    for (auto v : w) be32(o, v);
    return o;
}
inline std::vector<uint8_t> container(const std::vector<std::vector<uint8_t>>& vs_programs,
                                      const std::vector<std::vector<uint32_t>>& vs_regs,
                                      const std::vector<std::vector<uint8_t>>& ps_programs,
                                      const std::vector<std::vector<uint32_t>>& ps_regs) {
    std::vector<uint8_t> o{'G', 'f', 'x', '2'};
    be32(o, 0x20); be32(o, 7); be32(o, 1); be32(o, 2); be32(o, 0); be32(o, 0); be32(o, 0);
    for (size_t i = 0; i < vs_programs.size(); ++i) {
        block(o, 3, header(vs_regs[i], 52, static_cast<uint32_t>(vs_programs[i].size()), 60), static_cast<uint32_t>(i));
        block(o, 5, vs_programs[i], static_cast<uint32_t>(i));
    }
    for (size_t i = 0; i < ps_programs.size(); ++i) {
        block(o, 6, header(ps_regs[i], 41, static_cast<uint32_t>(ps_programs[i].size()), 50), static_cast<uint32_t>(i));
        block(o, 7, ps_programs[i], static_cast<uint32_t>(i));
    }
    block(o, 1, {});
    return o;
}

}  // namespace gfd_fx

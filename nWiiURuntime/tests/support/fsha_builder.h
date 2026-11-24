#pragma once

// Synthetic NW4F FSHA archive builder for tests (no game data): writes the
// exact container layout documented in runtime/nw4f_bfsha.h.

#include "runtime/lz.h"

#include <cstdint>
#include <string>
#include <vector>

namespace fsha {

using Words = std::vector<uint32_t>;

inline uint32_t type3(uint32_t op, uint32_t data_words) {
    return (3u << 30) | ((data_words - 1) << 16) | (op << 8);
}

inline void set_regs(Words& dl, uint32_t reg, const Words& values) {
    dl.push_back(type3(0x69, 1 + static_cast<uint32_t>(values.size())));
    dl.push_back(reg);
    dl.insert(dl.end(), values.begin(), values.end());
}

// Vertex stage display list: program size in 8-byte units, semantic table.
inline Words vs_dl(uint32_t size_units, const Words& semantics = {0x100}) {
    Words dl;
    set_regs(dl, 0x216, {0, size_units, 0x100000, 0x100000, 0x104});
    set_regs(dl, 0x2A1, {0});
    set_regs(dl, 0x1B1, {2});
    set_regs(dl, 0x185, {0xFFFF0001});
    set_regs(dl, 0x207, {0});
    set_regs(dl, 0xE0, semantics);
    return dl;
}

inline Words ps_dl(uint32_t size_units, uint32_t export_word = 0x14000002) {
    Words dl;
    set_regs(dl, 0x210, {0, size_units, 0x100000, 0x100000, 2});
    set_regs(dl, 0x1B3, {export_word});
    set_regs(dl, 0x1B4, {0});
    set_regs(dl, 0x191, {0x100, 0x101});
    set_regs(dl, 0x08F, {0xF});
    set_regs(dl, 0x1E8, {1});
    set_regs(dl, 0x203, {0x10});
    set_regs(dl, 0x1B6, {0});
    return dl;
}

struct StageSpec {
    uint8_t tag = 2;  // 2 vertex, 5 pixel
    Words dl;
    std::vector<uint8_t> program;
    uint8_t second_byte = 1;
};

struct ProgramSpec {
    int vs = 0;
    int ps = -1;
};

struct Spec {
    std::string name = "synthetic";
    std::string source = "Q:/proj/synthetic.fsdb";
    std::vector<StageSpec> stages;
    std::vector<ProgramSpec> programs;
    uint8_t version[4] = {3, 5, 0, 4};
    uint16_t bom = 0xFEFF;
    bool fix_size = true;
};

inline void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
    b[at] = static_cast<uint8_t>(v >> 24);
    b[at + 1] = static_cast<uint8_t>(v >> 16);
    b[at + 2] = static_cast<uint8_t>(v >> 8);
    b[at + 3] = static_cast<uint8_t>(v);
}

inline void align(std::vector<uint8_t>& b, size_t a) {
    while (b.size() % a) b.push_back(0);
}

inline size_t add_string(std::vector<uint8_t>& b, const std::string& s) {
    const size_t at = b.size() + 4;
    b.resize(b.size() + 4);
    put32(b, at - 4, static_cast<uint32_t>(s.size()));
    b.insert(b.end(), s.begin(), s.end());
    b.push_back(0);
    align(b, 4);
    return at;
}

inline std::vector<uint8_t> build(const Spec& spec) {
    std::vector<uint8_t> b(0x28, 0);
    b[0] = 'F';
    b[1] = 'S';
    b[2] = 'H';
    b[3] = 'A';
    for (int i = 0; i < 4; ++i) b[4 + i] = spec.version[i];
    b[8] = static_cast<uint8_t>(spec.bom >> 8);
    b[9] = static_cast<uint8_t>(spec.bom);
    const size_t name_at = add_string(b, spec.name);
    put32(b, 0x14, static_cast<uint32_t>(static_cast<int64_t>(name_at) - 0x14));
    const size_t src_at = add_string(b, spec.source);
    put32(b, 0x20, static_cast<uint32_t>(static_cast<int64_t>(src_at) - 0x20));
    align(b, 16);
    // program table first (like the real archives, ahead of the records)
    std::vector<size_t> program_at;
    for (size_t i = 0; i < spec.programs.size(); ++i) {
        program_at.push_back(b.size());
        b.resize(b.size() + 0x4C, 0);
    }
    std::vector<size_t> record_at;
    for (size_t i = 0; i < spec.stages.size(); ++i) {
        record_at.push_back(b.size());
        b.resize(b.size() + 0x18, 0);
    }
    for (size_t i = 0; i < spec.stages.size(); ++i) {
        const auto& s = spec.stages[i];
        align(b, 0x40);
        const size_t dl_at = b.size();
        for (const uint32_t w : s.dl) {
            b.resize(b.size() + 4);
            put32(b, b.size() - 4, w);
        }
        b.resize(b.size() + 0x20, 0);  // zero padding after the list
        align(b, 0x100);
        const size_t prog_at = b.size();
        b.insert(b.end(), s.program.begin(), s.program.end());
        const size_t r = record_at[i];
        b[r] = s.tag;
        b[r + 1] = s.second_byte;
        put32(b, r + 8, static_cast<uint32_t>(s.program.size()));
        put32(b, r + 0x10, static_cast<uint32_t>(static_cast<int64_t>(prog_at) - static_cast<int64_t>(r + 0x10)));
        put32(b, r + 0x14, static_cast<uint32_t>(static_cast<int64_t>(dl_at) - static_cast<int64_t>(r + 0x14)));
    }
    for (size_t i = 0; i < spec.programs.size(); ++i) {
        const size_t q = program_at[i];
        const auto& p = spec.programs[i];
        put32(b, q, static_cast<uint32_t>(static_cast<int64_t>(record_at[p.vs]) - static_cast<int64_t>(q)));
        if (p.ps >= 0) {
            put32(b, q + 0xC, static_cast<uint32_t>(static_cast<int64_t>(record_at[p.ps]) -
                                                    static_cast<int64_t>(q + 0xC)));
        }
    }
    if (spec.fix_size) put32(b, 0x0C, static_cast<uint32_t>(b.size()));
    return b;
}

// Wrap in a 12-byte outer header and a literal-only LZ11 stream (a valid, if
// uncompressed, LZ11 file: what the game ships as *.bfsha.lz).
inline std::vector<uint8_t> lz11_wrap(const std::vector<uint8_t>& raw) {
    std::vector<uint8_t> out(12, 0);
    out[2] = 9;
    out.push_back(0x11);
    for (int i = 0; i < 3; ++i) out.push_back(static_cast<uint8_t>(raw.size() >> (8 * i)));
    if (raw.size() > 0xFFFFFF) std::abort();
    for (size_t i = 0; i < raw.size(); i += 8) {
        out.push_back(0);  // 8 literals
        for (size_t k = i; k < std::min(raw.size(), i + 8); ++k) out.push_back(raw[k]);
    }
    return out;
}

// A distinct fake program of `units` 8-byte units (content derived from seed).
inline std::vector<uint8_t> program(uint32_t units, uint8_t seed) {
    std::vector<uint8_t> p(units * 8);
    for (size_t i = 0; i < p.size(); ++i) p[i] = static_cast<uint8_t>(seed * 31 + i * 7 + 1);
    return p;
}

}  // namespace fsha

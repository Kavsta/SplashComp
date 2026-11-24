#pragma once

// Tiny hand-assembled Latte programs (synthetic, translate with shaderc).
#include <cstdint>
#include <vector>

namespace latte_fx {

inline void put_word(std::vector<uint8_t>& bytes, size_t offset, uint32_t value) {
    bytes[offset + 0] = static_cast<uint8_t>(value);
    bytes[offset + 1] = static_cast<uint8_t>(value >> 8);
    bytes[offset + 2] = static_cast<uint8_t>(value >> 16);
    bytes[offset + 3] = static_cast<uint8_t>(value >> 24);
}
inline uint32_t cf_normal(uint32_t opcode, uint32_t count, bool end = false) {
    return (opcode << 23) | ((count - 1) << 10) | (static_cast<uint32_t>(end) << 21) | 0x80000000u;
}
inline uint32_t cf_export(uint32_t gpr, uint32_t type, uint32_t base) {
    return base | (type << 13) | (gpr << 15);
}
inline uint32_t cf_export_word(bool end) {
    return (0x28u << 23) | (1u << 28) | (static_cast<uint32_t>(end) << 21) | 0x80000000u |
           (1u << 3) | (2u << 6) | (3u << 9);
}
inline uint32_t alu_mov_word0(uint32_t source, uint32_t channel, bool last) {
    return source | (channel << 10) | (static_cast<uint32_t>(last) << 31);
}
inline uint32_t alu_mov_word1(uint32_t destination, uint32_t channel) {
    return (0x19u << 7) | (1u << 4) | (destination << 21) | (channel << 29);
}

// 48-byte VS: ALU clause (2 MOV) + two exports; reads GPR 1.
inline std::vector<uint8_t> vertex_program(uint32_t seed_dst = 0) {
    std::vector<uint8_t> bytes(48);
    put_word(bytes, 0, 0);
    put_word(bytes, 4, cf_normal(0x13, 1));
    put_word(bytes, 8, 4);
    put_word(bytes, 12, (8u << 26) | ((2u - 1) << 18) | 0x80000000u);
    put_word(bytes, 16, cf_export(0, 1, 60));
    put_word(bytes, 20, cf_export_word(false));
    put_word(bytes, 24, cf_export(1, 2, 0));
    put_word(bytes, 28, cf_export_word(true));
    put_word(bytes, 32, alu_mov_word0(1, 0, false));
    put_word(bytes, 36, alu_mov_word1(seed_dst, 0));
    put_word(bytes, 40, alu_mov_word0(1, 1, true));
    put_word(bytes, 44, alu_mov_word1(0, 1));
    return bytes;
}

inline std::vector<uint8_t> nop_vertex_program() {
    std::vector<uint8_t> bytes(32);
    put_word(bytes, 0, 3);
    put_word(bytes, 4, (8u << 26) | 0x80000000u);
    put_word(bytes, 8, cf_export(0, 1, 60));
    put_word(bytes, 12, cf_export_word(false));
    put_word(bytes, 16, 0);
    put_word(bytes, 20, cf_normal(0, 1, true));
    put_word(bytes, 24, 0x80000000u);
    put_word(bytes, 28, 0x00000D00u);
    return bytes;
}

inline std::vector<uint8_t> sample_program(uint32_t w1 = 0xF0000000u | (4u << 9) | (1u << 12) | (2u << 15) | (3u << 18)) {
    std::vector<uint8_t> bytes(32);
    put_word(bytes, 0, 2);
    put_word(bytes, 4, cf_normal(1, 1));
    put_word(bytes, 8, cf_export(0, 0, 0));
    put_word(bytes, 12, cf_export_word(true));
    put_word(bytes, 16, 0x10u);
    put_word(bytes, 20, w1);
    put_word(bytes, 24, 0x10800000u);
    return bytes;
}

inline std::vector<uint8_t> pixel_program() {
    std::vector<uint8_t> bytes(32);
    put_word(bytes, 0, 2);
    put_word(bytes, 4, cf_normal(1, 1));
    put_word(bytes, 8, cf_export(0, 0, 0));
    put_word(bytes, 12, cf_export_word(true));
    put_word(bytes, 16, 0x10u);
    put_word(bytes, 20, 0xF00D1000u);
    put_word(bytes, 24, 0x10800000u);
    return bytes;
}

struct FetchIn {
    uint32_t semantic = 0, format = 30, buffer = 0, offset = 0, endian = 2, num_format = 2;
    uint32_t dst[4] = {0, 1, 4, 5};
};

// GX2InitFetchShader-like program for up to 8 inputs.
inline std::vector<uint8_t> fetch_program(const std::vector<FetchIn>& ins) {
    const uint32_t n = static_cast<uint32_t>(ins.size());
    std::vector<uint8_t> bytes(16 + n * 16 + 16, 0);
    put_word(bytes, 0, 2);
    put_word(bytes, 4, (3u << 23) | ((n - 1) << 10) | 0x80000000u);
    put_word(bytes, 8, 0);
    put_word(bytes, 12, cf_normal(0x14, 1));
    for (uint32_t i = 0; i < n; ++i) {
        const auto& in = ins[i];
        put_word(bytes, 16 + i * 16, 1u | ((0xA0 + in.buffer) << 8));
        put_word(bytes, 20 + i * 16,
                 in.semantic | (in.dst[0] << 9) | (in.dst[1] << 12) | (in.dst[2] << 15) |
                     (in.dst[3] << 18) | (in.format << 22) | (in.num_format << 28));
        put_word(bytes, 24 + i * 16, in.offset | (in.endian << 16));
    }
    return bytes;
}
inline std::vector<uint8_t> fetch_program() { return fetch_program({FetchIn{}}); }

}  // namespace latte_fx

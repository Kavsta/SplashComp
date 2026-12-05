#pragma once

// GX2 shader container reader ("Gfx2" / GFD): the block stream Nintendo's
// GFD tools write (*.gsh files) and that titles embed inside other containers
// (particle packs, resource archives). Big-endian.
//
//   file header  "Gfx2", u32 header size (0x20), version words...
//   block        "BLK{", u32 header size (0x20), u32 major, u32 minor, u32 type,
//                u32 data size, u32 id, u32 index, then data
//   types        3 vertex shader header (GX2VertexShader struct), 5 vertex program,
//                6 pixel shader header (GX2PixelShader struct),  7 pixel program,
//                1 end of file
//
// The header struct words ARE the register words the runtime hashes when a game
// calls GX2SetVertexShader / GX2SetPixelShader with the struct (vs 52 words,
// ps 41 words, then program size and program pointer), so a shader read here
// gets the same shader-cache keys as the runtime path. Everything is bounds
// checked; damage skips the container, never crashes.

#include <cstdint>
#include <span>
#include <vector>

namespace nwii::runtime::gfd {

struct Shader {
    bool pixel = false;
    std::vector<uint32_t> words;     // header struct up to the pointer word, host endian, pointer zeroed
    uint32_t size_word = 0;          // index of the program size word in `words`
    uint32_t ptr_word = 0;           // index of the program pointer word
    std::vector<uint8_t> program;    // program bytes (struct size, from the program block)
    uint32_t index = 0;              // block index field of the header block
};

inline constexpr uint32_t kVsSizeWord = 52, kVsPtrWord = 53;
inline constexpr uint32_t kPsSizeWord = 41, kPsPtrWord = 42;

// Finds every well-formed "Gfx2" container in `bytes` (4-byte aligned scan) and
// returns its shaders in file order. Headers whose struct is shorter than the
// size/pointer words, or without a matching program block, are skipped.
std::vector<Shader> find_shaders(std::span<const uint8_t> bytes);

}  // namespace nwii::runtime::gfd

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
#include <string>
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

// ---- rpx_gfd: GX2 shader structs initialised in an RPX's own data sections.
//
// Some programs are not in any content file: the game links a static
// GX2VertexShader / GX2PixelShader struct (registers, then size word and a
// pointer to the program bytes) into its data. The runtime keys such a shader
// from the struct words, so the scanner can too: it finds structs whose program
// pointer lands inside a loaded section and whose register counts are sane.

struct Region {
    uint32_t address = 0;
    std::vector<uint8_t> bytes;
};

// Inflates the loaded, non-executable PROGBITS sections of an RPX (big-endian
// ELF, SHF_RPL_ZLIB sections carry a 4-byte inflated size first). Empty on any
// damage (never throws).
std::vector<Region> rpx_data_regions(std::span<const uint8_t> rpx);

// Finds static shader structs in `regions` (4-byte aligned scan). The program
// must be 256-byte aligned, 8-byte sized and lie fully inside one region; the
// register counts must be in range (num_spi_vs_out_id <= 10, num_sq_vtx_semantic <= 32,
// num_spi_ps_input_cntl <= 32) and a vertex struct must carry GX2's unused-slot fill
// (0xFFFFFFFF out ids, 0xFF semantics), which also keeps a vertex struct from reading as a pixel one.
// Results are in address order; identical (words, program) pairs are kept once.
std::vector<Shader> find_struct_shaders(std::span<const Region> regions);

}  // namespace nwii::runtime::gfd

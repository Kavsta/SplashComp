#pragma once

// NintendoWare for Cafe (NW4F) shader archive reader ("FSHA", version 3.5.x,
// big-endian), as used by Paper Mario: Color Splash (*.bfsha, usually wrapped
// in LZ11 inside a *.bfsha.lz).
//
// What the reader extracts: every shader *stage* (a precompiled PM4 display
// list of SET_CONTEXT_REG packets plus the raw GPU program) and the program
// table (which VS pairs with which PS). Stage records are located by their
// fixed 0x18-byte layout and validated (type-3 display list, program inside
// the file); the layout was verified on all 48 Color Splash archives
// (665 VS + 775 PS stages, every stage referenced by the program table).
//
//   record (offsets from the record start, all big-endian)
//     +0x00 u8 stage tag (2 = vertex, 5 = pixel), +0x01 u8 0/1, +0x02 u16 0
//     +0x04 u32 0
//     +0x08 u32 program size in bytes (multiple of 8)
//     +0x0C s32 (unused here)
//     +0x10 s32 program offset, relative to this field
//     +0x14 s32 display-list offset, relative to this field
//   program table entry (stride 0x4C): +0x00 s32 VS record (relative to the
//     field), +0x04 0, +0x08 0, +0x0C s32 PS record (relative to the field) or 0.
//
// Everything is bounds checked; damage yields an error string, never a crash.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace nwii::runtime::nw4f {

enum class StageKind : uint8_t { vertex, pixel, other };

inline constexpr size_t kProgramTail = 0x2000;

struct Stage {
    StageKind kind = StageKind::other;
    uint8_t tag = 0;
    uint32_t record_offset = 0;
    std::vector<uint32_t> dl_words;  // host-endian PM4 words (trailing padding dropped)
    std::vector<uint8_t> program;    // raw GPU program bytes (the record's size)
    // File bytes following the record's program (up to kProgramTail): some stage
    // display lists declare a larger SQ_PGM_SIZE than the record (the runtime
    // reads that many bytes from the contiguous program memory).
    std::vector<uint8_t> tail;
};

struct Program {
    uint32_t vertex = 0;  // index into Archive::stages
    int64_t pixel = -1;   // index into Archive::stages, -1 = vertex-only (stream-out)
    bool operator==(const Program&) const = default;
};

struct Archive {
    uint8_t version[4]{};
    std::string name;         // shader archive name (header string), may be empty
    std::string source_path;  // .fsdb source path string, may be empty
    std::vector<Stage> stages;
    std::vector<Program> programs;
    size_t count(StageKind kind) const;
    bool vertex_only() const;  // has VS stages and no PS stage
};

struct ParseResult {
    std::optional<Archive> archive;
    std::string error;  // set when archive is empty
    std::vector<std::string> warnings;
};

ParseResult parse_bfsha(std::span<const uint8_t> file);

}  // namespace nwii::runtime::nw4f

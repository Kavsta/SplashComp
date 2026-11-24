#pragma once

// Latte (R700) shader translation: reached WWHD title-screen instruction
// subset -> GLSL 4.50 -> SPIR-V (shaderc). Unsupported reached instructions
// throw with stage, instruction offset, and raw words.

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace nwii::runtime {

struct LatteVertexInput {
    uint32_t semantic{};      // fetch-shader SEMANTIC_ID (GLSL in location)
    uint32_t buffer{};        // GX2 attribute buffer slot
    uint32_t offset{};        // byte offset within the vertex
    uint32_t data_format{};   // SQ_DATA_FORMAT
    uint32_t num_format{};    // SQ_NUM_FORMAT (norm/int/scaled)
    bool is_signed{};         // FORMAT_COMP_SIGNED
    std::array<uint32_t, 4> dst_sel{};  // SQ_SEL destination swizzle
    uint32_t endian{};        // SQ_ENDIAN swap applied by the fetch
};

struct LatteShaderInput {
    // Register arrays are host-endian words decoded from the big-endian
    // GX2VertexShader/GX2PixelShader `regs` blobs.
    std::span<const uint32_t> vs_regs;
    std::span<const uint8_t> vs_program;
    std::span<const uint32_t> ps_regs;
    std::span<const uint8_t> ps_program;
    std::span<const uint8_t> fetch_program;
};

struct LatteUniformBlockRef {
    uint32_t block{};
    uint32_t vector{};

    bool operator==(const LatteUniformBlockRef&) const = default;
};

// shaders that VTX-fetch (opcode 0, resource >= 0x80) from a GX2 uniform
// block get the first kLatteFetchBlockVectors vec4 of that block copied into
// the uniform buffer (GLSL fbN[]), after c[] and b[].
constexpr uint32_t kLatteFetchBlockVectors = 1536;

struct LatteTranslation {
    std::vector<uint32_t> vertex_spirv;
    std::vector<uint32_t> fragment_spirv;
    std::vector<LatteVertexInput> vertex_inputs;
    std::vector<uint32_t> vs_sampler_slots;  // reached VS texture resource ids
    std::vector<uint32_t> ps_sampler_slots;  // reached PS texture resource ids
    std::vector<LatteUniformBlockRef> vertex_uniform_blocks;
    std::vector<LatteUniformBlockRef> fragment_uniform_blocks;
    std::vector<uint32_t> vertex_fetch_blocks;    // GX2 uniform block ids (fb0..)
    std::vector<uint32_t> fragment_fetch_blocks;
    // Content key of the translator input (set by the shader cache; the
    // pipeline journal refers to translations by it).
    std::array<uint64_t, 2> cache_key{};
    std::string vertex_glsl;    // diagnostics / tests
    std::string fragment_glsl;  // diagnostics / tests
};

// One translated shader stage. The translator reads only (VS) the vs program,
// the semantic table in vs_regs and the surviving vertex inputs, and (PS) the
// ps program, so a stage is cacheable on exactly those inputs.
struct LatteStage {
    std::vector<uint32_t> spirv;
    std::vector<uint32_t> sampler_slots;
    std::vector<LatteUniformBlockRef> uniform_blocks;
    std::vector<uint32_t> fetch_blocks;
    std::string glsl;  // diagnostics / tests
};

// Fetch-shader inputs that survive the VS semantic table filter (parse_fetch +
// erase). Throws like translate_latte on a malformed fetch program.
std::vector<LatteVertexInput> latte_vertex_inputs(
    std::span<const uint8_t> fetch_program, std::span<const uint32_t> vs_regs);
LatteStage translate_vertex_stage(std::span<const uint8_t> vs_program,
                                  std::span<const uint32_t> vs_regs,
                                  std::span<const LatteVertexInput> vertex_inputs);
LatteStage translate_pixel_stage(std::span<const uint8_t> ps_program);

// pmvisual NWIIU_ALPHA_TEST=1 (default off): pixel shaders get a trailing
// `vec4 at` uniform (x = compare func + 1, 0 = test off; y = reference) and
// discard on a failed alpha test of colour 0. The generated source differs
// (shader-cache keys are salted).
bool latte_alpha_test_enabled();
std::string latte_alpha_test_glsl();
LatteTranslation assemble_latte(LatteStage vertex, LatteStage pixel,
                                std::vector<LatteVertexInput> vertex_inputs);

// Components (1-4) of a supported SQ_DATA_FORMAT; throws for unsupported formats.
uint32_t latte_format_components(uint32_t data_format);

uint32_t decode_latte_vertex_word(uint32_t word, uint32_t endian);

// Bytes of program the control-flow words of `program` reference (CF words
// themselves, ALU clauses incl. literal slots, TEX/VTX fetch clauses). The
// walk follows the CF stream from byte 0 to the first end-of-program word or
// to the end of `program`. NW4F shader archives record a SQ_PGM_SIZE that can
// omit trailing fetch clauses, so callers extend the registered size to this
// value (never shrink it). Pure; throws nothing.
size_t latte_program_extent(std::span<const uint8_t> program);

// SDL_GPU SPIR-V binding conventions used by the emitted GLSL:
//   VS uniforms:  layout(std140, set=1, binding=0) uniform VsRegs {vec4 c[256];}
//   PS uniforms:  layout(std140, set=3, binding=0) uniform PsRegs {vec4 c[256];}
//   PS samplers:  layout(set=2, binding=<index into ps_sampler_slots>)
LatteTranslation translate_latte(const LatteShaderInput& input);

}  // namespace nwii::runtime

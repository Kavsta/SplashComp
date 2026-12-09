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
    bool operator==(const LatteVertexInput&) const = default;  // pmspike content-memo verify
};

// pmstreak (2026-11-30): per-input fetch rate read straight from a fetch
// shader (SQ_VTX_WORD0 FETCH_TYPE / SRC_SEL_X). Kept out of LatteVertexInput
// so the shader-cache translation format does not change.
struct LatteFetchRate {
    uint32_t semantic{};
    bool instance{};    // FETCH_TYPE == INSTANCE_DATA
    uint32_t src_sel{}; // 3 = SEL_W (divisor 1), 1/2 = custom divisor 0/1
};
std::vector<LatteFetchRate> latte_fetch_rates(std::span<const uint8_t> fetch_program);

struct LatteShaderInput {
    // Register arrays are host-endian words decoded from the big-endian
    // GX2VertexShader/GX2PixelShader `regs` blobs.
    std::span<const uint32_t> vs_regs;
    std::span<const uint8_t> vs_program;
    std::span<const uint32_t> ps_regs;
    std::span<const uint8_t> ps_program;
    std::span<const uint8_t> fetch_program;
    // pmfix2 NWIIU_CUBE: bit n = PS texture slot n is a cube map (GX2 dim 3)
    uint32_t ps_cube_mask{};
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
    bool operator==(const LatteTranslation&) const = default;  // pmspike content-memo verify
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
// ps_regs (GX2PixelShader register words) is only read under NWIIU_SPI_MAP:
// word 4 = number of SPI_PS_INPUT_CNTL entries, words 5.. = the entries
// (SEMANTIC bits 0-7, DEFAULT_VAL bits 8-9). PS input i then reads the VS
// output whose SPI_VS_OUT_ID semantic equals the entry's semantic; entries
// without a VS counterpart (semantic >= 30, e.g. 0xFE) take DEFAULT_VAL.
LatteStage translate_pixel_stage(std::span<const uint8_t> ps_program,
                                 std::span<const uint32_t> ps_regs = {},
                                 uint32_t cube_mask = 0);

// pmfix2 NWIIU_CUBE=1 (default off, salted): cube maps are uploaded as a
// 6-layer 2D array (faces in R600 order +x -x +y -y +z -z) and sampled with
// the post-CUBE coordinates the game already computes: (s - 1, t - 1, face).
// The CUBE ALU op then returns the face id as a float like the hardware.
bool latte_cube_enabled();
// wwhd2 NWIIU_TEX_ARRAY=1 (default off, salted): GX2 2D array textures (dim 5,
// e.g. NintendoWare font sheets) are uploaded with every slice and sampled as
// sampler2DArray at (s, t, slice). The pixel stage's sampler layer mask word
// (the `cube_mask` argument) then carries cube slots in bits 0-15 and 2D array
// slots in bits 16-31 (slot s -> bit 16+s). Gate off: the word and every key
// are exactly as before (slice 0 only, multi-sheet fonts show sheet-0 glyphs).
bool latte_tex_array_enabled();
void latte_set_tex_array_for_test(int value);  // -1 = follow the env gate
// wwhd4 NWIIU_RT_COMP_MAP=1 (default off, salted): the GX2 texture component
// select (GX2Texture compSel, X in the top byte; 0-3 = R G B A, 4 = 0, 5 = 1)
// of a pixel slot is applied in the shader after SAMPLE* / LD, from the
// uniform `uvec4 rsw[4]` appended to PsRegs (after `at`), one word per slot
// 0-15. Textures uploaded from guest memory are already swizzled on the CPU
// (their word is the identity 0x00010203); render targets and depth sampled
// on the GPU were bound unswizzled, so a select such as Wind Waker HD's shadow
// mask read (x <- G, compSel 0x01020300) returned the wrong channel. Cemu puts
// the select into the texture view; SDL_GPU views have no swizzle.
inline constexpr uint32_t kLatteRtCompMapSlots = 16;
inline constexpr uint32_t kLatteCompMapIdentity = 0x00010203u;
bool latte_rt_comp_map_enabled();
void latte_set_rt_comp_map_for_test(int value);  // -1 = follow the env gate
const char* latte_rt_comp_map_helper_text();
// wwhd3 / upstream 203ec86: the emitted predicate stack `bool execStack[N]` is
// sized to the deepest PUSH nesting of the program instead of a fixed 4.
// NintendoWare layout shaders (WWHD menus) nest ALU_PUSH_BEFORE / ELSE chains
// 10-13 deep (a switch on the material's texgen / combiner mode); with 4
// entries the pushes past index 3 write out of bounds (undefined:
// flat-coloured panes). Programs that
// stay within 4 keep the exact old text, so only the overflowing shaders
// change. Always on since upstream 203ec86; NWIIU_EXEC_STACK_FIT=1 now only
// salts the shader cache keys (title lists harvested under the former gate
// keep their keys).
bool latte_exec_stack_fit_enabled();  // the key salt
void latte_set_exec_stack_fit_for_test(int value);  // -1 = follow the env gate
inline uint32_t latte_exec_stack_size_for(uint32_t max_depth, bool fit_on) {
    return (fit_on && max_depth > 4u) ? max_depth : 4u;
}
uint32_t latte_exec_stack_size(uint32_t max_depth);  // always fitted
// Pure helpers for the layer mask word (array gate passed in for tests).
inline uint32_t latte_layer_cube_bits(uint32_t mask, bool array_on) {
    return array_on ? (mask & 0xFFFFu) : mask;
}
inline uint32_t latte_layer_array_bits(uint32_t mask, bool array_on) {
    return array_on ? (mask >> 16) : 0u;
}
// Mask from the GX2 surface dim word of each bound pixel texture slot (0 =
// unbound): cube (3) only with the cube gate, 2D array (5) only with the array
// gate and only for slots 0-15; with the array gate cube bits stop at slot 15.
template <class DimOf>
uint32_t latte_layer_mask(size_t slots, DimOf dim_of, bool cube_on, bool array_on) {
    uint32_t mask = 0;
    const size_t cube_limit = array_on ? 16 : 32;
    for (size_t slot = 0; slot < slots && slot < 32; ++slot) {
        const uint32_t dim = dim_of(slot);
        if (cube_on && dim == 3u && slot < cube_limit) {
            mask |= 1u << slot;
        } else if (array_on && dim == 5u && slot < 16) {
            mask |= 1u << (16 + slot);
        }
    }
    return mask;
}
// pmfix3 NWIIU_MUL_NONIEEE=1 (default off, salted): Latte MUL (0x01), the
// non-IEEE MULADD forms (0x10-0x13) and DOT4 (0x50) return 0 when either
// operand is 0 (even for inf/NaN); MUL_IEEE / IEEE forms are unchanged. The
// emitted GLSL calls latte_mul0(a, b), defined by latte_mul0_helper_text().
// NWIIU_POS_INVARIANT=1 (default off, salted): vertex GLSL declares
// `invariant gl_Position;` (and SPIRV-Cross is asked for invariant FP math in
// MSL) so two shaders computing the same Latte position get the same bits;
// games that re-draw a depth pre-pass with EQUAL/LEQUAL (WWHD) need it.
bool latte_pos_invariant_enabled();
void latte_set_pos_invariant_for_test(int value);  // -1 = follow the env gate
// pmsblock NWIIU_LATTE_TRIG_TURNS=1 (salted; in the color-splash profiles):
// Latte SIN (0x6E) / COS (0x6F) take the angle in turns, as in Cemu
// (sin(x / 0.1591549367)). Off: the old radians form sin(x). Without it,
// shaders that animate with sin/cos (Color Splash rainbow block, swap ~2481)
// get near-linear values and blow up the G-buffer colour.
bool latte_trig_turns_enabled();
void latte_set_trig_turns_for_test(int value);  // -1 = follow the env gate
std::string latte_trig_expression(bool sine, const std::string& operand);
bool latte_mul_nonieee_enabled();
void latte_set_mul_nonieee_for_test(int value);  // -1 = follow the env gate
// tphd-ingame NWIIU_PS_DEBUG_IN=<gpr> (diagnostic, default off, salted): every
// translated pixel shader writes its INPUT register R[gpr] (as interpolated,
// before any ALU) to colour 0 instead of its result: NaN -> magenta (1,0,1),
// +-inf -> yellow (1,1,0), else (rgb, 1). With NWIIU_TARGET_PROBE this shows
// the vertex shader output a draw really received on the GPU.
int latte_ps_debug_in();                        // -1 = off
void latte_set_ps_debug_in_for_test(int value);  // -2 = follow the env gate
std::string latte_ps_debug_in_glsl(int gpr);     // the colour-0 override
const char* latte_mul0_helper_text();
unsigned latte_mul_nonieee_ops();
bool latte_mul_nonieee_op(unsigned bit);  // gate on and op class (1 MUL, 2 MULADD, 4 DOT4) selected
// pmfix2 NWIIU_FETCH4=1 (default off, salted): TEX opcode 0x0F is FETCH4
// (4-texel gather of the red channel) instead of a filtered sample.
bool latte_fetch4_enabled();
// Pure helper: per PS input i the interpolant location (-1: constant default).
uint32_t latte_ps_in_locations(std::span<const uint32_t> ps_regs, int32_t out[30],
                               uint32_t defaults[30]);

// pmvisual NWIIU_ALPHA_TEST=1 (default off): pixel shaders get a trailing
// `vec4 at` uniform (x = compare func + 1, 0 = test off; y = reference) and
// discard on a failed alpha test of colour 0. The generated source differs
// (shader-cache keys are salted).
bool latte_alpha_test_enabled();

// cemu-ref F2 NWIIU_KCACHE_REL=1 (default off, salted): honour the relative
// bit on kcache selectors 128-191. The locked kcache window
// (kLatteKcacheRelWindow vec4 from the kcache base) is appended to the
// uniform refs as one run and read as b[first + clamp(off + AR.c, 0, N-1)].
// Without the gate a relative kcache read is a fixed b[k] (legacy).
inline constexpr uint32_t kLatteKcacheRelWindow = 32;
bool latte_kcache_rel_enabled();
void latte_set_kcache_rel_for_test(int value);  // -1 = follow the env gate

// pm-silhouette NWIIU_DISCARD_FRAGDEPTH=1 (default off, salted): pixel shaders
// that can discard (alpha test or KILL*) and do not export depth write
// gl_FragDepth = gl_FragCoord.z. On Metal (MoltenVK and the MSL backend) the
// fixed-function depth test of a discarding fragment rejected a bit-equal z
// under LEQUAL (depth pre-pass + LEQUAL colour pass -> black characters in
// Color Splash); the explicit, identical depth output passes. Costs early-Z on
// those shaders only.
// NWIIU_DISCARD_FRAGDEPTH mode: 0 off, 1 plain write, 2 conservative write
// (layout(depth_less): Metal [[depth(less)]], keeps early-Z for LESS/LEQUAL).
// NWIIU_ALPHA_FOLD=1: the alpha-test block is guarded by a SPIR-V spec
// constant (SpecId kLatteAlphaFoldSpecId, default true) that the pipeline folds
// to false (msl::fold_alpha_test_off) for draws whose alpha test is off, so
// those pipelines carry no discard. Salts the shader cache.
inline constexpr uint32_t kLatteAlphaFoldSpecId = 7;
bool latte_alpha_fold_enabled();
void latte_set_alpha_fold_for_test(int value);  // -1 = follow the env gate
int latte_discard_fragdepth_mode();
// Mode 2: redeclares gl_FragDepth with layout(depth_less) before main() when
// the injected write is present; returns the text unchanged otherwise.
std::string latte_discard_fragdepth_declare(std::string glsl);
bool latte_discard_fragdepth_enabled();
void latte_set_discard_fragdepth_for_test(int value);  // -1 = follow the env gate
// The line inserted at the top of main() (empty when not applicable).
// NWIIU_DISCARD_FRAGDEPTH_PS=<hex,hex>: restrict the injected write to these
// pixel shaders (latte_ps_program_hash, FNV-1a 64 of the Latte PS bytes).
// Empty/unset = every discarding PS. A per-title list (profile) keeps the cost
// down: on Apple GPUs a shader depth write turns off early depth/HSR for the
// draw, and the broad gate costs Color Splash 30 -> 20 fps (GPU bound).
uint64_t latte_ps_program_hash(std::span<const uint8_t> ps_program);
std::string latte_discard_fragdepth_ps_list();
bool latte_discard_fragdepth_ps_selected(uint64_t ps_hash);
void latte_set_discard_fragdepth_ps_for_test(const char* list);  // nullptr = env
std::string latte_discard_fragdepth_glsl(const std::string& body, bool alpha_test,
                                         uint64_t ps_hash = 0);

// pmfix NWIIU_EXPORT_BURST=1 (default off; shader-cache keys are salted): a
// CF export with BURST_COUNT n (w1 bits 17-20) exports n+1 consecutive
// registers: array base+i takes R[gpr+i] with the same swizzle. The Color
// Splash G-buffer shaders export colours 2..4 as one burst; without this
// outColor3/4 are never written. Cemu: LatteDecompiler export handling.
bool latte_export_burst_enabled();
// wwhd2 NWIIU_TEX_SAMPLE_C=1 (default off; shader-cache keys salted): TEX
// SAMPLE_C (0x18) becomes a manual LEQUAL depth compare against src.w instead
// of an unsupported-instruction fallback draw. Read from the env on each call.
bool latte_sample_c_enabled();

// pmfix2 NWIIU_SPI_MAP=1 (default off; stage keys are salted): the VS output
// parameter j carries the semantic id found in SPI_VS_OUT_ID (vs_regs[4+j/4],
// byte j%4, 0xFF = unused) and the PS input i reads the output whose id is
// its own semantic (i for Color Splash). Without it parameter j is wired to
// PS input j, scrambling the interpolants of shaders whose ids are permuted
// (3D scene: ids 2,4,0,1,3,5,6,7). out[j] = interpolant location for VS
// parameter j, or -1 when unused / duplicate / >= 30. Pure helper.
bool latte_spi_map_enabled();

// pmfix2 NWIIU_SHADER_MASK=1 (default off, salted): CB_SHADER_MASK (PS reg
// word 37) lists the colour slots the shader writes; the PS colour exports
// 0,1,2.. go to the enabled slots in order (mask 000F000F: export 0 -> slot 0,
// export 1 -> slot 4). Identity when the mask is 0 or fully contiguous from 0.
// Cemu: pixel colour output mask vs CB_SHADER_MASK.
bool latte_shader_mask_enabled();
void latte_color_slot_map(uint32_t cb_shader_mask, uint8_t slot[8]);
void latte_vs_out_locations(std::span<const uint32_t> vs_regs, int32_t out[30]);
std::string latte_alpha_test_glsl();
LatteTranslation assemble_latte(LatteStage vertex, LatteStage pixel,
                                std::vector<LatteVertexInput> vertex_inputs);

// Components (1-4) of a supported SQ_DATA_FORMAT; throws for unsupported formats.
uint32_t latte_format_components(uint32_t data_format);

// pmfix F1: bit i set when the pixel program exports colour i (export type 0,
// array base 0..7). Pure walk over the control-flow words like the emitter;
// safe on any byte span (stops at the end or at the first truncated word).
// Needed because translations loaded from the shader cache carry no program.
uint32_t latte_pixel_output_mask(std::span<const uint8_t> program,
                                 bool burst = latte_export_burst_enabled(),
                                 const uint8_t* slot_map = nullptr);

// pmfix NWIIU_TARGET_DUMP: a fixed full-screen-triangle translation (no vertex
// inputs, 3 indices) that samples tex0 (a depth texture) and writes
// R = floor(d*255)/255, G = fract(d*255) so the depth can be rebuilt on the
// CPU from an RGBA8 target. Built on demand, never used by the game path.
LatteTranslation latte_depth_view_translation();
// pm-silhouette NWIIU_TARGET_DUMP_DEPTH_BITS=1: same pass, but texelFetch and
// the float's 32 bits packed into RGBA8 (R = low byte), so depth dumps are exact.
LatteTranslation latte_depth_bits_view_translation();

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

#include <array>
#include <cmath>
#include <cstdio>
#include "runtime/gx2_bcn.h"
#include "runtime/gx2_raster_state.h"
#include "runtime/latte_shader.h"
#include "test_support.h"

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace {
using nwii::runtime::LatteUniformBlockRef;
using nwii::runtime::LatteShaderInput;
using nwii::runtime::translate_latte;

void put_word(std::vector<uint8_t>& bytes, size_t offset, uint32_t value) {
    bytes[offset + 0] = static_cast<uint8_t>(value);
    bytes[offset + 1] = static_cast<uint8_t>(value >> 8);
    bytes[offset + 2] = static_cast<uint8_t>(value >> 16);
    bytes[offset + 3] = static_cast<uint8_t>(value >> 24);
}

uint32_t cf_normal(uint32_t address, uint32_t opcode, uint32_t count,
                   bool end = false) {
    return (opcode << 23) | ((count - 1) << 10) |
           (static_cast<uint32_t>(end) << 21) | 0x80000000u;
}

uint32_t cf_export(uint32_t gpr, uint32_t type, uint32_t base) {
    return base | (type << 13) | (gpr << 15);
}

uint32_t cf_export_word(bool end) {
    return (0x28u << 23) | (1u << 28) |
           (static_cast<uint32_t>(end) << 21) | 0x80000000u |
           (0u << 0) | (1u << 3) | (2u << 6) | (3u << 9);
}

uint32_t alu_mov_word0(uint32_t source, uint32_t channel, bool last) {
    return source | (channel << 10) | (static_cast<uint32_t>(last) << 31);
}

uint32_t alu_mov_word1(uint32_t destination, uint32_t channel) {
    return (0x19u << 7) | (1u << 4) | (destination << 21) |
           (channel << 29);
}

uint32_t alu_dot_word0(uint32_t channel, bool last) {
    return 1u | (channel << 10) | (256u << 13) | (channel << 23) |
           (static_cast<uint32_t>(last) << 31);
}

uint32_t alu_dot_word1(uint32_t channel, bool write) {
    return (0x50u << 7) | (static_cast<uint32_t>(write) << 4) |
           (channel << 29);
}

std::vector<uint8_t> dot_vertex_program() {
    std::vector<uint8_t> bytes(112);
    put_word(bytes, 0, 3);
    put_word(bytes, 4, (8u << 26) | ((11u - 1) << 18) | 0x80000000u);
    put_word(bytes, 8, cf_export(0, 1, 60));
    put_word(bytes, 12, cf_export_word(true));

    put_word(bytes, 24, alu_mov_word0(253, 0, true));
    put_word(bytes, 28, alu_mov_word1(1, 0));
    put_word(bytes, 32, 0x3F800000u);
    for (uint32_t channel = 0; channel < 4; ++channel) {
        put_word(bytes, 40 + channel * 8,
                 alu_dot_word0(channel, channel == 3));
        put_word(bytes, 44 + channel * 8,
                 alu_dot_word1(channel, channel == 0));
    }
    for (uint32_t channel = 0; channel < 4; ++channel) {
        put_word(bytes, 72 + channel * 8,
                 alu_dot_word0(channel, false));
        put_word(bytes, 76 + channel * 8,
                 alu_dot_word1(channel, channel == 1));
    }
    put_word(bytes, 104, alu_mov_word0(1, 0, true));
    put_word(bytes, 108, alu_mov_word1(0, 0));
    return bytes;
}

std::vector<uint8_t> vertex_program() {
    std::vector<uint8_t> bytes(48);
    put_word(bytes, 0, 0);
    put_word(bytes, 4, cf_normal(0, 0x13, 1));
    put_word(bytes, 8, 4);
    put_word(bytes, 12, (8u << 26) | ((2u - 1) << 18) | 0x80000000u);
    put_word(bytes, 16, cf_export(0, 1, 60));
    put_word(bytes, 20, cf_export_word(false));
    put_word(bytes, 24, cf_export(1, 2, 0));
    put_word(bytes, 28, cf_export_word(true));
    put_word(bytes, 32, alu_mov_word0(1, 0, false));
    put_word(bytes, 36, alu_mov_word1(0, 0));
    put_word(bytes, 40, alu_mov_word0(1, 1, true));
    put_word(bytes, 44, alu_mov_word1(0, 1));
    return bytes;
}

std::vector<uint8_t> nop_vertex_program() {
    std::vector<uint8_t> bytes(32);
    put_word(bytes, 0, 3);
    put_word(bytes, 4, (8u << 26) | 0x80000000u);
    put_word(bytes, 8, cf_export(0, 1, 60));
    put_word(bytes, 12, cf_export_word(false));
    put_word(bytes, 16, 0);
    put_word(bytes, 20, cf_normal(0, 0, 1, true));
    put_word(bytes, 24, 0x80000000u);
    put_word(bytes, 28, 0x00000D00u);
    return bytes;
}

std::vector<uint8_t> arithmetic_vertex_program() {
    std::vector<uint8_t> bytes(64);
    put_word(bytes, 0, 4);
    put_word(bytes, 4,
             (8u << 26) | ((4u - 1) << 18) | 0x80000000u);
    put_word(bytes, 8, cf_export(0, 1, 60));
    put_word(bytes, 12, cf_export_word(true));

    auto op2_word0 = [](uint32_t channel, bool last) {
        return 1u | (channel << 10) | (256u << 13) |
               (channel << 23) | (static_cast<uint32_t>(last) << 31);
    };
    auto op2_word1 = [](uint32_t opcode, uint32_t channel) {
        return (opcode << 7) | (1u << 4) | (channel << 29);
    };
    put_word(bytes, 32, op2_word0(0, false));
    put_word(bytes, 36, op2_word1(0x00, 0));
    put_word(bytes, 40, op2_word0(1, false));
    put_word(bytes, 44, op2_word1(0x01, 1));
    put_word(bytes, 48, op2_word0(2, false));
    put_word(bytes, 52, op2_word1(0x09, 2));
    put_word(bytes, 56, op2_word0(3, true));
    put_word(bytes, 60,
             249u | (0x10u << 13) | (1u << 4) | (3u << 29));
    return bytes;
}
std::vector<uint8_t> integer_vertex_program() {
    std::vector<uint8_t> bytes(56);
    put_word(bytes, 0, 4);
    put_word(bytes, 4,
             (8u << 26) | ((3u - 1) << 18) | 0x80000000u);
    put_word(bytes, 8, cf_export(0, 1, 60));
    put_word(bytes, 12, cf_export_word(true));

    auto op_word0 = [](uint32_t channel, bool last) {
        return 1u | (channel << 10) | (256u << 13) |
               (channel << 23) | (static_cast<uint32_t>(last) << 31);
    };
    put_word(bytes, 32, op_word0(0, false));
    put_word(bytes, 36, (0x34u << 7) | (1u << 4));
    put_word(bytes, 40, op_word0(1, false));
    put_word(bytes, 44, (0x3Au << 7) | (1u << 4) | (1u << 29));
    put_word(bytes, 48, op_word0(2, true));
    put_word(bytes, 52,
             1u | (2u << 10) | (0x1Cu << 13) | (2u << 29));
    return bytes;
}
std::vector<uint8_t> dependent_group_vertex_program() {
    std::vector<uint8_t> bytes(32);
    put_word(bytes, 0, 2);
    put_word(bytes, 4, (8u << 26) | ((2u - 1) << 18) | 0x80000000u);
    put_word(bytes, 8, cf_export(2, 1, 60));
    put_word(bytes, 12, cf_export_word(true));
    put_word(bytes, 16, alu_mov_word0(249, 0, false));
    put_word(bytes, 20, alu_mov_word1(1, 0));
    put_word(bytes, 24, alu_mov_word0(1, 0, true));
    put_word(bytes, 28, alu_mov_word1(2, 1));
    return bytes;
}

std::vector<uint8_t> conversion_vertex_program() {
    std::vector<uint8_t> bytes(24);
    put_word(bytes, 0, 2);
    put_word(bytes, 4, (8u << 26) | 0x80000000u);
    put_word(bytes, 8, cf_export(1, 1, 60));
    put_word(bytes, 12, cf_export_word(true));
    put_word(bytes, 16, alu_mov_word0(1, 0, true));
    put_word(bytes, 20, (0x6Cu << 7) | (1u << 4));
    return bytes;
}
std::vector<uint8_t> uniform_block_vertex_program() {
    std::vector<uint8_t> bytes(24);
    put_word(bytes, 0, 2 | (3u << 22));
    put_word(bytes, 4, (8u << 26) | (2u << 2) | 0x80000000u);
    put_word(bytes, 8, cf_export(1, 1, 60));
    put_word(bytes, 12, cf_export_word(true));
    put_word(bytes, 16, alu_mov_word0(128, 0, true));
    put_word(bytes, 20, alu_mov_word1(1, 0));
    return bytes;
}


std::vector<uint8_t> control_flow_vertex_program() {
    std::vector<uint8_t> bytes(40);
    put_word(bytes, 0, 4);
    put_word(bytes, 4, (9u << 26) | 0x80000000u);
    put_word(bytes, 8, 0);
    put_word(bytes, 12, cf_normal(0, 0x0D, 1));
    put_word(bytes, 16, 0);
    put_word(bytes, 20, cf_normal(0, 0x0E, 1) | 1u);
    put_word(bytes, 24, cf_export(0, 1, 60));
    put_word(bytes, 28, cf_export_word(true));
    put_word(bytes, 32, 248u | (1u << 13) | 0x80000000u);
    put_word(bytes, 36, (0x45u << 7) | (1u << 2) | (1u << 3));
    return bytes;
}




std::vector<uint8_t> pixel_program() {
    std::vector<uint8_t> bytes(32);
    put_word(bytes, 0, 2);
    put_word(bytes, 4, cf_normal(2, 1, 1));
    put_word(bytes, 8, cf_export(0, 0, 0));
    put_word(bytes, 12, cf_export_word(true));
    put_word(bytes, 16, 0x10u);
    put_word(bytes, 20, 0xF00D1000u);
    put_word(bytes, 24, 0x10800000u);
    return bytes;
}

std::vector<uint8_t> fetch4_pixel_program() {
    auto bytes = pixel_program();
    put_word(bytes, 16, 0x0Fu);
    return bytes;
}

std::vector<uint8_t> fetch_program() {
    std::vector<uint8_t> bytes(32);
    put_word(bytes, 0, 2);
    put_word(bytes, 4, cf_normal(2, 3, 1));
    put_word(bytes, 8, 0);
    put_word(bytes, 12, cf_normal(0, 0x14, 1));
    put_word(bytes, 16, 0x1C00A001u);
    put_word(bytes, 20, 0x27961000u);
    put_word(bytes, 24, 0x000A0000u);
    return bytes;
}


// pmstreak: per-vertex entry (semantic 0) + an instance-rate entry
// (semantic 5, FETCH_TYPE INSTANCE_DATA, SRC_SEL_X = W / divisor 1).
void test_fetch_rates_mark_instance_inputs() {
    std::vector<uint8_t> bytes(48);
    put_word(bytes, 0, 2);
    put_word(bytes, 4, cf_normal(2, 3, 2));
    put_word(bytes, 8, 0);
    put_word(bytes, 12, cf_normal(0, 0x14, 1));
    put_word(bytes, 16, 0x1C00A001u);
    put_word(bytes, 20, 0x27961000u);
    put_word(bytes, 24, 0x000A0000u);
    put_word(bytes, 32, 0x1C00A001u | (1u << 5) | (3u << 24));
    put_word(bytes, 36, 0x27961000u | 5u);
    put_word(bytes, 40, 0x000A0000u);
    const auto rates = nwii::runtime::latte_fetch_rates(bytes);
    test::require(rates.size() == 2, "both fetch entries reported");
    test::require(rates[0].semantic == 0 && !rates[0].instance, "vertex-rate entry");
    test::require(rates[1].semantic == 5 && rates[1].instance && rates[1].src_sel == 3,
            "instance-rate entry with SEL_W (divisor 1)");
    const auto plain = nwii::runtime::latte_fetch_rates(fetch_program());
    test::require(plain.size() == 1 && !plain[0].instance, "ordinary fetch is per-vertex");
    test::require(nwii::runtime::latte_fetch_rates(std::vector<uint8_t>(4)).empty(),
            "truncated program reports nothing");
}

uint32_t tex_dst_word1(uint32_t destination, uint32_t sx, uint32_t sy,
                       uint32_t sz, uint32_t sw) {
    return 0xF0000000u | destination | (sx << 9) | (sy << 12) |
           (sz << 15) | (sw << 18);
}

std::vector<uint8_t> sample_program(uint32_t w1, bool push_first) {
    std::vector<uint8_t> bytes(push_first ? 48 : 32);
    if (push_first) {
        put_word(bytes, 0, 0);
        put_word(bytes, 4, cf_normal(0, 0x0B, 1));
        put_word(bytes, 8, 4);
        put_word(bytes, 12, cf_normal(4, 1, 1));
        put_word(bytes, 16, cf_export(0, 0, 0));
        put_word(bytes, 20, cf_export_word(true));
        put_word(bytes, 32, 0x10u);
        put_word(bytes, 36, w1);
        put_word(bytes, 40, 0x10800000u);
    } else {
        put_word(bytes, 0, 2);
        put_word(bytes, 4, cf_normal(2, 1, 1));
        put_word(bytes, 8, cf_export(0, 0, 0));
        put_word(bytes, 12, cf_export_word(true));
        put_word(bytes, 16, 0x10u);
        put_word(bytes, 20, w1);
        put_word(bytes, 24, 0x10800000u);
    }
    return bytes;
}

std::string sample_fragment(uint32_t w1, bool push_first = false) {
    const auto vs = vertex_program();
    const auto ps = sample_program(w1, push_first);
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};
    return translate_latte(LatteShaderInput{
        no_registers, vs, no_registers, ps, fs}).fragment_glsl;
}

void test_tex_destination_swizzle_selects_written_channels() {
    // (7,7,7,X): only .w is written, with the sampled x component.
    const auto glsl = sample_fragment(tex_dst_word1(0, 7, 7, 7, 0));
    test::require(glsl.find("R[0].w = texel.x") != std::string::npos &&
                      glsl.find("R[0].x = texel") == std::string::npos &&
                      glsl.find("R[0].y = texel") == std::string::npos &&
                      glsl.find("R[0].z = texel") == std::string::npos,
                  "TEX dst mask 7 leaves channels untouched");
}

void test_tex_destination_constants_emit_zero_and_one() {
    const auto glsl = sample_fragment(tex_dst_word1(0, 4, 5, 0, 7));
    test::require(glsl.find("R[0].x = 0.0;") != std::string::npos &&
                      glsl.find("R[0].y = 1.0;") != std::string::npos &&
                      glsl.find("R[0].z = texel.x") != std::string::npos &&
                      glsl.find("R[0].w = texel") == std::string::npos,
                  "TEX dst selectors 4/5 write 0.0/1.0");
}

void test_tex_inside_pushed_region_is_exec_guarded() {
    const auto glsl = sample_fragment(tex_dst_word1(0, 0, 1, 2, 3), true);
    const auto sample = glsl.find("vec4 texel = texture(tex0");
    const auto guard = glsl.find("if (execActive) {", sample);
    const auto write = glsl.find("R[0].x = texel.x");
    test::require(sample != std::string::npos && guard != std::string::npos &&
                      write != std::string::npos && guard < write,
                  "TEX result write is wrapped in if (execActive)");
}

void test_exec_mask_stack_tracks_nested_pushes() {
    std::vector<uint8_t> bytes(112);
    for (size_t i = 0; i < 6; ++i) {
        put_word(bytes, i * 8 + 4, cf_normal(0, 0x0B, 1));
    }
    put_word(bytes, 48, 13);
    put_word(bytes, 52, (9u << 26) | 0x80000000u);
    put_word(bytes, 60, cf_normal(0, 0x0E, 1) | 7u);
    put_word(bytes, 64, cf_export(0, 0, 0));
    put_word(bytes, 68, cf_export_word(true));
    put_word(bytes, 104, alu_mov_word0(249, 0, true));
    put_word(bytes, 108, alu_mov_word1(0, 0));

    const auto stage = nwii::runtime::translate_pixel_stage(bytes);
    test::require(stage.glsl.find("execStack[7]") != std::string::npos,
                  "both CF PUSH and ALU_PUSH_BEFORE contribute to stack capacity");
}

void test_tex_identity_swizzle_writes_all_channels() {
    const auto glsl = sample_fragment(tex_dst_word1(0, 0, 1, 2, 3));
    test::require(glsl.find("R[0].x = texel.x") != std::string::npos &&
                      glsl.find("R[0].y = texel.y") != std::string::npos &&
                      glsl.find("R[0].z = texel.z") != std::string::npos &&
                      glsl.find("R[0].w = texel.w") != std::string::npos,
                  "identity TEX swizzle writes xyzw");
}

void test_reached_mov_sample_pipeline_translates_to_spirv() {
    const auto vs = vertex_program();
    const auto ps = pixel_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};

    const auto result = translate_latte(LatteShaderInput{
        no_registers, vs, no_registers, ps, fs});

    test::require(result.vertex_inputs.size() == 1 &&
                      result.vertex_inputs[0].semantic == 0 &&
                      result.vertex_inputs[0].buffer == 0 &&
                      result.vertex_inputs[0].data_format == 30,
                  "fetch semantic becomes one float2 vertex input");
    test::require(result.ps_sampler_slots == std::vector<uint32_t>{0},
                  "sample records pixel texture slot zero");
    test::require(result.vertex_glsl.find("layout(location=0) in vec2 a0") !=
                          std::string::npos &&
                      result.vertex_glsl.find(
                          "R[0] = vec4(intBitsToFloat(gl_VertexIndex)") !=
                          std::string::npos &&
                      result.vertex_glsl.find("gl_Position") !=
                          std::string::npos,
                  "vertex GLSL exposes fetched input and position export");
    test::require(result.fragment_glsl.find("sampler2D tex0") !=
                          std::string::npos &&
                      result.fragment_glsl.find("texture(tex0") !=
                          std::string::npos,
                  "pixel GLSL samples the reached texture binding");
    test::require(!result.vertex_spirv.empty() &&
                      result.vertex_spirv.front() == 0x07230203u &&
                      !result.fragment_spirv.empty() &&
                      result.fragment_spirv.front() == 0x07230203u,
                  "shaderc emits valid SPIR-V modules");
}

void test_reached_literal_and_dot4_forms_translate() {
    const auto vs = dot_vertex_program();
    const auto ps = pixel_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};

    const auto result = translate_latte(LatteShaderInput{
        no_registers, vs, no_registers, ps, fs});

    test::require(
        result.vertex_glsl.find("uintBitsToFloat(1065353216u)") !=
                std::string::npos &&
            result.vertex_glsl.find("float dotResult1") != std::string::npos &&
            result.vertex_glsl.find("float dotResult2") != std::string::npos &&
            result.vertex_glsl.find("R[0].y = dotResult2") !=
                std::string::npos &&
            result.vertex_glsl.find("PS = alu2_4") != std::string::npos &&
            result.vertex_glsl.find("gl_Position") != std::string::npos,
        "multiple reached DOT4 groups keep unique values and reach exports");
    test::require(result.vertex_spirv.front() == 0x07230203u,
                  "literal and DOT4 vertex shader compiles to SPIR-V");
}

void test_dot4_ieee_translates() {
    auto vs = dot_vertex_program();
    for (uint32_t channel = 0; channel < 4; ++channel) {
        put_word(vs, 44 + channel * 8,
                 alu_dot_word1(channel, channel == 0) | (1u << 7));
    }
    const auto ps = pixel_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};
    const auto result = translate_latte(LatteShaderInput{
        no_registers, vs, no_registers, ps, fs});
    test::require(result.vertex_glsl.find("float dotResult1") != std::string::npos &&
                      result.vertex_spirv.front() == 0x07230203u,
                  "DOT4_IEEE translates and compiles");
}

void test_cube_reduction_translates() {
    auto vs = dot_vertex_program();
    for (uint32_t channel = 0; channel < 4; ++channel) {
        const uint32_t word = alu_dot_word1(channel, channel == 0);
        put_word(vs, 44 + channel * 8, (word & ~(0x7FFu << 7)) | (0x52u << 7));
    }
    const auto ps = pixel_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};
    const auto result = translate_latte(LatteShaderInput{
        no_registers, vs, no_registers, ps, fs});
    test::require(result.vertex_glsl.find("cubeResult1") != std::string::npos &&
                      result.vertex_spirv.front() == 0x07230203u,
                  "CUBE reduction compiles to SPIR-V");
}

void test_reached_alu_nop_continues_to_program_end() {
    const auto vs = nop_vertex_program();
    const auto ps = pixel_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};

    const auto result = translate_latte(LatteShaderInput{
        no_registers, vs, no_registers, ps, fs});

    test::require(result.vertex_glsl.find("gl_Position") != std::string::npos &&
                      result.vertex_spirv.front() == 0x07230203u,
                  "reached ALU NOP preserves later exports and compiles");
}

void test_reached_title_arithmetic_and_fetch4_translate() {
    const auto vs = arithmetic_vertex_program();
    const auto ps = fetch4_pixel_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};

    const auto result = translate_latte(LatteShaderInput{
        no_registers, vs, no_registers, ps, fs});

    test::require(result.vertex_glsl.find("R[1].x + c[0].x") !=
                      std::string::npos,
                  "title ADD translates");
    test::require(result.vertex_glsl.find("R[1].y * c[0].y") !=
                      std::string::npos,
                  "title MUL translates");
    test::require(result.vertex_glsl.find("R[1].z > c[0].z") !=
                      std::string::npos,
                  "title SETGT translates");
    test::require(result.vertex_glsl.find("R[1].w * c[0].w + 1.0") !=
                      std::string::npos,
                  "title MULADD translates");
    test::require(result.fragment_glsl.find("textureGather(tex0") !=  // NWIIU_FETCH4 on in main
                          std::string::npos &&
                      result.vertex_spirv.front() == 0x07230203u &&
                      result.fragment_spirv.front() == 0x07230203u,
                  "FETCH4 fallback and title arithmetic compile to SPIR-V");
}

void test_reached_integer_alu_forms_translate() {
    const auto vs = integer_vertex_program();
    const auto ps = pixel_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};

    const auto result = translate_latte(LatteShaderInput{
        no_registers, vs, no_registers, ps, fs});

    test::require(
        result.vertex_glsl.find("floatBitsToUint(R[1].x) +") !=
                std::string::npos &&
            result.vertex_glsl.find("? 0xFFFFFFFFu : 0u") !=
                std::string::npos &&
            result.vertex_glsl.find("floatBitsToInt(R[1].z) == 0") !=
                std::string::npos &&
            result.vertex_glsl.find("R[0].z = alu") != std::string::npos &&
            result.vertex_spirv.front() == 0x07230203u,
        "title integer ADD, SET, and CND forms compile to SPIR-V");
}

void test_alu_group_commits_after_all_lanes_execute() {
    const auto vs = dependent_group_vertex_program();
    const auto ps = pixel_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};

    const auto result = translate_latte(LatteShaderInput{
        no_registers, vs, no_registers, ps, fs});
    const auto second_lane = result.vertex_glsl.find("float alu0_1");
    const auto first_write = result.vertex_glsl.find("R[1].x = alu0_0");
    test::require(second_lane != std::string::npos &&
                      first_write != std::string::npos &&
                      second_lane < first_write,
                  "ALU lanes read the register state from before their group");
}

void test_transcendental_alu_output_uses_previous_scalar() {
    const auto vs = conversion_vertex_program();
    const auto ps = pixel_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};

    const auto result = translate_latte(LatteShaderInput{
        no_registers, vs, no_registers, ps, fs});
    test::require(result.vertex_glsl.find("PS = alu0_0") !=
                          std::string::npos &&
                      result.vertex_glsl.find("PV.x = alu0_0") ==
                          std::string::npos,
                  "transcendental ALU output is routed through PS");
}

void test_reciprocal_square_root_translates() {
    auto vs = conversion_vertex_program();
    put_word(vs, 20, (0x69u << 7) | (1u << 4));
    const auto ps = pixel_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};

    bool supported = false;
    try {
        const auto result = translate_latte(LatteShaderInput{
            no_registers, vs, no_registers, ps, fs});
        supported = result.vertex_glsl.find("inversesqrt(R[1].x)") !=
                        std::string::npos &&
                    result.vertex_spirv.front() == 0x07230203u;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "vertex resinfo test: %s\n", error.what());
    }
    test::require(supported, "RECIPSQRT_IEEE compiles to SPIR-V");
}

void test_reached_title_alu_frontier_translates() {
    const auto ps = pixel_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};
    for (const auto& [opcode, expected] :
         std::array<std::pair<uint32_t, std::string_view>, 10>{{
             {0x0D, "intBitsToFloat((R[1].x > R[0].x ? -1 : 0))"},
             {0x11, "trunc(R[1].x)"},
             {0x12, "ceil(R[1].x)"},
             {0x13, "roundEven(R[1].x)"},
             {0x61, "exp2(R[1].x)"},
             {0x62, "log2(max(0.0, R[1].x))"},
             {0x6A, "sqrt(R[1].x)"},
             {0x6E, "sin(R[1].x)"},
             {0x6F, "cos(R[1].x)"},
             {0x73, "floatBitsToUint(R[1].x) * floatBitsToUint(R[0].x)"},
         }}) {
        auto vs = conversion_vertex_program();
        put_word(vs, 20, (opcode << 7) | (1u << 4));
        bool supported = false;
        try {
            const auto result = translate_latte(LatteShaderInput{
                no_registers, vs, no_registers, ps, fs});
            supported = result.vertex_glsl.find(expected) != std::string::npos &&
                        result.vertex_spirv.front() == 0x07230203u;
        } catch (const std::exception&) {
        }
        test::require(supported, "reached title ALU opcode compiles to SPIR-V");
    }
}


// pmsblock: Latte SIN/COS take turns (Cemu: sin(x / 0.1591549367)). The gate
// switches the emitted form; both forms compile to SPIR-V, and the turns form
// maps a quarter turn to sin = 1 (radians form gives sin(0.25) ~ 0.247).
void test_trig_turns_gate() {
    using nwii::runtime::latte_set_trig_turns_for_test;
    using nwii::runtime::latte_trig_expression;
    latte_set_trig_turns_for_test(0);
    test::require(latte_trig_expression(true, "R[1].x") == "sin(R[1].x)" &&
                      latte_trig_expression(false, "R[1].x") == "cos(R[1].x)",
                  "trig turns off: radians form");
    latte_set_trig_turns_for_test(1);
    test::require(latte_trig_expression(true, "R[1].x") == "sin((R[1].x) / 0.1591549367)" &&
                      latte_trig_expression(false, "a + b") == "cos((a + b) / 0.1591549367)",
                  "trig turns on: Cemu form, operand parenthesised");
    test::require(std::abs(std::sin(0.25 / 0.1591549367) - 1.0) < 1e-6 &&
                      std::abs(std::cos(0.5 / 0.1591549367) + 1.0) < 1e-6,
                  "quarter turn -> sin 1, half turn -> cos -1");
    const auto ps = pixel_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};
    for (const auto& [opcode, expected] :
         std::array<std::pair<uint32_t, std::string_view>, 2>{{
             {0x6E, "sin((R[1].x) / 0.1591549367)"},
             {0x6F, "cos((R[1].x) / 0.1591549367)"},
         }}) {
        auto vs = conversion_vertex_program();
        put_word(vs, 20, (opcode << 7) | (1u << 4));
        bool ok = false;
        try {
            const auto result = translate_latte(LatteShaderInput{
                no_registers, vs, no_registers, ps, fs});
            ok = result.vertex_glsl.find(expected) != std::string::npos &&
                 result.vertex_spirv.front() == 0x07230203u;
        } catch (const std::exception&) {
        }
        test::require(ok, "trig turns: SIN/COS emit the turns form and compile");
    }
    latte_set_trig_turns_for_test(-1);
}

void test_sample_lz_translates() {
    const auto vs = vertex_program();
    auto ps = pixel_program();
    put_word(ps, 16, 0x13u);
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};

    bool supported = false;
    try {
        const auto result = translate_latte(LatteShaderInput{
            no_registers, vs, no_registers, ps, fs});
        supported =
            result.fragment_glsl.find("textureLod(tex0") != std::string::npos &&
            result.fragment_spirv.front() == 0x07230203u;
    } catch (const std::exception&) {
    }
    test::require(supported, "SAMPLE_LZ compiles to SPIR-V");
}

void test_sample_l_translates() {
    const auto vs = vertex_program();
    auto ps = pixel_program();
    put_word(ps, 16, 0x11u);
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};

    bool supported = false;
    try {
        const auto result = translate_latte(LatteShaderInput{
            no_registers, vs, no_registers, ps, fs});
        supported =
            result.fragment_glsl.find("textureLod(tex0") != std::string::npos &&
            result.fragment_glsl.find("R[0].w") != std::string::npos &&
            result.fragment_spirv.front() == 0x07230203u;
    } catch (const std::exception&) {
    }
    test::require(supported, "SAMPLE_L compiles to SPIR-V");
}

void test_get_gradients_v_translates() {
    const auto vs = vertex_program();
    auto ps = pixel_program();
    put_word(ps, 16, 0x00050008u); // GET_GRADIENTS_V from R5
    put_word(ps, 20, 0xF01D1001u); // destination R1, x/y/z/w selectors
    put_word(ps, 24, (1u << 23) | (2u << 26) | (3u << 29));
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};

    bool supported = false;
    try {
        const auto result = translate_latte(LatteShaderInput{
            no_registers, vs, no_registers, ps, fs});
        supported = result.fragment_glsl.find("dFdy(vec4(") !=
                        std::string::npos &&
                    result.fragment_spirv.front() == 0x07230203u;
    } catch (const std::exception&) {
    }
    test::require(supported, "GET_GRADIENTS_V compiles to SPIR-V");
}

void test_get_gradients_h_translates() {
    const auto vs = vertex_program();
    auto ps = pixel_program();
    put_word(ps, 16, 0x00050007u); // GET_GRADIENTS_H from R5
    put_word(ps, 20, 0xF01D1001u);
    put_word(ps, 24, (1u << 23) | (2u << 26) | (3u << 29));
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};

    bool supported = false;
    try {
        const auto result = translate_latte(LatteShaderInput{
            no_registers, vs, no_registers, ps, fs});
        supported = result.fragment_glsl.find("dFdx(vec4(") !=
                        std::string::npos &&
                    result.fragment_spirv.front() == 0x07230203u;
    } catch (const std::exception&) {
    }
    test::require(supported, "GET_GRADIENTS_H compiles to SPIR-V");
}

void test_get_texture_resinfo_translates() {
    const auto vs = vertex_program();
    auto ps = pixel_program();
    put_word(ps, 16, 0x00050304u); // GET_TEXTURE_RESINFO, resource 3, src R5
    put_word(ps, 20, (3u << 18) | (2u << 15) | (1u << 12) | 1u);
    put_word(ps, 24, 3u << 29); // mip level from R5.w
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};

    bool supported = false;
    try {
        const auto result = translate_latte(LatteShaderInput{
            no_registers, vs, no_registers, ps, fs});
        supported = result.fragment_glsl.find(
                        "textureQueryLevels(tex3)") != std::string::npos &&
                    result.fragment_glsl.find(
                        "textureSize(tex3, mip)") != std::string::npos &&
                    result.ps_sampler_slots == std::vector<uint32_t>{3} &&
                    result.fragment_spirv.front() == 0x07230203u;
    } catch (const std::exception&) {
    }
    test::require(supported, "GET_TEXTURE_RESINFO compiles to SPIR-V");
}

// TEX LD (opcode 3, tphd-gx2): texelFetch on the integer bits of src.xy, mip = src.w, clamped.
void test_tex_ld_translates() {
    const auto vs = vertex_program();
    auto ps = pixel_program();
    put_word(ps, 16, 0x00010203u); // LD, resource 2, src R1
    put_word(ps, 20, (3u << 18) | (2u << 15) | (1u << 12) | (0u << 9) | 4u); // dst R4.xyzw
    put_word(ps, 24, (2u << 15) | (0u << 20) | (1u << 23) | (2u << 26) | (3u << 29));
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};
    bool supported = false;
    try {
        const auto result = translate_latte(LatteShaderInput{
            no_registers, vs, no_registers, ps, fs});
        supported = result.fragment_glsl.find("texelFetch(tex2, ldCoord, ldMip)") != std::string::npos &&
                    result.fragment_glsl.find("floatBitsToInt(R[1].x), floatBitsToInt(R[1].y)") !=
                        std::string::npos &&
                    result.fragment_glsl.find("ldMip = clamp(floatBitsToInt(R[1].w)") != std::string::npos &&
                    result.ps_sampler_slots == std::vector<uint32_t>{2} &&
                    result.fragment_spirv.front() == 0x07230203u;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "tex ld test: %s\n", error.what());
    }
    test::require(supported, "TEX LD compiles to texelFetch");
    // the stage path (shader scan / stage cache) takes the same form
    const auto stage = nwii::runtime::translate_pixel_stage(ps);
    test::require(stage.glsl.find("texelFetch(tex2") != std::string::npos &&
                      stage.sampler_slots == std::vector<uint32_t>{2},
                  "TEX LD pixel stage");
    // a texel offset is refused (not modelled), never silently dropped
    auto off = ps;
    put_word(off, 24, (2u << 15) | 1u | (1u << 23) | (2u << 26) | (3u << 29));
    bool refused = false;
    try {
        (void)nwii::runtime::translate_pixel_stage(off);
    } catch (const std::exception& error) {
        refused = std::string(error.what()).find("texel offset") != std::string::npos;
    }
    test::require(refused, "TEX LD with an offset is refused");
}

void test_vertex_tex_ld_translates() {
    auto vs = nop_vertex_program();
    vs.resize(64);
    put_word(vs, 16, 6);
    put_word(vs, 20, cf_normal(0, 1, 1));
    put_word(vs, 24, 0);
    put_word(vs, 28, cf_normal(0, 0, 1, true));
    put_word(vs, 48, 0x00050103u); // LD, resource 1, src R5
    put_word(vs, 52, (3u << 18) | (2u << 15) | (1u << 12) | 1u);
    put_word(vs, 56, (1u << 15) | (0u << 20) | (1u << 23) | (4u << 29)); // mip = literal 0
    put_word(vs, 60, 0);
    const auto ps = pixel_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};
    bool supported = false;
    try {
        const auto result = translate_latte(LatteShaderInput{
            no_registers, vs, no_registers, ps, fs});
        supported = result.vertex_glsl.find("texelFetch(tex1, ldCoord, ldMip)") != std::string::npos &&
                    result.vertex_glsl.find("floatBitsToInt(0.0)") != std::string::npos &&
                    result.vs_sampler_slots == std::vector<uint32_t>{1} &&
                    result.vertex_spirv.front() == 0x07230203u;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "vertex tex ld test: %s\n", error.what());
    }
    test::require(supported, "vertex TEX LD compiles and records the texture slot");
}

void test_vertex_texture_resinfo_translates_and_binds_sampler() {
    auto vs = nop_vertex_program();
    vs.resize(64);
    put_word(vs, 16, 6);
    put_word(vs, 20, cf_normal(0, 1, 1));
    put_word(vs, 24, 0);
    put_word(vs, 28, cf_normal(0, 0, 1, true));
    put_word(vs, 48, 0x00050304u); // GET_TEXTURE_RESINFO, resource 3, R5
    put_word(vs, 52, (3u << 18) | (2u << 15) | (1u << 12) | 1u);
    put_word(vs, 56, 3u << 29); // mip level from R5.w
    put_word(vs, 60, 0);

    const auto ps = pixel_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};
    bool supported = false;
    try {
        const auto result = translate_latte(LatteShaderInput{
            no_registers, vs, no_registers, ps, fs});
        supported = result.vertex_glsl.find(
                        "textureQueryLevels(tex3)") != std::string::npos &&
                    result.vertex_glsl.find(
                        "layout(set=2, binding=0) uniform sampler2D tex3") !=
                        std::string::npos &&
                    result.vs_sampler_slots == std::vector<uint32_t>{3} &&
                    result.vertex_spirv.front() == 0x07230203u;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "vertex resinfo test: %s\n", error.what());
    }
    test::require(supported,
                  "vertex GET_TEXTURE_RESINFO compiles and records sampler");
}

void test_pixel_export_secondary_color_compiles() {
    const auto vs = vertex_program();
    auto ps = pixel_program();
    put_word(ps, 8, cf_export(0, 0, 1));
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};

    bool supported = false;
    try {
        const auto result = translate_latte(LatteShaderInput{
            no_registers, vs, no_registers, ps, fs});
        supported = result.fragment_glsl.find(
                        "layout(location=1) out vec4 outColor1") !=
                        std::string::npos &&
                    result.fragment_spirv.front() == 0x07230203u;
    } catch (const std::exception&) {
    }
    test::require(supported, "second pixel output compiles to SPIR-V");
}

void test_integer_kill_discards_fragment() {
    const auto vs = vertex_program();
    auto ps = conversion_vertex_program();
    put_word(ps, 8, cf_export(1, 0, 0));
    put_word(ps, 20, 0x46u << 7);
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};

    bool supported = false;
    try {
        const auto result = translate_latte(LatteShaderInput{
            no_registers, vs, no_registers, ps, fs});
        supported = result.fragment_glsl.find("discard") != std::string::npos &&
                    result.fragment_spirv.front() == 0x07230203u;
    } catch (const std::exception&) {
    }
    test::require(supported, "KILLE_INT compiles to fragment discard");
}

void test_float_kill_discards_matching_fragments() {
    const auto vs = vertex_program();
    auto ps = conversion_vertex_program();
    put_word(ps, 8, cf_export(1, 0, 0));
    put_word(ps, 20, 0x2Cu << 7);
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};
    const auto result = translate_latte(LatteShaderInput{
        no_registers, vs, no_registers, ps, fs});
    test::require(result.fragment_glsl.find(" == ") != std::string::npos &&
                      result.fragment_glsl.find("discard") != std::string::npos &&
                      result.fragment_spirv.front() == 0x07230203u,
                  "KILLE compares floating point values and discards");
}

void test_dx10_comparisons_and_integer_kill_translate() {
    const auto vs = vertex_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};
    for (const uint32_t opcode : {0x0Cu, 0x0Eu, 0x0Fu, 0x49u}) {
        auto ps = conversion_vertex_program();
        put_word(ps, 8, cf_export(1, 0, 0));
        put_word(ps, 20, opcode << 7);
        const auto result = translate_latte(LatteShaderInput{
            no_registers, vs, no_registers, ps, fs});
        test::require(!result.fragment_spirv.empty() &&
                          result.fragment_spirv.front() == 0x07230203u,
                      "comparison and kill instructions compile to SPIR-V");
        if (opcode == 0x49u) {
            test::require(result.fragment_glsl.find("!= floatBitsToInt") !=
                              std::string::npos &&
                              result.fragment_glsl.find("discard") !=
                                  std::string::npos,
                          "KILLNE_INT discards unequal integer values");
        }
    }
}

void test_uniform_block_source_records_compact_binding() {
    const auto vs = uniform_block_vertex_program();
    const auto ps = pixel_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};

    const auto result = translate_latte(LatteShaderInput{
        no_registers, vs, no_registers, ps, fs});
    test::require(
        result.vertex_uniform_blocks ==
                std::vector<LatteUniformBlockRef>{{3, 32}} &&
            result.vertex_glsl.find("b[0].x") != std::string::npos,
        "kcache sources map to compact uniform-block entries");
}

void test_kcache_rel_gate_indexes_the_window() {
    // MOV R1.x, KC0[2] with the relative bit (w0 bit 9) and index mode AR.x
    auto vs = uniform_block_vertex_program();
    put_word(vs, 16, alu_mov_word0(130, 0, true) | (1u << 9));
    const auto ps = pixel_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};
    nwii::runtime::latte_set_kcache_rel_for_test(0);
    const auto off = translate_latte(LatteShaderInput{no_registers, vs, no_registers, ps, fs});
    test::require(off.vertex_uniform_blocks == std::vector<LatteUniformBlockRef>{{3, 34}} &&
                      off.vertex_glsl.find("b[0].x") != std::string::npos,
                  "KCACHE_REL off: relative kcache read stays a fixed b[k]");
    nwii::runtime::latte_set_kcache_rel_for_test(1);
    const auto on = translate_latte(LatteShaderInput{no_registers, vs, no_registers, ps, fs});
    bool window = on.vertex_uniform_blocks.size() == nwii::runtime::kLatteKcacheRelWindow;
    for (uint32_t v = 0; window && v < nwii::runtime::kLatteKcacheRelWindow; ++v) {
        window = on.vertex_uniform_blocks[v] == LatteUniformBlockRef{3, 32 + v};
    }
    test::require(window, "KCACHE_REL on: the locked window is one contiguous ref run");
    test::require(on.vertex_glsl.find("b[0 + clamp(2 + int(AR.x), 0, 31)].x") != std::string::npos,
                  "KCACHE_REL on: AR-indexed block access");
    test::require(!on.vertex_spirv.empty() && on.vertex_spirv.front() == 0x07230203u,
                  "KCACHE_REL vertex shader compiles");
    // a non-relative read is unchanged with the gate on
    const auto plain = translate_latte(LatteShaderInput{
        no_registers, uniform_block_vertex_program(), no_registers, ps, fs});
    test::require(plain.vertex_uniform_blocks == std::vector<LatteUniformBlockRef>{{3, 32}},
                  "KCACHE_REL on: absolute kcache read keeps the compact ref");
    nwii::runtime::latte_set_kcache_rel_for_test(-1);
}

void test_execute_mask_control_flow_translates() {
    const auto vs = control_flow_vertex_program();
    const auto ps = pixel_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};

    const auto result = translate_latte(LatteShaderInput{
        no_registers, vs, no_registers, ps, fs});
    test::require(
        result.vertex_glsl.find(
            "execStack[execStackIndex++] = execActive") !=
                std::string::npos &&
            result.vertex_glsl.find("execActive = pred0_0") !=
                std::string::npos &&
            result.vertex_glsl.find("PV.x = alu0_0") ==
                std::string::npos &&
            result.vertex_glsl.find("execActive = !execActive") !=
                std::string::npos &&
            result.vertex_spirv.front() == 0x07230203u,
        "execute-mask PUSH, ELSE, and POP compile to SPIR-V");
}

void test_vertex_semantic_table_maps_semantic_to_gpr_plus_one() {
    const auto vs = vertex_program();
    const auto ps = pixel_program();
    const auto fs = fetch_program();
    std::array<uint32_t, 19> vs_registers{};
    vs_registers[16] = 2;
    vs_registers[17] = 5;
    vs_registers[18] = 0;
    const std::array<uint32_t, 1> no_pixel_registers{};

    const auto result = translate_latte(LatteShaderInput{
        vs_registers, vs, no_pixel_registers, ps, fs});

    test::require(result.vertex_glsl.find("R[2] = vec4(a0.x") !=
                      std::string::npos,
                  "semantic table index plus one selects the destination GPR");
}
void test_unmapped_fetch_semantics_are_ignored() {
    auto fs = fetch_program();
    fs.resize(48);
    put_word(fs, 4, cf_normal(2, 3, 2));
    put_word(fs, 32, 0x1C00A001u);
    put_word(fs, 36, 0x27961001u);
    put_word(fs, 40, 0x000A0000u);
    const auto vs = vertex_program();
    const auto ps = pixel_program();
    std::array<uint32_t, 18> vs_registers{};
    vs_registers[16] = 1;
    vs_registers[17] = 0;
    const std::array<uint32_t, 1> no_pixel_registers{};

    bool filtered = false;
    try {
        const auto result = translate_latte(LatteShaderInput{
            vs_registers, vs, no_pixel_registers, ps, fs});
        filtered = result.vertex_inputs.size() == 1 &&
                   result.vertex_inputs[0].semantic == 0 &&
                   result.vertex_glsl.find("a1") == std::string::npos;
    } catch (const std::exception&) {
    }
    test::require(filtered,
                  "fetch attributes absent from the VS semantic table are ignored");
}

void test_vertex_fetch_endian_modes_match_cemu() {
    using nwii::runtime::decode_latte_vertex_word;
    constexpr uint32_t guest_word = 0x3F800000;
    test::require(
        decode_latte_vertex_word(guest_word, 0) == 0x0000803F &&
            decode_latte_vertex_word(guest_word, 1) == 0x00003F80 &&
            decode_latte_vertex_word(guest_word, 2) == 0x3F800000,
        "vertex words honor Latte SWAP_NONE, SWAP_U16, and SWAP_U32");
}

// ---- latteops: opcodes/exports the title scan reported missing (synthetic words only).
// Semantics cross-checked against Cemu's Latte ISA tables / GLSL emitter and the
// AMD R600/R700 ISA documents; implementation is our own.
std::string pixel_glsl_for_alu(uint32_t w0, uint32_t w1, uint32_t export_type = 0,
                               uint32_t export_base = 0) {
    std::vector<uint8_t> ps(24);
    put_word(ps, 0, 2);
    put_word(ps, 4, (8u << 26) | 0x80000000u);
    put_word(ps, 8, cf_export(1, export_type, export_base));
    put_word(ps, 12, cf_export_word(true));
    put_word(ps, 16, w0);
    put_word(ps, 20, w1);
    return nwii::runtime::translate_pixel_stage(ps).glsl;
}
uint32_t alu_src(uint32_t sel) { return sel | (sel << 13) | 0x80000000u; }
bool has(const std::string& text, const char* needle) {
    return text.find(needle) != std::string::npos;
}

void test_mova_int_loads_address_register() {
    // the exact word pair shape that failed in a scan: src R0.x, op 0x18, no GPR write
    const auto glsl = pixel_glsl_for_alu(0x801f0000u, 0x00000c00u);
    test::require(has(glsl, "AR.x = float(clamp(floatBitsToInt(R[0].x), -256, 255))"),
                  "MOVA_INT converts the integer source into AR");
}

void test_kill_comparison_family() {
    struct Case { uint32_t op; const char* text; };
    for (const Case c : {Case{0x2D, "R[1].x > R[1].x"}, Case{0x2E, "R[1].x >= R[1].x"},
                         Case{0x2F, "R[1].x != R[1].x"},
                         Case{0x40, "floatBitsToUint(R[1].x) > floatBitsToUint(R[1].x)"},
                         Case{0x41, "floatBitsToUint(R[1].x) >= floatBitsToUint(R[1].x)"},
                         Case{0x47, "floatBitsToInt(R[1].x) > floatBitsToInt(R[1].x)"},
                         Case{0x48, "floatBitsToInt(R[1].x) >= floatBitsToInt(R[1].x)"}}) {
        const auto glsl = pixel_glsl_for_alu(alu_src(1), c.op << 7);
        test::require(has(glsl, (std::string("if (") + c.text + ") discard;").c_str()),
                      "KILLGT/GE/NE (float, uint, int) discard on the compare");
    }
}

void test_integer_logic_and_minmax_ops() {
    struct Case { uint32_t op; const char* text; };
    for (const Case c : {Case{0x31, "floatBitsToUint(R[1].x) | floatBitsToUint(R[1].x)"},
                         Case{0x32, "floatBitsToUint(R[1].x) ^ floatBitsToUint(R[1].x)"},
                         Case{0x35, "floatBitsToUint(R[1].x) - floatBitsToUint(R[1].x)"},
                         Case{0x36, "max(floatBitsToInt(R[1].x), floatBitsToInt(R[1].x))"},
                         Case{0x37, "min(floatBitsToInt(R[1].x), floatBitsToInt(R[1].x))"},
                         Case{0x38, "max(floatBitsToUint(R[1].x), floatBitsToUint(R[1].x))"},
                         Case{0x39, "min(floatBitsToUint(R[1].x), floatBitsToUint(R[1].x))"},
                         Case{0x74, "mulhi_i(floatBitsToInt(R[1].x)"},
                         Case{0x76, "mulhi_u(floatBitsToUint(R[1].x)"}}) {
        const auto glsl = pixel_glsl_for_alu(alu_src(1), (c.op << 7) | (1u << 4) | (1u << 21));
        test::require(has(glsl, c.text), "integer ALU opcode translates");
    }
    const auto not_glsl = pixel_glsl_for_alu(alu_src(1), (0x33u << 7) | (1u << 4) | (1u << 21));
    test::require(has(not_glsl, "~floatBitsToUint(R[1].x)"), "NOT_INT translates");
}

void test_scalar_log_and_clamped_recip_ops() {
    const auto write = (1u << 4) | (1u << 21);
    test::require(has(pixel_glsl_for_alu(alu_src(1), (0x63u << 7) | write), "log2(R[1].x)"),
                  "LOG_IEEE is log2");
    test::require(has(pixel_glsl_for_alu(alu_src(1), (0x68u << 7) | write),
                      "clamp(inversesqrt(R[1].x), -3.4028234e38, 3.4028234e38)"),
                  "RECIPSQRT_FF clamps to the largest finite float");
    test::require(has(pixel_glsl_for_alu(alu_src(1), (0x65u << 7) | write),
                      "clamp(1.0 / R[1].x, -3.4028234e38, 3.4028234e38)"),
                  "RECIP_FF clamps to the largest finite float");
    test::require(has(pixel_glsl_for_alu(alu_src(1), (0x66u << 7) | write), "(1.0 / R[1].x)") &&
                      !has(pixel_glsl_for_alu(alu_src(1), (0x66u << 7) | write), "3.4028234e38"),
                  "RECIP_IEEE stays an unclamped reciprocal");
}

void test_pixel_depth_export_type_zero_base_61() {
    const auto glsl = pixel_glsl_for_alu(alu_mov_word0(1, 0, true), alu_mov_word1(1, 0), 0, 61);
    test::require(has(glsl, "gl_FragDepth = R[1].x;"), "pixel export type 0 base 61 writes depth");
}

void test_vertex_point_size_position_export() {
    auto vs = dependent_group_vertex_program();
    put_word(vs, 8, cf_export(2, 1, 61));
    const auto glsl = nwii::runtime::translate_vertex_stage(vs, {}, {}).glsl;
    test::require(has(glsl, "gl_PointSize = R[2].x;"), "POS1 export drives point size");
}

void test_sample_lb_applies_bias() {
    auto ps = pixel_program();
    put_word(ps, 16, 0x12u);
    const auto plain = nwii::runtime::translate_pixel_stage(ps).glsl;
    test::require(has(plain, "texture(tex0, vec2(") && has(plain, ".w + 0"),
                  "SAMPLE_LB passes src.w as the LOD bias");
    put_word(ps, 20, 0xF00D1000u | (0x7Eu << 21));  // lod_bias field = -2 -> -0.25
    test::require(has(nwii::runtime::translate_pixel_stage(ps).glsl, ".w + -0.25"),
                  "SAMPLE_LB adds the signed 1.3.3 lod_bias field");
}

void test_sample_c_gate() {
    auto ps = pixel_program();
    put_word(ps, 16, 0x18u);
    unsetenv("NWIIU_TEX_SAMPLE_C");
    bool threw = false;
    try { nwii::runtime::translate_pixel_stage(ps); } catch (const std::exception&) { threw = true; }
    test::require(threw, "SAMPLE_C unsupported with the gate off");
    setenv("NWIIU_TEX_SAMPLE_C", "1", 1);
    const auto glsl = nwii::runtime::translate_pixel_stage(ps).glsl;
    test::require(has(glsl, "cmpd = texture(tex0, vec2(") && has(glsl, ".w <= cmpd ? 1.0 : 0.0"),
                  "SAMPLE_C compares src.w against the depth texel");
    unsetenv("NWIIU_TEX_SAMPLE_C");
}

// wwhd4 NWIIU_DEPTH_ARRAY: the cascaded shadow map is a 2D array of depth
// sampled with SAMPLE_C at (s, t, cascade); with the slot's array bit set
// (layer mask bit 16+slot) the compare reads the slice the shader selected.
void test_sample_c_on_array_slot() {
    auto ps = pixel_program();
    put_word(ps, 16, 0x18u);
    setenv("NWIIU_TEX_SAMPLE_C", "1", 1);
    nwii::runtime::latte_set_tex_array_for_test(1);
    const auto flat = nwii::runtime::translate_pixel_stage(ps, {}, 0u).glsl;
    test::require(has(flat, "uniform sampler2D tex0;") && has(flat, "cmpd = texture(tex0, vec2("),
                  "no array bit: flat compare (slice dropped, the old path)");
    const auto arr = nwii::runtime::translate_pixel_stage(ps, {}, 1u << 16).glsl;
    test::require(has(arr, "uniform sampler2DArray tex0;") &&
                      has(arr, "cmpd = texture(tex0, vec3(") &&
                      has(arr, ".w <= cmpd ? 1.0 : 0.0"),
                  "array bit: SAMPLE_C at (s, t, slice) against src.w");
    nwii::runtime::latte_set_tex_array_for_test(-1);
    unsetenv("NWIIU_TEX_SAMPLE_C");
}

void test_fetch4_gathers() {
    auto ps = pixel_program();
    put_word(ps, 16, 0x0Fu);
    const auto glsl = nwii::runtime::translate_pixel_stage(ps).glsl;
    test::require(has(glsl, "textureGather(tex0, vec2(0.0001) + vec2("),
                  "FETCH4 (TEX 0x0F) is a textureGather (NWIIU_FETCH4)");
}

void test_cube_slot_samples_as_array() {
    auto ps = pixel_program();
    put_word(ps, 16, 0x11u);  // SAMPLE_L from slot 0
    const auto cube = nwii::runtime::translate_pixel_stage(ps, {}, 1u).glsl;
    test::require(has(cube, "uniform sampler2DArray tex0;") &&
                      has(cube, "textureLod(tex0, vec3(") && has(cube, " - 1.0, floor("),
                  "cube slot is a sampler2DArray sampled at (s-1, t-1, face)");
    const auto flat = nwii::runtime::translate_pixel_stage(ps, {}, 0u).glsl;
    test::require(has(flat, "uniform sampler2D tex0;") && has(flat, "textureLod(tex0, vec2("),
                  "non-cube slot unchanged");
}

// wwhd2 NWIIU_TEX_ARRAY: 2D array slot (layer mask bit 16+slot) is a
// sampler2DArray sampled at (s, t, slice); gate off = today's GLSL.
void test_tex_array_slot_samples_as_array() {
    auto ps = pixel_program();
    put_word(ps, 16, 0x10u);  // SAMPLE from slot 0
    const auto off = nwii::runtime::translate_pixel_stage(ps, {}, 1u << 16).glsl;
    test::require(has(off, "uniform sampler2D tex0;") && has(off, "texture(tex0, vec2("),
                  "gate off: the array bit is ignored, flat 2D sample as before");
    nwii::runtime::latte_set_tex_array_for_test(1);
    const auto arr = nwii::runtime::translate_pixel_stage(ps, {}, 1u << 16).glsl;
    test::require(has(arr, "uniform sampler2DArray tex0;") && has(arr, "texture(tex0, vec3(") &&
                      !has(arr, " - 1.0, "),
                  "array slot: sampler2DArray at (s, t, slice), no cube offset");
    const auto cube = nwii::runtime::translate_pixel_stage(ps, {}, 1u).glsl;
    test::require(has(cube, "uniform sampler2DArray tex0;") && has(cube, " - 1.0, floor("),
                  "with the array gate the low bits are still cube slots");
    const auto flat = nwii::runtime::translate_pixel_stage(ps, {}, 0u).glsl;
    test::require(has(flat, "uniform sampler2D tex0;") && has(flat, "texture(tex0, vec2("),
                  "no bit: flat 2D");
    put_word(ps, 16, 0x03u);  // LD from slot 0
    const auto ld = nwii::runtime::translate_pixel_stage(ps, {}, 1u << 16).glsl;
    test::require(has(ld, "texelFetch(tex0, ivec3(ldCoord, floatBitsToInt(") &&
                      has(ld, "ldMip).xy - 1"),
                  "LD on an array slot fetches (x, y, slice)");
    put_word(ps, 16, 0x04u);  // GET_TEXTURE_RESINFO
    const auto info = nwii::runtime::translate_pixel_stage(ps, {}, 1u << 16).glsl;
    test::require(has(info, "ivec4 info = ivec4(textureSize(tex0, mip), levels);"),
                  "RESINFO on an array slot = (w, h, slices, levels)");
    nwii::runtime::latte_set_tex_array_for_test(-1);

    // the pure mask helpers
    using nwii::runtime::latte_layer_mask;
    const uint32_t dims[4] = {1u, 3u, 5u, 0u};
    const auto dim_of = [&](size_t s) { return s < 4 ? dims[s] : 0u; };
    test::require(latte_layer_mask(4, dim_of, true, false) == 0x2u,
                  "cube gate only: slot 1 cube bit, array slot ignored");
    test::require(latte_layer_mask(4, dim_of, true, true) == (0x2u | (1u << 18)),
                  "both gates: cube bit 1, array slot 2 -> bit 18");
    test::require(latte_layer_mask(4, dim_of, false, true) == (1u << 18),
                  "array gate only: no cube bits");
    const auto high = [](size_t s) { return s == 20 ? 3u : s == 17 ? 5u : 0u; };
    test::require(latte_layer_mask(32, high, true, false) == (1u << 20) &&
                      latte_layer_mask(32, high, true, true) == 0u,
                  "gate off keeps cube bits of every slot; with the array gate only slots 0-15");
    test::require(nwii::runtime::latte_layer_cube_bits(0x12345678u, false) == 0x12345678u &&
                      nwii::runtime::latte_layer_cube_bits(0x12345678u, true) == 0x5678u &&
                      nwii::runtime::latte_layer_array_bits(0x12345678u, true) == 0x1234u &&
                      nwii::runtime::latte_layer_array_bits(0x12345678u, false) == 0u,
                  "cube / array halves of the word");
}

// wwhd3 NWIIU_EXEC_STACK_FIT: `depth` nested ALU_PUSH_BEFORE clauses (one
// PRED_SET each, all on the same ALU word), `depth` POP 1, then one export.
std::vector<uint8_t> nested_push_program(uint32_t depth, bool pixel) {
    const uint32_t alu_addr = 2 * depth + 1;  // 64-bit units, after the CF words
    std::vector<uint8_t> bytes((alu_addr + 1) * 8);
    size_t at = 0;
    for (uint32_t i = 0; i < depth; ++i, at += 8) {
        put_word(bytes, at, alu_addr);
        put_word(bytes, at + 4, (9u << 26) | 0x80000000u);  // ALU_PUSH_BEFORE, 1 slot
    }
    for (uint32_t i = 0; i < depth; ++i, at += 8) {
        put_word(bytes, at, 0);
        put_word(bytes, at + 4, cf_normal(0, 0x0E, 1) | 1u);  // POP 1
    }
    put_word(bytes, at, pixel ? cf_export(0, 0, 0) : cf_export(0, 1, 60));
    put_word(bytes, at + 4, cf_export_word(true));
    put_word(bytes, alu_addr * 8, 248u | (1u << 13) | 0x80000000u);
    put_word(bytes, alu_addr * 8 + 4, (0x45u << 7) | (1u << 2) | (1u << 3));
    return bytes;
}

// wwhd4 NWIIU_RT_COMP_MAP: the pixel slot's GX2 component select is applied
// after SAMPLE / LD from the rsw uniform (render targets are bound unswizzled;
// WWHD's materials read the shadow mask with compSel 0x01020300, x <- G).
void test_rt_comp_map_gate() {
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};
    const auto vs = nested_push_program(3, false);
    auto ps = pixel_program();  // SAMPLE from resource 0
    nwii::runtime::latte_set_rt_comp_map_for_test(0);
    const auto off = translate_latte(LatteShaderInput{no_registers, vs, no_registers, ps, fs});
    nwii::runtime::latte_set_rt_comp_map_for_test(1);
    const auto on = translate_latte(LatteShaderInput{no_registers, vs, no_registers, ps, fs});
    put_word(ps, 16, 0x03u);  // LD from resource 0
    const auto ld = translate_latte(LatteShaderInput{no_registers, vs, no_registers, ps, fs});
    nwii::runtime::latte_set_rt_comp_map_for_test(-1);
    test::require(!has(off.fragment_glsl, "rsw") && !has(off.fragment_glsl, "latte_rsw"),
                  "gate off: no select uniform, no remap (old text)");
    test::require(has(on.fragment_glsl, "uvec4 rsw[4];") &&
                      has(on.fragment_glsl, "vec4 latte_rsw(vec4 t, uint m)") &&
                      has(on.fragment_glsl, "texel = latte_rsw(texel, rsw[0][0]);"),
                  "gate on: rsw uniform, helper, remap after SAMPLE");
    test::require(has(ld.fragment_glsl, "texelFetch(tex0") &&
                      has(ld.fragment_glsl, "texel = latte_rsw(texel, rsw[0][0]);"),
                  "gate on: LD results are remapped too");
    test::require(!has(on.vertex_glsl, "latte_rsw"), "vertex stage untouched");
    test::require(!on.fragment_spirv.empty() && on.fragment_spirv.front() == 0x07230203u &&
                      !ld.fragment_spirv.empty() && ld.fragment_spirv.front() == 0x07230203u,
                  "remapped shaders compile to SPIR-V");
    // the encoding the helper mirrors: the CPU decode's select (X in the top byte)
    uint8_t texel[4] = {10, 20, 30, 40};
    nwii::runtime::component_map_reference(0x01020300u, texel, 4, 255);
    test::require(texel[0] == 20 && texel[1] == 30 && texel[2] == 40 && texel[3] == 10,
                  "compSel 01020300 = (G, B, A, R)");
    uint8_t consts[4] = {10, 20, 30, 40};
    nwii::runtime::component_map_reference(0x00040506u, consts, 4, 255);
    test::require(consts[0] == 10 && consts[1] == 0 && consts[2] == 255 && consts[3] == 0,
                  "selector 4 = 0, 5 = one, 6 = 0");
    const std::string helper = nwii::runtime::latte_rt_comp_map_helper_text();
    test::require(has(helper, "s == 5u ? 1.0 : 0.0") && !has(helper, "float c[6]"),
                  "the GLSL helper: 5 = one, other selectors >= 4 = 0 (CPU decode), no local array");
}

void test_exec_stack_fit_gate() {
    using nwii::runtime::latte_exec_stack_size_for;
    test::require(latte_exec_stack_size_for(0, true) == 4 && latte_exec_stack_size_for(4, true) == 4 &&
                      latte_exec_stack_size_for(5, true) == 5 && latte_exec_stack_size_for(13, true) == 13 &&
                      latte_exec_stack_size_for(13, false) == 4,
                  "stack size = max(4, depth) with the gate, 4 without");
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};
    const auto deep_vs = nested_push_program(6, false);
    const auto deep_ps = nested_push_program(13, true);
    const auto flat_vs = nested_push_program(3, false);
    const auto flat_ps = nested_push_program(4, true);
    nwii::runtime::latte_set_exec_stack_fit_for_test(0);
    const auto deep_off = translate_latte(LatteShaderInput{no_registers, deep_vs, no_registers, deep_ps, fs});
    const auto flat_off = translate_latte(LatteShaderInput{no_registers, flat_vs, no_registers, flat_ps, fs});
    nwii::runtime::latte_set_exec_stack_fit_for_test(1);
    const auto deep_on = translate_latte(LatteShaderInput{no_registers, deep_vs, no_registers, deep_ps, fs});
    const auto flat_on = translate_latte(LatteShaderInput{no_registers, flat_vs, no_registers, flat_ps, fs});
    nwii::runtime::latte_set_exec_stack_fit_for_test(-1);
    // Upstream 203ec86 sizes the stack unconditionally; the gate only salts the
    // cache keys now (title lists harvested under it keep their keys).
    test::require(deep_off.vertex_glsl == deep_on.vertex_glsl &&
                      deep_off.fragment_glsl == deep_on.fragment_glsl,
                  "gate off: the same fitted stack as gate on (the gate is a key salt only)");
    test::require(has(deep_on.vertex_glsl, "bool execStack[6];") &&
                      has(deep_on.fragment_glsl, "bool execStack[13];") &&
                      !has(deep_on.vertex_glsl, "bool execStack[4];"),
                  "the stack holds the deepest nesting (6 VS, 13 PS)");
    test::require(!deep_on.vertex_spirv.empty() && deep_on.vertex_spirv.front() == 0x07230203u &&
                      !deep_on.fragment_spirv.empty() && deep_on.fragment_spirv.front() == 0x07230203u,
                  "fitted stacks compile to SPIR-V");
    // count the pushes the emitted code makes: equal to the declared size
    size_t pushes = 0;
    for (size_t at = 0; (at = deep_on.fragment_glsl.find("execStack[execStackIndex++]", at)) != std::string::npos; ++at) {
        ++pushes;
    }
    test::require(pushes == 13, "13 nested pushes emitted");
    test::require(flat_on.vertex_glsl == flat_off.vertex_glsl &&
                      flat_on.fragment_glsl == flat_off.fragment_glsl &&
                      has(flat_on.vertex_glsl, "bool execStack[4];") &&
                      has(flat_on.fragment_glsl, "bool execStack[4];"),
                  "depth <= 4: the old 4-entry declaration, byte-identical either way");
}

void test_program_extent_covers_trailing_fetch_clauses() {
    // CF0: TEX clause at 64-bit address 0x70 (byte 896), 1 fetch; CF1: export + end.
    std::vector<uint8_t> prog(40);
    put_word(prog, 0, 0x70);
    put_word(prog, 4, cf_normal(0x70, 1, 1));
    put_word(prog, 8, cf_export(0, 0, 0));
    put_word(prog, 12, cf_export_word(true));
    test::require(nwii::runtime::latte_program_extent(prog) == 896 + 16,
                  "extent includes the trailing TEX clause past the recorded size");
    bool truncated = false;
    try {
        nwii::runtime::translate_pixel_stage(prog);
    } catch (const std::exception& e) {
        truncated = has(e.what(), "truncated Latte pixel shader at byte 896");
    }
    test::require(truncated, "a program cut before its TEX clause reports truncation");
    prog.resize(896 + 16);
    put_word(prog, 896, 0x10u);
    put_word(prog, 900, 0xF00D1000u);
    put_word(prog, 904, 0x10800000u);
    test::require(nwii::runtime::latte_program_extent(prog) == 896 + 16 &&
                      !nwii::runtime::translate_pixel_stage(prog).spirv.empty(),
                  "extended program translates");
}

void test_pixel_output_mask_scans_exports() {
    // MRT pass: exports colour 0, 1 and 2 (end on the last)
    std::vector<uint8_t> prog(48);
    put_word(prog, 0, cf_export(0, 0, 0));
    put_word(prog, 4, cf_export_word(false));
    put_word(prog, 8, cf_export(1, 0, 1));
    put_word(prog, 12, cf_export_word(false));
    put_word(prog, 16, cf_export(2, 0, 2));
    put_word(prog, 20, cf_export_word(true));
    test::require(nwii::runtime::latte_pixel_output_mask(prog) == 0x7,
                  "export mask 0,1,2");
    // colour 0 only
    std::vector<uint8_t> single(16);
    put_word(single, 0, cf_export(0, 0, 0));
    put_word(single, 4, cf_export_word(true));
    test::require(nwii::runtime::latte_pixel_output_mask(single) == 0x1,
                  "export mask 0 only");
    // depth export (type 0 base 61) and a parameter export are not colours;
    // a colour export after the end word is ignored
    std::vector<uint8_t> other(32);
    put_word(other, 0, cf_export(0, 0, 61));
    put_word(other, 4, cf_export_word(false));
    put_word(other, 8, cf_export(1, 2, 3));
    put_word(other, 12, cf_export_word(true));
    put_word(other, 16, cf_export(2, 0, 5));
    put_word(other, 20, cf_export_word(true));
    test::require(nwii::runtime::latte_pixel_output_mask(other) == 0,
                  "depth, param exports and code after the end are not colours");
    test::require(nwii::runtime::latte_pixel_output_mask({}) == 0 &&
                      nwii::runtime::latte_pixel_output_mask(
                          std::span<const uint8_t>(single.data(), 6)) == 0,
                  "empty / truncated programs");
    std::vector<uint8_t> high(16);
    put_word(high, 0, cf_export(0, 0, 3));
    put_word(high, 4, cf_export_word(true));
    test::require(nwii::runtime::latte_pixel_output_mask(high) == 0x8,
                  "colour 3 only (hole below)");
}

void test_export_burst() {
    // one export CF with BURST_COUNT 2 at array base 2, GPR 4: colours 2,3,4
    std::vector<uint8_t> prog(16);
    put_word(prog, 0, cf_export(4, 0, 2));
    put_word(prog, 4, cf_export_word(true) | (2u << 17));
    test::require(nwii::runtime::latte_pixel_output_mask(prog, true) == 0x1C,
                  "burst export covers colours 2..4");
    test::require(nwii::runtime::latte_pixel_output_mask(prog, false) == 0x04,
                  "burst ignored when off");
    // the emitter (gate on in main) writes outColor2..4 from R[4..6]
    prog.resize(16);
    const auto glsl = nwii::runtime::translate_pixel_stage(prog).glsl;
    test::require(has(glsl, "outColor2 = vec4(R[4].x") &&
                      has(glsl, "outColor3 = vec4(R[5].x") &&
                      has(glsl, "outColor4 = vec4(R[6].x"),
                  "burst export emits consecutive colour/register pairs");
    // no burst bits: single export
    std::vector<uint8_t> single(16);
    put_word(single, 0, cf_export(1, 0, 0));
    put_word(single, 4, cf_export_word(true));
    const auto one = nwii::runtime::translate_pixel_stage(single).glsl;
    test::require(has(one, "outColor0 = vec4(R[1].x") && !has(one, "outColor1 = vec4(R[2]"),
                  "burst 0 is one export");
}

void test_spi_map_locations() {
    // SPI_VS_OUT_ID words as seen in the Color Splash 3D shaders
    std::vector<uint32_t> regs(52, 0);
    regs[3] = 2;
    regs[4] = 0x01000402u;
    regs[5] = 0x07060503u;
    int32_t loc[30];
    nwii::runtime::latte_vs_out_locations(regs, loc);
    const int32_t want[8] = {2, 4, 0, 1, 3, 5, 6, 7};
    for (int j = 0; j < 8; ++j) {
        test::require(loc[j] == want[j], "SPI_VS_OUT_ID byte j gives the location of param j");
    }
    test::require(loc[8] == -1 && loc[29] == -1, "params past the id words are unused");
    // unused (0xFF) and duplicate ids
    regs[3] = 1;
    regs[4] = 0xFF010101u;
    nwii::runtime::latte_vs_out_locations(regs, loc);
    test::require(loc[0] == 1 && loc[1] == -1 && loc[2] == -1 && loc[3] == -1,
                  "first holder keeps a duplicated id, 0xFF unused");
    // too-short register table: nothing mapped
    nwii::runtime::latte_vs_out_locations(std::span<const uint32_t>(regs.data(), 5), loc);
    test::require(loc[0] == -1, "short table maps nothing");
    // gate on: the vertex stage declares the permuted locations
    std::vector<uint32_t> r2(52, 0);
    r2[3] = 1;
    r2[4] = 0x00010002u;  // param0->2? ids: p0=2 p1=0 p2=1 p3=0 (dup)
    const auto glsl = nwii::runtime::translate_vertex_stage(
                          dot_vertex_program(), r2,
                          std::span<const nwii::runtime::LatteVertexInput>{})
                          .glsl;
    test::require(has(glsl, "layout(location=2) out vec4 v0;") &&
                      has(glsl, "layout(location=0) out vec4 v1;") &&
                      has(glsl, "layout(location=1) out vec4 v2;") &&
                      has(glsl, "\nvec4 v3;") &&
                      has(glsl, "layout(location=3) out vec4 vz3;") &&
                      has(glsl, "vz3 = vec4(0.0);") && !has(glsl, "out vec4 vz2;"),
                  "vertex stage remaps interpolant locations (NWIIU_SPI_MAP)");
}

void test_spi_map_pixel_inputs() {
    // PS inputs with compacted semantics 0,1,4,5 and a 0xFE entry (water shader)
    std::vector<uint32_t> regs(41, 0);
    regs[4] = 5;
    regs[5] = 0x100u;
    regs[6] = 0x101u;
    regs[7] = 0x104u;
    regs[8] = 0x105u;
    regs[9] = 0x2FEu;
    int32_t loc[30];
    uint32_t def[30];
    const uint32_t n = nwii::runtime::latte_ps_in_locations(regs, loc, def);
    test::require(n == 5 && loc[0] == 0 && loc[1] == 1 && loc[2] == 4 && loc[3] == 5 &&
                      loc[4] == -1 && def[4] == 2,
                  "PS input i maps to the location of its semantic");
    regs[5] = 0x104u;  // duplicate semantic 4: second holder is a constant
    nwii::runtime::latte_ps_in_locations(regs, loc, def);
    test::require(loc[0] == 4 && loc[2] == -1, "duplicate PS semantic maps once");
    std::vector<uint8_t> prog(16);
    put_word(prog, 0, cf_export(0, 0, 0));
    put_word(prog, 4, cf_export_word(true));
    regs[5] = 0x100u;
    const auto glsl = nwii::runtime::translate_pixel_stage(prog, regs).glsl;
    test::require(has(glsl, "layout(location=4) in vec4 v2;") &&
                      has(glsl, "R[2] = v2;") && !has(glsl, "in vec4 v4;") &&
                      has(glsl, "R[4] = vec4(1.0, 1.0, 1.0, 0.0);"),
                  "pixel stage declares semantic locations and defaults (NWIIU_SPI_MAP)");
    test::require(!has(glsl, "R[5] = "), "inputs past the entry count are not set");
    // front-face register (Color Splash water: FRONT_FACE_ENA, CHAN w, ADDR 6)
    regs[3] = (1u << 8) | (3u << 9) | (6u << 12);
    regs[2] = (1u << 8) | (2u << 10);
    const auto ff = nwii::runtime::translate_pixel_stage(prog, regs).glsl;
    test::require(has(ff, "R[6].w = gl_FrontFacing ? 1.0 : 0.0;") &&
                      has(ff, "R[2] = gl_FragCoord;"),
                  "front-face and position inputs land in their GPRs");
}

void test_shader_mask_slots() {
    uint8_t slot[8];
    nwii::runtime::latte_color_slot_map(0x000F000Fu, slot);
    test::require(slot[0] == 0 && slot[1] == 4, "mask 000F000F: export 1 goes to slot 4");
    nwii::runtime::latte_color_slot_map(0x000FFFFFu, slot);
    test::require(slot[0] == 0 && slot[4] == 4, "contiguous mask is identity");
    nwii::runtime::latte_color_slot_map(0, slot);
    test::require(slot[1] == 1 && slot[7] == 7, "zero mask is identity");
    nwii::runtime::latte_color_slot_map(0x00000F00u, slot);
    test::require(slot[0] == 2, "single enabled slot 2 takes export 0");
    // burst export base 0 count 2 (Color Splash lighting shader)
    std::vector<uint8_t> prog(16);
    put_word(prog, 0, cf_export(4, 0, 0));
    put_word(prog, 4, cf_export_word(true) | (1u << 17));
    nwii::runtime::latte_color_slot_map(0x000F000Fu, slot);
    test::require(nwii::runtime::latte_pixel_output_mask(prog, true, slot) == 0x11,
                  "exports 0,1 land on slots 0 and 4");
    test::require(nwii::runtime::latte_pixel_output_mask(prog, true) == 0x03,
                  "no slot map: identity");
    std::vector<uint32_t> regs(41, 0);
    regs[37] = 0x000F000Fu;
    const auto glsl = nwii::runtime::translate_pixel_stage(prog, regs).glsl;
    test::require(has(glsl, "outColor0 = vec4(R[4].x") && has(glsl, "outColor4 = vec4(R[5].x") &&
                      !has(glsl, "outColor1 = vec4(R[5]"),
                  "pixel stage writes the remapped colour slot (NWIIU_SHADER_MASK)");
}

void test_depth_view_translation_compiles() {
    const auto t = nwii::runtime::latte_depth_view_translation();
    test::require(!t.vertex_spirv.empty() && t.vertex_spirv[0] == 0x07230203u &&
                      !t.fragment_spirv.empty() && t.fragment_spirv[0] == 0x07230203u,
                  "depth view shaders compile to SPIR-V");
    test::require(t.ps_sampler_slots.size() == 1 && t.vertex_inputs.empty(),
                  "one sampler, no vertex inputs");
}

} // namespace

void test_discard_fragdepth_gate() {
    using nwii::runtime::latte_discard_fragdepth_glsl;
    using nwii::runtime::latte_set_discard_fragdepth_for_test;
    const std::string line = "  gl_FragDepth = gl_FragCoord.z;\n";
    latte_set_discard_fragdepth_for_test(0);
    test::require(latte_discard_fragdepth_glsl("  if (x) discard;\n", true).empty(),
                  "discard fragdepth off: nothing emitted");
    latte_set_discard_fragdepth_for_test(1);
    test::require(latte_discard_fragdepth_glsl("  R[0] = v0;\n", true) == line,
                  "alpha-tested shader gets explicit depth");
    test::require(latte_discard_fragdepth_glsl("  if (R[0].x > 0.0) discard;\n", false) == line,
                  "KILL shader gets explicit depth");
    test::require(latte_discard_fragdepth_glsl("  outColor0 = R[0];\n", false).empty(),
                  "shader that cannot discard keeps fixed-function depth (early-Z)");
    test::require(latte_discard_fragdepth_glsl("  gl_FragDepth = R[1].x;\n  discard;\n", true)
                      .empty(),
                  "shader exporting depth is left alone");
    // whole translation: the line sits in main() before the body and compiles
    const auto vs = vertex_program();
    const auto ps = pixel_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};
    const auto on = translate_latte(LatteShaderInput{no_registers, vs, no_registers, ps, fs});
    const auto at = on.fragment_glsl.find(line);
    test::require(at != std::string::npos && at > on.fragment_glsl.find("void main()") &&
                      at < on.fragment_glsl.find("if (!pass) discard;"),
                  "translated alpha-test PS writes gl_FragDepth before the body");
    test::require(!on.fragment_spirv.empty() && on.fragment_spirv.front() == 0x07230203u,
                  "discard-fragdepth pixel shader compiles");
    test::require(on.vertex_glsl.find("gl_FragDepth") == std::string::npos,
                  "vertex shader untouched");
    latte_set_discard_fragdepth_for_test(0);
    const auto off = translate_latte(LatteShaderInput{no_registers, vs, no_registers, ps, fs});
    test::require(off.fragment_glsl.find("gl_FragDepth") == std::string::npos,
                  "gate off: legacy pixel shader text");
    // mode 2: conservative redeclaration before main(), still compiles
    latte_set_discard_fragdepth_for_test(2);
    const auto less = translate_latte(LatteShaderInput{no_registers, vs, no_registers, ps, fs});
    const auto decl = less.fragment_glsl.find("layout(depth_less) out float gl_FragDepth;");
    test::require(decl != std::string::npos && decl < less.fragment_glsl.find("void main()") &&
                      less.fragment_glsl.find(line) != std::string::npos,
                  "mode 2 declares depth_less and keeps the write");
    test::require(!less.fragment_spirv.empty() && less.fragment_spirv != on.fragment_spirv,
                  "mode 2 compiles to different SPIR-V");
    test::require(nwii::runtime::latte_discard_fragdepth_declare("void main() {\n  o = v;\n}\n") ==
                      "void main() {\n  o = v;\n}\n",
                  "mode 2 leaves shaders without the injected write alone");
    latte_set_discard_fragdepth_for_test(1);
    test::require(on.fragment_glsl.find("depth_less") == std::string::npos, "mode 1 plain");
    // NWIIU_DISCARD_FRAGDEPTH_PS: only listed pixel shaders (content hash) get the write
    {
        using nwii::runtime::latte_ps_program_hash;
        using nwii::runtime::latte_set_discard_fragdepth_ps_for_test;
        const uint64_t h = latte_ps_program_hash(ps);
        test::require(h == latte_ps_program_hash(ps) && h != latte_ps_program_hash(vs),
                      "ps hash stable and content-based");
        char hex[17];
        std::snprintf(hex, sizeof hex, "%016llX", static_cast<unsigned long long>(h));
        latte_set_discard_fragdepth_ps_for_test((std::string("0123456789abcdef,") + hex).c_str());
        test::require(latte_discard_fragdepth_glsl("  discard;\n", true, h) == line,
                      "listed PS (upper-case hex in list) gets the write");
        test::require(latte_discard_fragdepth_glsl("  discard;\n", true, h ^ 1).empty(),
                      "unlisted PS keeps fixed-function depth");
        const auto listed = translate_latte(LatteShaderInput{no_registers, vs, no_registers, ps, fs});
        test::require(listed.fragment_glsl.find(line) != std::string::npos,
                      "translation of the listed PS writes depth");
        latte_set_discard_fragdepth_ps_for_test("0123456789abcdef");
        const auto other = translate_latte(LatteShaderInput{no_registers, vs, no_registers, ps, fs});
        test::require(other.fragment_glsl.find("gl_FragDepth") == std::string::npos,
                      "translation of an unlisted PS is untouched");
        latte_set_discard_fragdepth_ps_for_test(nullptr);
        test::require(latte_discard_fragdepth_glsl("  discard;\n", true, h ^ 1) == line,
                      "no list: every discarding PS");
    }
    latte_set_discard_fragdepth_for_test(-1);
}

void test_alpha_fold_gate_guards_the_discard() {
    using nwii::runtime::latte_set_alpha_fold_for_test;
    latte_set_alpha_fold_for_test(1);
    const auto on = nwii::runtime::latte_alpha_test_glsl();
    test::require(on.find("kLatteAlphaTest && at.x > 0.5") != std::string::npos,
                  "alpha fold: block guarded by the spec constant");
    latte_set_alpha_fold_for_test(0);
    const auto off = nwii::runtime::latte_alpha_test_glsl();
    test::require(off.find("kLatteAlphaTest") == std::string::npos &&
                      off.find("if (at.x > 0.5)") != std::string::npos,
                  "alpha fold off: legacy text");
    latte_set_alpha_fold_for_test(-1);
    test::require(nwii::runtime::alpha_test_folds(false, 1, 6) &&
                      nwii::runtime::alpha_test_folds(true, 0, 6) &&
                      nwii::runtime::alpha_test_folds(true, 1, 7) &&
                      !nwii::runtime::alpha_test_folds(true, 1, 6),
                  "alpha_test_folds: off / disabled / ALWAYS fold, GEQUAL does not");
}

void test_alpha_test_gate_adds_uniform_and_discard() {
    // NWIIU_ALPHA_TEST=1 is set before the first translation (main), so every
    // pixel shader here carries the alpha-test uniform + discard.
    test::require(nwii::runtime::latte_alpha_test_enabled(),
                  "alpha-test gate reads NWIIU_ALPHA_TEST");
    const auto vs = vertex_program();
    const auto ps = pixel_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};
    const auto result = translate_latte(LatteShaderInput{
        no_registers, vs, no_registers, ps, fs});
    const auto& glsl = result.fragment_glsl;
    test::require(glsl.find("vec4 at; };") != std::string::npos,
                  "alpha test: trailing at vector ends the PsRegs block");
    test::require(glsl.find("if (!pass) discard;") != std::string::npos &&
                      glsl.find("outColor0.a") != std::string::npos,
                  "alpha test: failing pass discards on colour 0 alpha");
    const auto funcs = nwii::runtime::latte_alpha_test_glsl();
    for (const char* op : {"aa < rf", "aa == rf", "aa <= rf", "aa > rf",
                           "aa != rf", "aa >= rf", "f == 7"}) {
        test::require(funcs.find(op) != std::string::npos,
                      "alpha test: all compare functions are emitted");
    }
    test::require(!result.fragment_spirv.empty() &&
                      result.fragment_spirv.front() == 0x07230203u,
                  "alpha-test pixel shader compiles");
}

void test_mul_nonieee_gate() {
    const auto ps = fetch4_pixel_program();
    const auto fs = fetch_program();
    const std::array<uint32_t, 1> no_registers{};
    const auto has = [](const std::string& text, const char* needle) {
        return text.find(needle) != std::string::npos;
    };
    const auto mul = arithmetic_vertex_program();
    const auto dot = dot_vertex_program();
    auto dot_ieee = dot_vertex_program();
    for (uint32_t channel = 0; channel < 4; ++channel) {
        put_word(dot_ieee, 44 + channel * 8,
                 alu_dot_word1(channel, channel == 0) | (1u << 7));
        put_word(dot_ieee, 76 + channel * 8,
                 alu_dot_word1(channel, channel == 1) | (1u << 7));
    }
    nwii::runtime::latte_set_mul_nonieee_for_test(0);
    const auto off_mul = translate_latte(LatteShaderInput{
        no_registers, mul, no_registers, ps, fs});
    test::require(has(off_mul.vertex_glsl, "R[1].y * c[0].y") &&
                      !has(off_mul.vertex_glsl, "latte_mul0"),
                  "gate off: MUL stays a plain product, no helper");
    nwii::runtime::latte_set_mul_nonieee_for_test(1);
    const auto on_mul = translate_latte(LatteShaderInput{
        no_registers, mul, no_registers, ps, fs});
    test::require(has(on_mul.vertex_glsl, "latte_mul0(R[1].y, c[0].y)") &&
                      has(on_mul.vertex_glsl, "float latte_mul0(float a, float b)") &&
                      on_mul.vertex_spirv.front() == 0x07230203u,
                  "gate on: MUL (0x01) calls the legacy helper and compiles");
    test::require(has(on_mul.vertex_glsl, "latte_mul0(R[1].w, c[0].w) + 1.0"),
                  "gate on: MULADD (0x10) uses the legacy product");
    test::require(has(on_mul.vertex_glsl, "R[1].x + c[0].x") &&
                      has(on_mul.vertex_glsl, "R[1].z > c[0].z"),
                  "gate on: ADD / SETGT untouched");
    const auto on_dot = translate_latte(LatteShaderInput{
        no_registers, dot, no_registers, ps, fs});
    test::require(has(on_dot.vertex_glsl, "latte_mul0("),
                  "gate on: DOT4 (0x50) uses the legacy product");
    const auto on_dot_ieee = translate_latte(LatteShaderInput{
        no_registers, dot_ieee, no_registers, ps, fs});
    test::require(!has(on_dot_ieee.vertex_glsl, "latte_mul0(R"),
                  "gate on: DOT4_IEEE (0x51) stays IEEE");
    // MUL_IEEE (0x02) and MULADD_IEEE (0x14) keep IEEE products
    auto ieee = arithmetic_vertex_program();
    put_word(ieee, 44, (0x02u << 7) | (1u << 4) | (1u << 29));
    put_word(ieee, 60, 249u | (0x14u << 13) | (1u << 4) | (3u << 29));
    const auto on_ieee = translate_latte(LatteShaderInput{
        no_registers, ieee, no_registers, ps, fs});
    test::require(has(on_ieee.vertex_glsl, "R[1].y * c[0].y") &&
                      has(on_ieee.vertex_glsl, "R[1].w * c[0].w + 1.0") &&
                      !has(on_ieee.vertex_glsl, "latte_mul0(R"),
                  "gate on: MUL_IEEE / MULADD_IEEE unchanged");
    nwii::runtime::latte_set_mul_nonieee_for_test(-1);
}

void test_ps_debug_in_gate() {
    const auto ps = fetch4_pixel_program();
    const auto fs = fetch_program();
    const auto vs = dot_vertex_program();
    const std::array<uint32_t, 1> no_registers{};
    const auto has = [](const std::string& text, const char* needle) {
        return text.find(needle) != std::string::npos;
    };
    nwii::runtime::latte_set_ps_debug_in_for_test(-1);
    const auto off = translate_latte(LatteShaderInput{no_registers, vs, no_registers, ps, fs});
    test::require(!has(off.fragment_glsl, "nwiiuDebugIn"),
                  "ps debug off: fragment shader untouched");
    nwii::runtime::latte_set_ps_debug_in_for_test(2);
    const auto on = translate_latte(LatteShaderInput{no_registers, vs, no_registers, ps, fs});
    const auto& g = on.fragment_glsl;
    const size_t capture = g.find("vec4 nwiiuDebugIn = R[2];");
    const size_t first_alu = g.find("float alu");
    const size_t first_tex = g.find("vec4 texel");
    const size_t first_body = std::min(first_alu, first_tex);
    const size_t override_at = g.rfind("outColor0 = any(isnan(nwiiuDebugIn))");
    test::require(capture != std::string::npos && override_at != std::string::npos,
                  "ps debug on: input captured and colour 0 overridden");
    test::require(first_body == std::string::npos || capture < first_body,
                  "ps debug on: the input is captured before the shader body runs");
    test::require(g.find("outColor0 = ") < override_at && g.rfind("outColor0 = ") == override_at,
                  "ps debug on: the shader's own export stays, the override is the last colour-0 write");
    test::require(has(g, "vec4(1.0, 0.0, 1.0, 1.0)") && has(g, "vec4(1.0, 1.0, 0.0, 1.0)") &&
                      on.fragment_spirv.front() == 0x07230203u,
                  "ps debug on: NaN magenta / inf yellow markers and the shader compiles");
    test::require(on.vertex_glsl == off.vertex_glsl,
                  "ps debug on: vertex shader untouched");
    test::require(nwii::runtime::latte_ps_debug_in_glsl(5).find("NWIIU_PS_DEBUG_IN=5") !=
                      std::string::npos,
                  "ps debug glsl names the register");
    nwii::runtime::latte_set_ps_debug_in_for_test(-2);
}

void test_pos_invariant_gate() {
    const auto ps = fetch4_pixel_program();
    const auto fs = fetch_program();
    const auto vs = dot_vertex_program();
    const std::array<uint32_t, 1> no_registers{};
    nwii::runtime::latte_set_pos_invariant_for_test(0);
    const auto off = translate_latte(LatteShaderInput{no_registers, vs, no_registers, ps, fs});
    test::require(off.vertex_glsl.find("invariant gl_Position;") == std::string::npos,
                  "pos invariant off: no invariant declaration");
    nwii::runtime::latte_set_pos_invariant_for_test(1);
    const auto on = translate_latte(LatteShaderInput{no_registers, vs, no_registers, ps, fs});
    test::require(on.vertex_glsl.find("invariant gl_Position;") != std::string::npos &&
                      on.vertex_spirv.front() == 0x07230203u,
                  "pos invariant on: vertex declares invariant gl_Position and still compiles");
    test::require(on.fragment_glsl.find("invariant") == std::string::npos,
                  "pos invariant on: fragment shader untouched");
    nwii::runtime::latte_set_pos_invariant_for_test(-1);
}

int main() {
    test_fetch_rates_mark_instance_inputs();
    setenv("NWIIU_ALPHA_TEST", "1", 1);
    setenv("NWIIU_EXPORT_BURST", "1", 1);
    setenv("NWIIU_SPI_MAP", "1", 1);
    setenv("NWIIU_CUBE", "1", 1);
    setenv("NWIIU_FETCH4", "1", 1);
    setenv("NWIIU_SHADER_MASK", "1", 1);
    test_mova_int_loads_address_register();
    test_kill_comparison_family();
    test_integer_logic_and_minmax_ops();
    test_scalar_log_and_clamped_recip_ops();
    test_pixel_depth_export_type_zero_base_61();
    test_vertex_point_size_position_export();
    test_sample_lb_applies_bias();
    test_sample_c_gate();
    test_sample_c_on_array_slot();
    test_program_extent_covers_trailing_fetch_clauses();
    test_pixel_output_mask_scans_exports();
    test_depth_view_translation_compiles();
    test_exec_stack_fit_gate();
    test_rt_comp_map_gate();
    test_discard_fragdepth_gate();
    test_alpha_fold_gate_guards_the_discard();
    test_kcache_rel_gate_indexes_the_window();
    {
        const auto t = nwii::runtime::latte_depth_bits_view_translation();
        test::require(!t.fragment_spirv.empty() && t.fragment_spirv[0] == 0x07230203u &&
                          t.fragment_glsl.find("floatBitsToUint") != std::string::npos &&
                          t.ps_sampler_slots.size() == 1,
                      "depth bits view compiles");
    }
    test_export_burst();
    test_spi_map_locations();
    test_cube_slot_samples_as_array();
    test_tex_array_slot_samples_as_array();
    test_fetch4_gathers();
    test_shader_mask_slots();
    test_spi_map_pixel_inputs();
    test_tex_destination_swizzle_selects_written_channels();
    test_tex_destination_constants_emit_zero_and_one();
    test_tex_inside_pushed_region_is_exec_guarded();
    test_exec_mask_stack_tracks_nested_pushes();
    test_tex_identity_swizzle_writes_all_channels();
    test_reached_mov_sample_pipeline_translates_to_spirv();
    test_reached_literal_and_dot4_forms_translate();
    test_dot4_ieee_translates();
    test_mul_nonieee_gate();
    test_ps_debug_in_gate();
    test_pos_invariant_gate();
    test_cube_reduction_translates();
    test_reached_alu_nop_continues_to_program_end();
    test_reached_title_arithmetic_and_fetch4_translate();
    test_reached_integer_alu_forms_translate();
    test_alu_group_commits_after_all_lanes_execute();
    test_transcendental_alu_output_uses_previous_scalar();
    test_reciprocal_square_root_translates();
    test_uniform_block_source_records_compact_binding();
    test_reached_title_alu_frontier_translates();
    test_trig_turns_gate();
    test_sample_lz_translates();
    test_sample_l_translates();
    test_get_gradients_v_translates();
    test_get_gradients_h_translates();
    test_get_texture_resinfo_translates();
    test_vertex_texture_resinfo_translates_and_binds_sampler();
    test_tex_ld_translates();
    test_vertex_tex_ld_translates();
    test_pixel_export_secondary_color_compiles();
    test_integer_kill_discards_fragment();
    test_float_kill_discards_matching_fragments();
    test_dx10_comparisons_and_integer_kill_translate();
    test_execute_mask_control_flow_translates();
    test_vertex_semantic_table_maps_semantic_to_gpr_plus_one();
    test_unmapped_fetch_semantics_are_ignored();
    test_vertex_fetch_endian_modes_match_cemu();
    test_alpha_test_gate_adds_uniform_and_discard();
}

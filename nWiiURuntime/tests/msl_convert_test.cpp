// SPIR-V -> MSL conversion, SDL_GPU Metal binding remap and MSL cache key /
// disk cache. Synthetic hand-written shaders only.
#include "runtime/msl_convert.h"
#include "test_support.h"

#include <shaderc/shaderc.hpp>

#include <cstdio>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace {
using namespace nwii::runtime::msl;

std::vector<uint32_t> compile(const char* glsl, shaderc_shader_kind kind) {
    shaderc::Compiler c;
    shaderc::CompileOptions o;
    o.SetTargetEnvironment(shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_0);
    const auto r = c.CompileGlslToSpv(glsl, kind, "t", o);
    test::require(r.GetCompilationStatus() == shaderc_compilation_status_success,
                  "glsl compiles");
    return {r.cbegin(), r.cend()};
}

const char* kVs = R"(#version 450
layout(location=0) in vec4 a0;
layout(location=0) out vec4 v0;
layout(std140, set=1, binding=0) uniform VsRegs { vec4 c[4]; };
void main() { v0 = a0 * c[1]; gl_Position = c[0] + a0; })";

const char* kPs = R"(#version 450
layout(location=0) in vec4 v0;
layout(location=0) out vec4 outColor;
layout(std140, set=3, binding=0) uniform PsRegs { vec4 c[4]; };
layout(set=2, binding=0) uniform sampler2D tex0;
layout(set=2, binding=1) uniform sampler2D tex1;
void main() { outColor = texture(tex0, v0.xy) * texture(tex1, v0.zw) * c[2]; })";

bool has(const std::string& s, const char* needle) {
    return s.find(needle) != std::string::npos;
}

std::string hex64_for_test(uint64_t v) {
    char b[17];
    std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(v));
    return b;
}

// Synthetic vertex MSL with a register file and constant indices (not a validated fingerprint).
const std::string kRegsPrefix =
    "vertex main0_out main0(main0_in in [[stage_in]])\n{\n"
    "    spvUnsafeArray<float4, 128> R;\n"
    "    for (int i = 0; i < 128; i++)\n"
    "    {\n"
    "        R[i] = float4(0.0);\n"
    "    }\n";
const std::string kRegsVs = kRegsPrefix + "    R[3] = in.a0;\n    out.gl_Position = R[3];\n";
const std::string kSkipVs = kRegsPrefix + "    R[4] = in.a1;\n    out.gl_Position = R[4];\n";
}  // namespace

int main() {
    // Real-wrapper tests read process-wide statics on first use: set the env first.
    setenv("NWIIU_MSL_SCALAR_REGS", "1", 1);
    setenv("NWIIU_MSL_SCALAR_REGS_SKIP", hex64_for_test(msl_source_hash(kSkipVs)).c_str(), 1);
    // backend selection
    test::require(parse_backend(nullptr) == Backend::vulkan, "default vulkan");
    test::require(parse_backend("vulkan") == Backend::vulkan, "vulkan");
    test::require(parse_backend("metal") == Backend::metal, "metal");
    test::require(parse_backend("bogus") == Backend::vulkan, "unknown -> vulkan");

    // binding remap table
    const auto vt = binding_table(Stage::vertex, 0);
    test::require(vt.size() == 1 && vt[0].set == 1 && vt[0].binding == 0 &&
                      vt[0].uniform_buffer && vt[0].msl_buffer == 0,
                  "vertex ubo set1/0 -> buffer(0)");
    const auto pt = binding_table(Stage::fragment, 2);
    test::require(pt.size() == 3, "fragment table size");
    test::require(pt[0].set == 3 && pt[0].uniform_buffer && pt[0].msl_buffer == 0,
                  "fragment ubo set3/0 -> buffer(0)");
    test::require(pt[2].set == 2 && pt[2].binding == 1 && !pt[2].uniform_buffer &&
                      pt[2].msl_texture == 1 && pt[2].msl_sampler == 1,
                  "sampler 1 -> texture(1)/sampler(1)");

    // conversion
    const auto vs = compile(kVs, shaderc_glsl_vertex_shader);
    const auto ps = compile(kPs, shaderc_glsl_fragment_shader);
    const auto vmsl = spirv_to_msl(vs, Stage::vertex, 0);
    test::require(has(vmsl, "vertex main0"), "vertex entry main0");
    test::require(has(vmsl, "[[buffer(0)]]"), "vertex ubo buffer(0)");
    test::require(has(vmsl, "[[attribute(0)]]"), "vertex attribute(0)");
    const auto pmsl = spirv_to_msl(ps, Stage::fragment, 2);
    test::require(has(pmsl, "fragment main0"), "fragment entry main0");
    test::require(has(pmsl, "[[buffer(0)]]"), "fragment ubo buffer(0)");
    test::require(has(pmsl, "[[texture(0)]]") && has(pmsl, "[[texture(1)]]"),
                  "fragment textures 0,1");
    test::require(has(pmsl, "[[sampler(0)]]") && has(pmsl, "[[sampler(1)]]"),
                  "fragment samplers 0,1");
    const auto late_depth = with_incoming_fragment_depth(pmsl);
    test::require(has(late_depth, "cardPosition [[position]]") &&
                      has(late_depth, "cardDepth [[depth(any)]]") &&
                      has(late_depth, "out.cardDepth = in.cardPosition.z;") &&
                      has(late_depth, "out.outColor ="),
                  "incoming depth preserves the fragment's color output and bindings");
    test::require(with_incoming_fragment_depth(late_depth) == late_depth &&
                      with_incoming_fragment_depth(vmsl) == vmsl,
                  "explicit depth is added once to supported fragment entry points");
    const auto tolerant_card = with_incoming_fragment_depth(pmsl, true);
    test::require(has(tolerant_card, "min(card_z, 16u)") &&
                      has(tolerant_card, "cardDepth [[depth(any)]]") &&
                      has(tolerant_card, "out.outColor =") &&
                      with_incoming_fragment_depth(tolerant_card, true) == tolerant_card,
                  "the LEQUAL card depth export tolerates pre-pass rounding once");
    constexpr std::string_view paper_fragment =
        "float4 outColor4 [[color(4)]];\n"
        "out.gl_FragDepth = gl_FragCoord.z;\n";
    const auto biased = bias_paper_fragment_depth(std::string{paper_fragment});
    test::require(has(biased, "min(paper_depth_bits, 16u)") &&
                      has(biased, "outColor4 [[color(4)]]") &&
                      bias_paper_fragment_depth(biased) == biased,
                  "paper color pass biases the incoming depth once");
    test::require(bias_paper_fragment_depth(late_depth) == late_depth &&
                      bias_paper_fragment_depth("out.gl_FragDepth = gl_FragCoord.z;") ==
                          "out.gl_FragDepth = gl_FragCoord.z;",
                  "depth tolerance leaves the TV card and single-target passes alone");
    bool threw = false;
    try { spirv_to_msl({1, 2, 3}, Stage::vertex, 0); } catch (const std::exception&) { threw = true; }
    test::require(threw, "garbage SPIR-V throws");

    // cache key separation
    const auto k = cache_key(vs, Stage::vertex, 0);
    test::require(k == cache_key(vs, Stage::vertex, 0), "key stable");
    test::require(k != cache_key(vs, Stage::fragment, 0), "key differs by stage");
    test::require(k != cache_key(vs, Stage::vertex, 1), "key differs by sampler count");
    test::require(k != cache_key(ps, Stage::vertex, 0), "key differs by spirv");
    test::require(k != cache_key(vs, Stage::vertex, 0, Backend::vulkan),
                  "key differs by backend");
    test::require(k.rfind("metal-", 0) == 0, "key tagged with backend");

    // disk cache
    const auto dir = std::filesystem::temp_directory_path() / "nwiiu_msl_test";
    std::filesystem::remove_all(dir);
    test::require(!load_cached(dir, k).has_value(), "miss on empty dir");
    test::require(store_cached(dir, k, vmsl), "store");
    const auto got = load_cached(dir, k);
    test::require(got && *got == vmsl, "roundtrip");
    // corruption -> miss
    {
        const auto path = dir / "msl" / (k + ".nwmsl");
        std::fstream f(path, std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(-1, std::ios::end);
        f.put('X');
    }
    test::require(!load_cached(dir, k).has_value(), "corrupt entry is a miss");
    // convert_cached repairs and then hits
    test::require(convert_cached(dir, vs, Stage::vertex, 0) == vmsl, "convert_cached");
    test::require(load_cached(dir, k).has_value(), "repaired");
    test::require(convert_cached({}, ps, Stage::fragment, 2) == pmsl, "no-dir convert");
    // csshaderlist R: the Metal cold salt only appends a comment line
    {
        std::string text = vmsl;
        apply_cold_salt(text, nullptr);
        test::require(text == vmsl, "no salt: text unchanged");
        apply_cold_salt(text, "");
        test::require(text == vmsl, "empty salt: text unchanged");
        apply_cold_salt(text, "r1");
        test::require(text.size() > vmsl.size() && text.compare(0, vmsl.size(), vmsl) == 0 &&
                          text.find("// nwiiu-metal-cold r1\n") == vmsl.size() + 1,
                      "salt appended as a trailing comment");
        test::require(load_cached(dir, k).has_value() && *load_cached(dir, k) == vmsl,
                      "salt never reaches the msl/ disk cache");
    }
    // csshaderlist S3: optimizer result cache. The optimizer runs only on an MSL
    // miss; the key is the pre-optimizer SPIR-V + optimizer salt (never the plain key).
    {
        static int calls = 0;
        const OptimizeFn fake = [](const std::vector<uint32_t>& in) {
            ++calls;
            return in;  // identity: the MSL equals the plain conversion
        };
        const auto ok = opt_cache_key(ps, Stage::fragment, 2);
        test::require(ok != cache_key(ps, Stage::fragment, 2),
                      "opt key differs from the plain key (optimizer flag salts)");
        test::require(ok == opt_cache_key(ps, Stage::fragment, 2), "opt key stable");
        test::require(ok != opt_cache_key(vs, Stage::fragment, 2), "opt key follows the spirv");
        bool ran = false;
        const auto a = convert_cached_optimized(dir, ps, Stage::fragment, 2, true, fake, &ran);
        test::require(ran && calls == 1 && a == pmsl, "miss: optimizer runs, MSL stored");
        const auto b = convert_cached_optimized(dir, ps, Stage::fragment, 2, true, fake, &ran);
        test::require(!ran && calls == 1 && b == a, "hit: optimizer skipped");
        test::require(load_cached(dir, ok).has_value(), "stored under the opt key");
        convert_cached_optimized({}, ps, Stage::fragment, 2, true, fake, &ran);
        test::require(ran && calls == 2, "no dir: optimizer runs every time");
    }
    std::filesystem::remove_all(dir);
    // invariant gl_Position survives into the MSL position attribute.
    {
        const auto inv = compile("#version 450\ninvariant gl_Position;\nlayout(location=0) in vec4 a0;\n"
                                 "void main() { gl_Position = a0 * 2.0; }",
                                 shaderc_vertex_shader);
        const auto text = spirv_to_msl(inv, Stage::vertex, 0);
        test::require(text.find("invariant") != std::string::npos,
                      "invariant gl_Position -> MSL invariant position");
    }
    // NWIIU_MSL_SAFE_MATH prologue: prefix only when enabled, text otherwise untouched.
    test::require(with_safe_math(vmsl, false) == vmsl, "safe math off: unchanged");
    const auto safe = with_safe_math(vmsl, true);
    test::require(safe.rfind(kSafeMathPrologue, 0) == 0 && safe.size() == vmsl.size() + std::string(kSafeMathPrologue).size() &&
                      safe.find("math_mode(safe)") != std::string::npos &&
                      safe.find("contract(off)") != std::string::npos,
                  "safe math prologue prefixed");
    // pmharden: env value parsing (unset/empty/"0.." = off, leading 2 = vertex only, anything else = all stages)
    test::require(parse_pos_invariant_mode(nullptr) == 0 && parse_pos_invariant_mode("") == 0 &&
                      parse_pos_invariant_mode("0") == 0 && parse_pos_invariant_mode("02") == 0,
                  "pos invariant parse: off values");
    test::require(parse_pos_invariant_mode("1") == 1 && parse_pos_invariant_mode("yes") == 1 &&
                      parse_pos_invariant_mode("3") == 1 && parse_pos_invariant_mode("-2") == 1,
                  "pos invariant parse: other values = all stages");
    test::require(parse_pos_invariant_mode("2") == 2 && parse_pos_invariant_mode("2x") == 2,
                  "pos invariant parse: 2 = vertex stage only");
    // default-off = legacy: no stage is invariant
    for (Stage st : {Stage::vertex, Stage::fragment})
        test::require(!invariant_fp_math_for(parse_pos_invariant_mode(nullptr), st), "default off");
    // NWIIU_POS_INVARIANT modes: 2 = vertex stage only, 1 = every stage, 0 = none.
    test::require(!invariant_fp_math_for(0, Stage::vertex) && !invariant_fp_math_for(0, Stage::fragment),
                  "pos invariant 0");
    test::require(invariant_fp_math_for(1, Stage::vertex) && invariant_fp_math_for(1, Stage::fragment),
                  "pos invariant 1 all stages");
    test::require(invariant_fp_math_for(2, Stage::vertex) && !invariant_fp_math_for(2, Stage::fragment),
                  "pos invariant 2 vertex only");
    // pm-silhouette on Metal: a discarding PS that writes gl_FragDepth keeps the
    // [[depth(any)]] output for a pipeline with a depth target, and drops it
    // (frag_depth=false) for one without (Metal rejects that pipeline).
    {
        const auto fd = compile("#version 450\nlayout(location=0) in vec4 v0;\n"
                                "layout(location=0) out vec4 o;\n"
                                "void main() { if (v0.w < 0.5) discard; o = v0;\n"
                                "  gl_FragDepth = gl_FragCoord.z; }",
                                shaderc_glsl_fragment_shader);
        const auto with_depth = spirv_to_msl(fd, Stage::fragment, 0);
        const auto no_depth = spirv_to_msl(fd, Stage::fragment, 0, false);
        test::require(has(with_depth, "[[depth("), "frag depth kept with a depth target");
        test::require(!has(no_depth, "[[depth("), "frag depth dropped without a depth target");
        test::require(has(no_depth, "discard_fragment"), "discard kept");
        test::require(cache_key(fd, Stage::fragment, 0) !=
                          cache_key(fd, Stage::fragment, 0, Backend::metal, false),
                      "key differs by frag depth");
        test::require(cache_key(vs, Stage::vertex, 0) ==
                          cache_key(vs, Stage::vertex, 0, Backend::metal, true),
                      "default frag_depth=true keeps legacy keys");
    }
    // narrowing: injected FragCoord.z write detected; a native depth export is not.
    {
        const auto inj = compile("#version 450\nlayout(location=0) in vec4 v0;\n"
                                 "layout(location=0) out vec4 o;\nvec4 R[4];\n"
                                 "void main() { gl_FragDepth = gl_FragCoord.z; R[1] = v0;\n"
                                 "  if (v0.w < 0.5) discard; o = R[1]; }",
                                 shaderc_glsl_fragment_shader);
        const auto native = compile("#version 450\nlayout(location=0) in vec4 v0;\n"
                                    "layout(location=0) out vec4 o;\nvec4 R[4];\n"
                                    "void main() { R[2] = v0; o = v0; gl_FragDepth = R[2].z; }",
                                    shaderc_glsl_fragment_shader);
        const auto mixed = compile("#version 450\nlayout(location=0) in vec4 v0;\n"
                                   "layout(location=0) out vec4 o;\n"
                                   "void main() { gl_FragDepth = gl_FragCoord.z; o = v0;\n"
                                   "  if (v0.x > 0.5) gl_FragDepth = v0.y; }",
                                   shaderc_glsl_fragment_shader);
        const auto coord_x = compile("#version 450\nlayout(location=0) out vec4 o;\n"
                                     "void main() { gl_FragDepth = gl_FragCoord.x; o = vec4(1.0); }",
                                     shaderc_glsl_fragment_shader);
        test::require(fragdepth_is_fragcoord_z_only(inj), "injected write detected");
        test::require(!fragdepth_is_fragcoord_z_only(native), "native export not injected");
        test::require(!fragdepth_is_fragcoord_z_only(mixed), "mixed writes not injected");
        test::require(!fragdepth_is_fragcoord_z_only(coord_x), "FragCoord.x is not z");
        test::require(!fragdepth_is_fragcoord_z_only(ps), "no depth write");
        test::require(!fragdepth_is_fragcoord_z_only({1, 2, 3}), "garbage");
        // rule table: no target -> drop; native -> keep; injected -> EQUAL/LEQUAL only
        test::require(!keep_frag_depth(false, false, true, 3), "no target drops native");
        test::require(!keep_frag_depth(false, true, true, 3), "no target drops injected");
        test::require(keep_frag_depth(true, false, false, 1), "native kept always");
        test::require(keep_frag_depth(true, true, true, 3), "injected kept for LEQUAL");
        test::require(keep_frag_depth(true, true, true, 2), "injected kept for EQUAL");
        test::require(!keep_frag_depth(true, true, true, 1), "injected dropped for LESS");
        test::require(!keep_frag_depth(true, true, true, 7), "injected dropped for ALWAYS");
        test::require(!keep_frag_depth(true, true, false, 3), "injected dropped, test off");
        test::require(keep_frag_depth(true, true, true, 3, false, false), "write off kept by default");
        test::require(!keep_frag_depth(true, true, true, 3, false, true), "need_write drops write off");
        test::require(keep_frag_depth(true, true, true, 3, true, true), "need_write keeps write on");
        test::require(keep_frag_depth(true, false, true, 1, false, true), "need_write leaves native");
        test::require(!keep_frag_depth(true, true, true, 3, true, false, false, 1),
                      "need_color drops a colour-masked pre-pass");
        test::require(keep_frag_depth(true, true, true, 3, true, false, true, 1),
                      "need_color keeps the colour pass");
        test::require(keep_frag_depth(true, true, true, 3, true, false, false, 2) &&
                          !keep_frag_depth(true, true, true, 3, true, false, true, 2),
                      "color mode 2 keeps only the colour-masked pre-pass");
        test::require(keep_frag_depth(true, true, true, 3, true, false, false, 0),
                      "colour mask ignored without need_color");
    }
    // Vulkan + Metal narrowing: strip the injected write from the SPIR-V.
    {
        const auto inj = compile("#version 450\nlayout(location=0) in vec4 v0;\n"
                                 "layout(location=0) out vec4 o;\n"
                                 "void main() { gl_FragDepth = gl_FragCoord.z;\n"
                                 "  if (v0.w < 0.5) discard; o = v0; }",
                                 shaderc_glsl_fragment_shader);
        const auto out = strip_injected_fragdepth(inj);
        test::require(out.size() < inj.size(), "stripped is smaller");
        test::require(!fragdepth_is_fragcoord_z_only(out), "no depth write left");
        bool depth_word = false;  // no BuiltIn FragDepth decoration / DepthReplacing left
        for (size_t i = 5; i < out.size(); i += out[i] >> 16) {
            const uint32_t op = out[i] & 0xFFFFu, n = out[i] >> 16;
            if (n == 0) break;
            if (op == 71 && n >= 4 && out[i + 2] == 11 && out[i + 3] == 22) depth_word = true;
            if (op == 16 && n >= 3 && out[i + 2] == 12) depth_word = true;
        }
        test::require(!depth_word, "FragDepth decoration and DepthReplacing removed");
        const auto text = spirv_to_msl(out, Stage::fragment, 0);  // parses = valid enough
        test::require(!has(text, "[[depth(") && has(text, "discard_fragment") &&
                          has(text, "fragment main0"),
                      "stripped shader converts, discard kept, no depth");
        // shaders without the injected write are returned unchanged
        test::require(strip_injected_fragdepth(ps) == ps, "no-depth shader unchanged");
        const auto native = compile("#version 450\nlayout(location=0) in vec4 v0;\n"
                                    "layout(location=0) out vec4 o;\n"
                                    "void main() { o = v0; gl_FragDepth = v0.z; }",
                                    shaderc_glsl_fragment_shader);
        test::require(strip_injected_fragdepth(native) == native, "native export unchanged");
    }
    // NWIIU_ALPHA_FOLD: the alpha-test spec constant folds to OpConstantFalse.
    {
        const auto at = compile("#version 450\nlayout(location=0) in vec4 v0;\n"
                                "layout(location=0) out vec4 o;\n"
                                "layout(constant_id = 7) const bool kLatteAlphaTest = true;\n"
                                "void main() { o = v0; if (kLatteAlphaTest && v0.w < 0.5) discard; }",
                                shaderc_glsl_fragment_shader);
        const auto count = [](const std::vector<uint32_t>& w, uint32_t opcode) {
            int c = 0;
            for (size_t i = 5; i < w.size() && (w[i] >> 16) != 0; i += w[i] >> 16)
                c += (w[i] & 0xFFFFu) == opcode;
            return c;
        };
        test::require(count(at, 48) == 1, "spec constant true present");
        const auto off = fold_alpha_test_off(at, 7);
        test::require(count(off, 48) == 0 && count(off, 42) >= 1, "folded to OpConstantFalse");
        test::require(off.size() == at.size() - 4, "SpecId decoration removed");
        test::require(fold_alpha_test_off(at, 3) == at, "other spec id: unchanged");
        const auto on = fold_alpha_test(at, true, 7);
        test::require(count(on, 48) == 0 && count(on, 41) >= 1, "folded to OpConstantTrue");
        test::require(!has(spirv_to_msl(on, Stage::fragment, 0), "function_constant"),
                      "on-folded shader has no function constant (Metal needs none)");
        test::require(fold_alpha_test_off(ps, 7) == ps, "no spec constant: unchanged");
        const auto text = spirv_to_msl(off, Stage::fragment, 0);
        test::require(has(text, "fragment main0") && !has(text, "function_constant"),
                      "folded shader converts without a function constant");
    }
    {   // csgpu NWIIU_MSL_SCALAR_REGS: generic register-array scalarization
        const std::string init =
            "    spvUnsafeArray<float4, 128> R;\n"
            "    for (int i = 0; i < 128; i++)\n"
            "    {\n"
            "        R[i] = float4(0.0);\n"
            "    }\n";
        const std::string head = "fragment main0_out main0(main0_in in [[stage_in]])\n{\n";
        const auto basic = scalarize_registers(
            head + init + "    R[0] = in.v0;\n    R[5].x = R[0].y * 2.0;\n"
                          "    float4 outR[2]; outR[1] = R[5]; float R_1 = R[5].x;\n");
        test::require(basic.has_value(), "constant indices scalarize");
        test::require(has(*basic, "float4 guest_r0 = float4(0.0);") &&
                          has(*basic, "float4 guest_r5 = float4(0.0);") &&
                          !has(*basic, "guest_r1 ") && !has(*basic, "spvUnsafeArray<float4, 128> R"),
                      "referenced registers only, array gone");
        test::require(has(*basic, "guest_r5.x = guest_r0.y * 2.0;"), "uses renamed");
        test::require(has(*basic, "outR[1] = guest_r5;") && has(*basic, "float R_1 = guest_r5.x;"),
                      "other identifiers untouched");
        test::require(!scalarize_registers(head + init + "    int j = 3; R[j] = in.v0;\n"),
                      "dynamic index keeps the source");
        test::require(!scalarize_registers(head + init + "    foo(R);\n"), "whole-array use keeps it");
        test::require(!scalarize_registers(head + init + "    R[128] = in.v0;\n"), "out of range");
        test::require(!scalarize_registers(head + "    float4 x = in.v0;\n"), "no register file");
        test::require(!scalarize_registers("float R(float x) { return x; }\n" + head + init +
                                           "    R[0] = in.v0;\n"),
                      "R before the declaration keeps it");
        test::require(!scalarize_registers(head + init + "    R[0] = in.v0;\n" + init),
                      "two register files keep it");
        // end to end on the translator's pattern: GLSL R[128] + init loop -> MSL -> rewrite
        const auto spv = compile(R"(#version 450
layout(location=0) in vec4 v0;
layout(location=0) out vec4 outColor0;
layout(std140, set=3, binding=0) uniform PsRegs { vec4 c[4]; };
void main() {
  vec4 R[128]; vec4 PV=vec4(0.0); float PS=0.0;
  for (int i = 0; i < 128; ++i) R[i] = vec4(0.0);
  R[0] = v0;
  R[3].xy = R[0].xy * c[1].xy;
  outColor0 = R[3] + R[7];
})", shaderc_glsl_fragment_shader);
        const auto msl = spirv_to_msl(spv, Stage::fragment, 0);
        test::require(has(msl, "spvUnsafeArray<float4, 128> R;"), "translator pattern in MSL");
        const auto out = scalarize_registers(msl);
        test::require(out.has_value() && has(*out, "guest_r0") && has(*out, "guest_r3") &&
                          has(*out, "guest_r7") && !has(*out, " R["),
                      "SPIRV-Cross output scalarizes");
    }
    {   // csgpu scalar-regs bisect filter: list parsing + decisions
        const auto l = parse_hash_list("0xDEADBEEF, 00ff:1234567890abcdef zz  12g 7\n");
        test::require(l.size() == 4 && l[0] == 0xdeadbeefull && l[1] == 0xffull &&
                          l[2] == 0x1234567890abcdefull && l[3] == 7ull,
                      "hash list: hex, 0x, separators, bad tokens dropped");
        test::require(parse_hash_list("").empty() && parse_hash_list(" , ").empty(), "empty list");
        auto none = parse_scalar_regs_filter(nullptr, nullptr, nullptr);
        test::require(scalar_regs_allowed(none, 1) && scalar_regs_allowed(none, 99), "no filter = all");
        auto only = parse_scalar_regs_filter("a,b", nullptr, nullptr);
        test::require(scalar_regs_allowed(only, 0xa) && !scalar_regs_allowed(only, 0xc), "only");
        auto skip = parse_scalar_regs_filter(nullptr, "a", nullptr);
        test::require(!scalar_regs_allowed(skip, 0xa) && scalar_regs_allowed(skip, 0xb), "skip");
        auto both = parse_scalar_regs_filter("a,b", "b", nullptr);
        test::require(scalar_regs_allowed(both, 0xa) && !scalar_regs_allowed(both, 0xb), "skip wins");
        auto onlyBad = parse_scalar_regs_filter("zz", nullptr, nullptr);
        test::require(!scalar_regs_allowed(onlyBad, 0xa), "only set but nothing parsed = nothing");
        auto sl = parse_scalar_regs_filter(nullptr, nullptr, "1/3");
        test::require(sl.slice_k == 3 && scalar_regs_allowed(sl, 4) && !scalar_regs_allowed(sl, 3) &&
                          !scalar_regs_allowed(sl, 5),
                      "slice n/k");
        test::require(parse_scalar_regs_filter(nullptr, nullptr, "3/3").slice_k == 0 &&
                          parse_scalar_regs_filter(nullptr, nullptr, "x").slice_k == 0 &&
                          parse_scalar_regs_filter(nullptr, nullptr, "1/0").slice_k == 0,
                      "bad slice ignored");
        test::require(msl_source_hash("a") != msl_source_hash("b") &&
                          msl_source_hash("a") == msl_source_hash("a"),
                      "source hash");
    }
    {   // required list: the known-bad array shader gets the rewrite with the switch off
        const uint64_t bad = kScalarRegsRequired[0];
        const auto none = parse_scalar_regs_filter(nullptr, nullptr, nullptr);
        test::require(scalar_regs_required(bad) && !scalar_regs_required(bad + 1), "required list");
        test::require(scalar_regs_apply(false, none, bad), "required: rewritten with switch off");
        test::require(!scalar_regs_apply(false, none, bad + 1), "others stay (default off)");
        test::require(scalar_regs_apply(true, none, bad + 1), "switch on rewrites others");
        test::require(!scalar_regs_apply(false, parse_scalar_regs_filter(nullptr, "3fee200a68d2f678", nullptr), bad),
                      "SKIP turns a required one off (A/B)");
        test::require(!scalar_regs_apply(true, parse_scalar_regs_filter("1", nullptr, nullptr), bad),
                      "ONLY narrows");
        // synthetic shader with the same structure (front-face partial write, exec stack,
        // partial component writes through R) rewrites to scalars with the same text semantics
        const std::string init =
            "    spvUnsafeArray<float4, 128> R;\n"
            "    for (int i = 0; i < 128; i++)\n"
            "    {\n"
            "        R[i] = float4(0.0);\n"
            "    }\n";
        const auto out = scalarize_registers(
            "fragment main0_out main0(main0_in in [[stage_in]], bool gl_FrontFacing [[front_facing]])\n{\n" +
            init + "    R[8].w = float(gl_FrontFacing);\n    spvUnsafeArray<bool, 4> execStack;\n"
                   "    execStack[0] = true;\n    R[8].x = 1.0;\n    R[127].w = R[8].x + R[8].w;\n"
                   "    out.outColor0 = float4(R[8].x, R[8].y, R[8].z, R[8].w);\n");
        test::require(out.has_value() && has(*out, "guest_r8.w = float(gl_FrontFacing);") &&
                          has(*out, "float4 guest_r127 = float4(0.0);") &&
                          has(*out, "execStack[0] = true;") && !has(*out, "R["),
                      "synthetic front-face/exec-stack shader scalarizes, other arrays untouched");
    }
    {   // review-shader: the Metal cold salt (NWIIU_METAL_COLD_SALT, every cold rig run) is the LAST
        // text pass. Before, the salt went first, so the register rewrite hashed the salted text: the
        // required list, ONLY/SKIP/SLICE and override files never matched in a salted run.
        const std::string init =
            "    spvUnsafeArray<float4, 128> R;\n"
            "    for (int i = 0; i < 128; i++)\n"
            "    {\n"
            "        R[i] = float4(0.0);\n"
            "    }\n";
        const std::string src = "fragment main0_out main0(main0_in in [[stage_in]])\n{\n" + init +
                                "    R[2] = in.v0;\n    out.c = R[2];\n}\n";
        char hex[17];
        std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(msl_source_hash(src)));
        const std::string comment = "\n// nwiiu-metal-cold run-7\n";
        const auto none = parse_scalar_regs_filter(nullptr, nullptr, nullptr);
        const auto only = parse_scalar_regs_filter(hex, nullptr, nullptr);
        const auto salted = metal_text_passes(src, true, only, "run-7", "ps");
        test::require(has(salted, "guest_r2") && !has(salted, " R["),
                      "salted run: ONLY (hash of the unsalted text) still selects the shader");
        test::require(salted.size() > comment.size() &&
                          salted.compare(salted.size() - comment.size(), comment.size(), comment) == 0,
                      "salt comment is the last pass");
        test::require(metal_text_passes(src, true, only, nullptr, "ps") + comment == salted,
                      "salted text = unsalted result + the comment (same compiled code)");
        test::require(metal_text_passes(src, true, parse_scalar_regs_filter(nullptr, hex, nullptr), "run-7", "ps") ==
                          src + comment,
                      "salted run: SKIP by hash still turns the rewrite off");
        test::require(metal_text_passes(src, false, none, "run-7", "ps") == src + comment,
                      "switch off, not required: only the salt");
        test::require(metal_text_passes(src, false, none, nullptr, "ps") == src, "nothing on: text unchanged");
        test::require(metal_text_passes(src, true, none, "", "ps") == metal_text_passes(src, true, none, nullptr, "ps"),
                      "empty salt = no salt");
    }
    {   // pm33: upstream cdbad00 terrain shadow bias (synthetic MSL, no game shader)
        const std::string init =
            "    spvUnsafeArray<float4, 128> R;\n"
            "    for (int i = 0; i < 128; i++)\n"
            "    {\n"
            "        R[i] = float4(0.0);\n"
            "    }\n";
        const std::string g = "fragment main0_out main0(main0_in in [[stage_in]])\n{\n" + init +
                              "    R[1] = tex10.gather(tex10Smplr, in.v0.xy, int2(0), component::x);\n"
                              "    R[2] = tex11.gather(tex11Smplr, in.v0.zw, int2(0), component::x);\n"
                              "    float4 s = tex11.gather(tex11Smplr, R[1].xy, int2(0), component::x);\n"
                              "    out.c = R[1] + R[2] + s;\n}\n";
        const std::string tol = " + float4(0.00025)";
        const auto count = [](const std::string& s, const std::string& n) {
            size_t c = 0;
            for (size_t p = s.find(n); p != std::string::npos; p = s.find(n, p + n.size())) ++c;
            return c;
        };
        const auto strip = [&](std::string s) {
            for (size_t p = s.find(tol); p != std::string::npos; p = s.find(tol)) s.erase(p, tol.size());
            return s;
        };
        const auto biased = bias_terrain_shadow_gathers(g);
        test::require(count(biased, tol + ";") == 3 && count(biased, tol) == 3,
                      "terrain bias: every tex10/tex11 gather statement gets the tolerance once");
        test::require(has(biased, "component::x) + float4(0.00025);\n    R[2]") && strip(biased) == g,
                      "terrain bias: inserted before the statement's ';', nothing else changes");
        const std::string only10 = "    R[1] = tex10.gather(tex10Smplr, in.v0.xy);\n";
        test::require(bias_terrain_shadow_gathers(only10) == only10,
                      "terrain bias: no tex11 gather (not a terrain shadow fragment) -> unchanged");
        test::require(bias_terrain_shadow_gathers("x = tex11.gather(a, b)") == "x = tex11.gather(a, b)",
                      "terrain bias: an unterminated gather is left alone");
        test::require(color_splash_terrain_shadow_fragment(0x3fee200a68d2f678ull) &&
                          color_splash_terrain_shadow_fragment(0xffe798699a7eceecull) &&
                          color_splash_terrain_shadow_fragment(0x049e5a7fd58aea8eull) &&
                          !color_splash_terrain_shadow_fragment(0) &&
                          !color_splash_terrain_shadow_fragment(msl_source_hash(g)),
                      "terrain list: the 16 upstream hashes only");
        // the required register-rewrite shader is also a terrain fragment: the ordering below matters
        test::require(scalar_regs_required(0x3fee200a68d2f678ull) &&
                          color_splash_terrain_shadow_fragment(0x3fee200a68d2f678ull),
                      "3fee200a68d2f678 is in both the required list and the terrain list");
        const auto scal = scalarize_registers(g);
        test::require(scal.has_value() && bias_terrain_shadow_gathers(*scal) ==
                                              *scalarize_registers(bias_terrain_shadow_gathers(g)),
                      "bias and register rewrite commute: bias-after == upstream's bias-first text");

        char hex[17];
        std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(msl_source_hash(g)));
        const auto none = parse_scalar_regs_filter(nullptr, nullptr, nullptr);
        const auto only = parse_scalar_regs_filter(hex, nullptr, nullptr);
        const auto skip = parse_scalar_regs_filter(nullptr, hex, nullptr);
        const uint64_t gh = msl_source_hash(g);
        const auto is_g = [gh](uint64_t h) { return h == gh; };
        const auto never = [](uint64_t) { return false; };
        const auto both = metal_text_passes_with(g, true, only, nullptr, "ps", false, is_g);
        test::require(has(both, "guest_r2") && !has(both, " R[") && count(both, tol) == 3 &&
                          both == bias_terrain_shadow_gathers(*scal),
                      "terrain fragment: ONLY by the hash of the unbiased text still selects the "
                      "register rewrite, and the bias is applied too");
        test::require(metal_text_passes_with(g, true, skip, nullptr, "ps", false, is_g) == biased,
                      "terrain fragment: SKIP by the unbiased hash keeps the array form, bias kept");
        test::require(metal_text_passes_with(g, false, none, nullptr, "ps", false, is_g) == biased,
                      "terrain fragment, rewrite off and not required: bias only");
        test::require(metal_text_passes_with(g, true, only, nullptr, "ps", false, never) == *scal,
                      "not a terrain fragment: register rewrite only");
        test::require(metal_text_passes_with(g, true, only, nullptr, "vs", false, is_g) == *scal,
                      "vertex stage: never biased");
        const auto salted = metal_text_passes_with(g, true, only, "run-9", "ps", false, is_g);
        test::require(salted == both + "\n// nwiiu-metal-cold run-9\n",
                      "salted terrain fragment = unsalted result + the comment (salt still last)");
        test::require(metal_text_passes(g, true, only, nullptr, "ps") == *scal,
                      "real list: a synthetic shader is never a terrain fragment");
    }
    {   // vertex register path order: exact-fingerprint specialization first, generic rewrite second
        int spec_calls = 0, scal_calls = 0;
        const RegsRewriter spec_ok = [&](std::string_view s) -> std::optional<std::string> {
            ++spec_calls; return std::string(s) + "/spec"; };
        const RegsRewriter spec_no = [&](std::string_view) -> std::optional<std::string> {
            ++spec_calls; return std::nullopt; };
        const RegsRewriter scal_ok = [&](std::string_view s) -> std::optional<std::string> {
            ++scal_calls; return std::string(s) + "/scal"; };
        const RegsRewriter scal_no = [&](std::string_view) -> std::optional<std::string> {
            ++scal_calls; return std::nullopt; };
        VertexRegsPath path = VertexRegsPath::array;
        // switch on (specialization + scalar both available): the validated path wins, the
        // generic rewrite never sees (and never changes) the text
        auto out = prepare_vertex_registers_with("vs", true, true, true, spec_ok, scal_ok, &path);
        test::require(out && *out == "vs/spec" && path == VertexRegsPath::specialized &&
                          spec_calls == 1 && scal_calls == 0,
                      "validated vertex shader: specialization first, scalar rewrite not run");
        // specialization does not match (text changed / other shader): generic rewrite
        spec_calls = scal_calls = 0;
        out = prepare_vertex_registers_with("vs", true, true, true, spec_no, scal_ok, &path);
        test::require(out && *out == "vs/scal" && path == VertexRegsPath::scalar &&
                          spec_calls == 1 && scal_calls == 1,
                      "specialization miss falls back to the scalar rewrite");
        // switch STATIC_VS_REGS off, or hash not validated: specialization is never tried
        spec_calls = scal_calls = 0;
        out = prepare_vertex_registers_with("vs", false, true, true, spec_ok, scal_ok, &path);
        test::require(out && *out == "vs/scal" && path == VertexRegsPath::scalar && spec_calls == 0,
                      "STATIC_VS_REGS off: scalar rewrite only");
        out = prepare_vertex_registers_with("vs", true, false, true, spec_ok, scal_ok, &path);
        test::require(out && *out == "vs/scal" && spec_calls == 0,
                      "not a validated hash: scalar rewrite only");
        // nothing applies: the array form is kept
        out = prepare_vertex_registers_with("vs", true, true, true, spec_no, scal_no, &path);
        test::require(!out && path == VertexRegsPath::array, "nothing applies: array kept");
        // filter says no (SKIP/ONLY/SLICE): the validated specialization is not taken either
        spec_calls = scal_calls = 0;
        out = prepare_vertex_registers_with("vs", true, true, false, spec_ok, scal_ok, &path);
        test::require(out && *out == "vs/scal" && path == VertexRegsPath::scalar && spec_calls == 0,
                      "filter denies: specialization skipped (the scalar callback applies its own filter)");
        // real wrapper, no fake rewriters: NWIIU_MSL_SCALAR_REGS=1 and _SKIP=<hash of kSkipVs>
        // were set at the top of main, before any static was read
        std::optional<std::string> spec;
        VertexRegsPath real = VertexRegsPath::array;
        const auto rewritten = metal_vertex_text_passes_env(kRegsVs, true, true, &spec, &real);
        test::require(real == VertexRegsPath::scalar && !spec && has(rewritten, "guest_r3") &&
                          !has(rewritten, "R["),
                      "real wrapper: non-fingerprint vertex source takes the generic scalar rewrite");
        real = VertexRegsPath::scalar;
        test::require(metal_vertex_text_passes_env(kSkipVs, true, true, &spec, &real) == kSkipVs &&
                          real == VertexRegsPath::array && !spec,
                      "real wrapper: _SKIP keeps the array form on the fallback path");
        real = VertexRegsPath::scalar;
        test::require(metal_vertex_text_passes_env("not a shader", true, true, &spec, &real) ==
                              "not a shader" &&
                          real == VertexRegsPath::array,
                      "real rewriters keep an unrecognised vertex source");
    }
    return 0;
}

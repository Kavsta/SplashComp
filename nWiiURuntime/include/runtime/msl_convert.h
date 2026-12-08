#pragma once

// Metal backend support for SplashGpu: SPIR-V (the translator's canonical
// output) -> MSL via SPIRV-Cross, with the resource binding convention of
// SDL_GPU's Metal driver, plus a small on-disk MSL cache.
//
// SDL_GPU Metal convention (SDL_gpu.h, "For MSL/metallib"):
//   [[buffer(n)]]  uniform buffers first (then storage buffers); the vertex
//                  stage's vertex buffers follow (SDL offsets them itself)
//   [[texture(n)]] / [[sampler(n)]]  sampled textures, same index n
// The emitted GLSL uses the Vulkan convention (VS ubo set=1, PS ubo set=3,
// samplers set=2 in both stages), so each (set, binding) is remapped here.

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nwii::runtime::msl {

enum class Backend { vulkan, metal };

// NWIIU_GPU_BACKEND=vulkan|metal (default vulkan). The runtime has no
// per-profile environment, so the env var is the profile-level switch too.
Backend parse_backend(const char* value);
Backend selected_backend();
const char* backend_name(Backend b);

enum class Stage { vertex, fragment };

struct Binding {
    uint32_t set{};
    uint32_t binding{};
    bool uniform_buffer{};   // else a combined image sampler
    uint32_t msl_buffer{};   // valid for uniform buffers
    uint32_t msl_texture{};  // valid for samplers
    uint32_t msl_sampler{};
    bool operator==(const Binding&) const = default;
};

// Remap table for a stage with `sampler_count` sampled textures
// (sampler i = set 2 binding i; one uniform buffer).
std::vector<Binding> binding_table(Stage stage, uint32_t sampler_count);

// MSL entry point name SPIRV-Cross gives GLSL `main`.
inline constexpr const char* kEntryPoint = "main0";

// Throws std::runtime_error with the SPIRV-Cross message on failure.
// pm-silhouette narrowing. True when the fragment SPIR-V writes gl_FragDepth
// and every such write is the NWIIU_DISCARD_FRAGDEPTH line
// (gl_FragDepth = gl_FragCoord.z: OpStore of an OpLoad of FragCoord[2]); a
// shader that exports its own depth (Latte depth export) gives false.
bool fragdepth_is_fragcoord_z_only(const std::vector<uint32_t>& spirv);
// Keep the fragment depth output for this pipeline? Never without a depth
// target (Metal rejects it). The injected FragCoord.z write only matters where
// a discarding draw re-tests a bit-equal z, i.e. depth test EQUAL (2) or
// LEQUAL (3); everywhere else it is dropped so the draw keeps early-Z
// (the broad write cost 30 -> 20 fps in Color Splash). Native depth always kept.
// Removes the injected depth write from fragment SPIR-V (both backends): the
// OpStore, every instruction naming the FragDepth variable, its entry-point
// interface slot and the DepthReplacing execution mode. Only meaningful when
// fragdepth_is_fragcoord_z_only(); returns the input unchanged otherwise.
std::vector<uint32_t> strip_injected_fragdepth(const std::vector<uint32_t>& spirv);
// NWIIU_ALPHA_FOLD: turns the OpSpecConstantTrue decorated SpecId `spec_id`
// into OpConstantFalse (and drops the SpecId), so the driver removes the
// alpha-test discard. Unchanged when the shader has no such constant.
// fold_alpha_test(on=true) bakes the constant as true: Metal refuses a
// pipeline with an unspecialised function constant, so every pipeline folds.
std::vector<uint32_t> fold_alpha_test(const std::vector<uint32_t>& spirv, bool on,
                                      uint32_t spec_id = 7);
std::vector<uint32_t> fold_alpha_test_off(const std::vector<uint32_t>& spirv,
                                          uint32_t spec_id = 7);
// need_write (NWIIU_FRAGDEPTH_NEED_WRITE=1): also require depth write on.
// color_mode (NWIIU_FRAGDEPTH_NEED_COLOR): 0 any, 1 only draws with a colour
// write on (drop it for colour-masked depth pre-passes), 2 only colour-masked
// pre-passes (cheap depth-only draws; the colour pass keeps early depth).
bool keep_frag_depth(bool has_depth_target, bool injected_only, bool depth_test,
                     uint32_t latte_depth_func, bool depth_write = true,
                     bool need_write = false, bool color_write = true,
                     int color_mode = 0);

// frag_depth=false drops a fragment gl_FragDepth output (SPIRV-Cross
// enable_frag_depth_builtin): Metal rejects a pipeline whose fragment shader
// writes depth when it has no depth attachment (MoltenVK strips it itself).
std::string spirv_to_msl(const std::vector<uint32_t>& spirv, Stage stage,
                         uint32_t sampler_count, bool frag_depth = true);

// Scalarize the two validated Color Splash vertex sources. An unrecognized
// source keeps the normal Metal compiler path.
std::optional<std::string> specialize_vertex_registers(std::string_view source);
// csgpu NWIIU_MSL_SCALAR_REGS=1 (default off): the same register rewrite for
// any converted MSL whose `R` uses are all constant indices (vertex and
// fragment); nullopt = keep the source (no register array, dynamic index, ...).
std::optional<std::string> scalarize_registers(std::string_view source);
bool scalar_regs_enabled();

// csgpu bisect aid (default off, env only, hashes only): which shaders the
// scalar-register rewrite may touch. A shader is identified by the FNV-1a 64
// of its converted MSL text before the rewrite (16 hex digits in the log).
//   NWIIU_MSL_SCALAR_REGS_ONLY=h,h,..   rewrite only these
//   NWIIU_MSL_SCALAR_REGS_SKIP=h,h,..   rewrite everything but these
//   NWIIU_MSL_SCALAR_REGS_SLICE=n/k     rewrite only hash % k == n (halving)
//   NWIIU_MSL_SCALAR_REGS_LOG=1         one stderr line per shader: hash, stage, decision
// Lists accept hex with optional 0x, separated by comma, space or ':'; an
// unparsable token is ignored. All filters set must agree (logical and).
struct ScalarRegsFilter {
    bool has_only = false;
    std::vector<uint64_t> only;
    std::vector<uint64_t> skip;
    uint64_t slice_k = 0;  // 0 = no slice
    uint64_t slice_n = 0;
};
std::vector<uint64_t> parse_hash_list(std::string_view text);
ScalarRegsFilter parse_scalar_regs_filter(const char* only, const char* skip, const char* slice);
bool scalar_regs_allowed(const ScalarRegsFilter& filter, uint64_t hash);
uint64_t msl_source_hash(std::string_view source);
// csgpu diag (default off): NWIIU_MSL_OVERRIDE_DIR=<dir> replaces a converted
// shader whose msl_source_hash is <hash16>.msl in that directory by the file's
// text (hand-edited MSL experiments). Applied before the scalar rewrite.
std::optional<std::string> msl_override(std::string_view source);
// Shaders whose `R[128]` private array form renders WRONG on Metal (and on
// MoltenVK), found by the 2026-12-06 bisect: the Apple compiler's result changes
// with the layout of the array (moving one register component out of it fixes
// it), the scalar rewrite, the SPIR-V optimizer (NWIIU_SHADER_OPTIMIZE) and the
// Vulkan path with the optimizer all agree with each other and with the
// neighbouring pillars (brick bands), the array form shows black bands. Keyed
// by msl_source_hash of the converted text; these get the rewrite even with
// NWIIU_MSL_SCALAR_REGS unset. NWIIU_MSL_SCALAR_REGS_SKIP can still turn one off.
inline constexpr std::array<uint64_t, 1> kScalarRegsRequired = {0x3fee200a68d2f678ull};
bool scalar_regs_required(uint64_t hash);
// The pure decision: rewrite when (enabled or required) and the filter allows it.
bool scalar_regs_apply(bool enabled, const ScalarRegsFilter& filter, uint64_t hash);
// scalarize_registers() gated by the decision above (NWIIU_MSL_SCALAR_REGS and the
// env filters); logs when asked. `stage_name` is only for the log line.
std::optional<std::string> scalarize_registers_filtered(std::string_view source,
                                                        const char* stage_name);
// The Metal text passes of a pipeline build, in this order: NWIIU_MSL_OVERRIDE_DIR, the register
// rewrite (scalar_regs_apply on `scalar_enabled` / `filter`), the Color Splash terrain shadow bias
// (pixel stage, not on an override), then the NWIIU_METAL_COLD_SALT comment (`salt`, nullptr =
// none). The salt goes last: the override files, the required list and the ONLY/SKIP/SLICE filters
// all match the hash of the unsalted text, so a salted (Metal-cold) run compiles exactly the code an
// unsalted run does. The terrain bias is matched on the hash of the text BEFORE the register rewrite
// (the hashes upstream listed) but applied after it, so the rewrite's hash-keyed decisions see the
// unbiased text too (the bias and the rewrite touch disjoint tokens: the result equals bias-first).
// `log` prints the [SCALAR-REGS] line.
std::string metal_text_passes(std::string text, bool scalar_enabled, const ScalarRegsFilter& filter,
                              const char* salt, const char* stage_name, bool log = false);
// metal_text_passes with an injectable terrain-fragment match (tests); the plain form uses
// color_splash_terrain_shadow_fragment.
std::string metal_text_passes_with(std::string text, bool scalar_enabled, const ScalarRegsFilter& filter,
                                   const char* salt, const char* stage_name, bool log,
                                   const std::function<bool(uint64_t)>& terrain_fragment);
// Color Splash terrain self-shadow fix (upstream cdbad00): the verified terrain fragment variants,
// by msl_source_hash of the converted (unscalarized) pixel shader text.
bool color_splash_terrain_shadow_fragment(uint64_t hash);
// Adds a small tolerance to every tex10/tex11 gather statement (the two R32F shadow maps) of a
// terrain fragment; a text without a tex11 gather is returned unchanged.
std::string bias_terrain_shadow_gathers(std::string source);
// metal_text_passes with the process settings (env: NWIIU_MSL_SCALAR_REGS[_ONLY/_SKIP/_SLICE/_LOG],
// NWIIU_METAL_COLD_SALT when `salt`; a caller with a later fingerprinting step salts itself, last).
std::string metal_text_passes_env(std::string text, const char* stage_name, bool salt = true);

// Which register form a vertex shader ended up with.
enum class VertexRegsPath { specialized, scalar, array };
using RegsRewriter = std::function<std::optional<std::string>(std::string_view)>;
// Vertex stage: the exact-fingerprint specialization (NWIIU_MSL_STATIC_VS_REGS, only for the
// validated shaders) is tried FIRST on the unmodified MSL, then the generic scalar rewrite.
// The generic rewrite must not run before it: it changes the text and the fingerprint then
// no longer matches, so the validated path would silently stop running. `filter_allows` = the
// NWIIU_MSL_SCALAR_REGS_ONLY/_SKIP/_SLICE decision for this text's hash, so the bisect filters
// cover the specialized path too. Pure (injectable rewriters) so the order is unit-tested;
// `path` reports which form was produced.
std::optional<std::string> prepare_vertex_registers_with(std::string_view source,
                                                         bool specialize_enabled,
                                                         bool hash_validated, bool filter_allows,
                                                         const RegsRewriter& specialize,
                                                         const RegsRewriter& scalarize,
                                                         VertexRegsPath* path);
// metal_text_passes_env for the vertex stage without the cold salt: override, then
// prepare_vertex_registers_with with the real rewriters. When the specialization fires it is
// returned in `*specialized` and the returned text stays the unscalarized one (the caller
// salts and compiles `*specialized`); otherwise the (possibly scalarized) text is returned.
std::string metal_vertex_text_passes_env(std::string text, bool specialize_enabled,
                                         bool hash_validated, std::optional<std::string>* specialized,
                                         VertexRegsPath* path = nullptr);

// Match the Color Splash card materials before pipeline specialization.
enum class ColorSplashCardFragment { none, gamepad, tv };
ColorSplashCardFragment color_splash_card_fragment(const std::vector<uint32_t>& spirv);
std::string with_incoming_fragment_depth(std::string source, bool tolerate_prepass = false);
std::string bias_paper_fragment_depth(std::string source);

// Cache key for converted MSL: hash of SPIR-V words, stage, sampler count,
// backend tag and the converter stamp (bump kConverterVersion on any change
// of options/remap). Hex string.
inline constexpr uint32_t kConverterVersion = 1;

// NWIIU_MSL_SAFE_MATH=1 (default off, salts the MSL cache key): Metal compiles
// with fast math and FMA contraction, so two vertex shaders that compute the
// same Latte position expression can round differently; games that draw a
// depth/black pre-pass and re-draw with EQUAL/LEQUAL (WWHD) then lose pixels
// (black squares, dashes). The prologue asks the compiler for IEEE-safe math
// and no contraction.
inline constexpr const char* kSafeMathPrologue =
    "#pragma METAL fp math_mode(safe)\n#pragma METAL fp contract(off)\n";
bool safe_math_enabled();
// NWIIU_POS_INVARIANT mode (0 off, 1 all stages, 2 vertex stage only) -> invariant FP math?
bool invariant_fp_math_for(int mode, Stage stage);
// Parses the NWIIU_POS_INVARIANT value: unset/empty/leading 0 = 0, leading 2 = 2, anything else = 1.
int parse_pos_invariant_mode(const char* value);
std::string with_safe_math(std::string msl, bool enabled);
std::string cache_key(const std::vector<uint32_t>& spirv, Stage stage,
                      uint32_t sampler_count, Backend backend = Backend::metal,
                      bool frag_depth = true);

// Disk cache at <dir>/msl/<key>.nwmsl (checksummed). Corrupt -> miss.
std::optional<std::string> load_cached(const std::filesystem::path& dir,
                                       const std::string& key);
bool store_cached(const std::filesystem::path& dir, const std::string& key,
                  const std::string& msl);

// load_cached, else convert and store. `dir` empty = no disk cache.
std::string convert_cached(const std::filesystem::path& dir,
                           const std::vector<uint32_t>& spirv, Stage stage,
                           uint32_t sampler_count, bool frag_depth = true);

// csshaderlist S3 (NWIIU_SHADER_OPT_CACHE=1, default off): the SPIR-V optimizer
// (NWIIU_SHADER_OPTIMIZE) ran on every pipeline build before the MSL lookup
// (warm held prewarm 16.2 s for 386 pipelines). With the opt cache the MSL entry
// is keyed on the PRE-optimizer SPIR-V plus kOptimizerVersion, so `optimize`
// runs only on an MSL miss. Bump kOptimizerVersion whenever the optimizer
// passes/hints change (shader_optimizer.cpp).
inline constexpr uint32_t kOptimizerVersion = 1;
bool opt_cache_enabled();
std::string opt_cache_key(const std::vector<uint32_t>& pre_opt_spirv, Stage stage,
                          uint32_t sampler_count, bool frag_depth = true);
// csshaderlist R (diagnostic, NWIIU_METAL_COLD_SALT=<text>, default off): a
// trailing comment with the salt is appended to every MSL text handed to Metal,
// so the per-user Metal compiler cache (com.apple.metal, shared by all builds
// and agents, not clearable without disturbing them) misses for every shader:
// a cold first-install run without deleting anyone's cache. The comment does
// not change the compiled code; our msl/ disk cache is untouched.
void apply_cold_salt(std::string& msl_text, const char* salt);
const char* cold_salt();  // NWIIU_METAL_COLD_SALT or nullptr
using OptimizeFn = std::vector<uint32_t> (*)(const std::vector<uint32_t>&);
// load_cached(opt key), else convert(optimize(spirv)) and store. `optimized`
// (optional) receives true when the optimizer ran. `dir` empty = no cache.
std::string convert_cached_optimized(const std::filesystem::path& dir,
                                     const std::vector<uint32_t>& pre_opt_spirv,
                                     Stage stage, uint32_t sampler_count,
                                     bool frag_depth, OptimizeFn optimize,
                                     bool* optimized = nullptr);

}  // namespace nwii::runtime::msl

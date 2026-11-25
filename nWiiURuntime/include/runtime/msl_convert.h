#pragma once

// Metal backend support for WwhdGpu: SPIR-V (the translator's canonical
// output) -> MSL via SPIRV-Cross, with the resource binding convention of
// SDL_GPU's Metal driver, plus a small on-disk MSL cache.
//
// SDL_GPU Metal convention (SDL_gpu.h, "For MSL/metallib"):
//   [[buffer(n)]]  uniform buffers first (then storage buffers); the vertex
//                  stage's vertex buffers follow (SDL offsets them itself)
//   [[texture(n)]] / [[sampler(n)]]  sampled textures, same index n
// The emitted GLSL uses the Vulkan convention (VS ubo set=1, PS ubo set=3,
// samplers set=2 in both stages), so each (set, binding) is remapped here.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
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
std::string spirv_to_msl(const std::vector<uint32_t>& spirv, Stage stage,
                         uint32_t sampler_count);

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
                      uint32_t sampler_count, Backend backend = Backend::metal);

// Disk cache at <dir>/msl/<key>.nwmsl (checksummed). Corrupt -> miss.
std::optional<std::string> load_cached(const std::filesystem::path& dir,
                                       const std::string& key);
bool store_cached(const std::filesystem::path& dir, const std::string& key,
                  const std::string& msl);

// load_cached, else convert and store. `dir` empty = no disk cache.
std::string convert_cached(const std::filesystem::path& dir,
                           const std::vector<uint32_t>& spirv, Stage stage,
                           uint32_t sampler_count);

}  // namespace nwii::runtime::msl

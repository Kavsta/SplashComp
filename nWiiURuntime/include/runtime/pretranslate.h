#pragma once

// NWIIU_SHADER_PRETRANSLATE=1 (default off): after the first-launch scan and the
// list prewarm, translate every scanned program the list did not cover, behind
// the card (phase "TRANSLATING SHADERS"), so an area no harvested session played
// does not pay the Latte -> GLSL -> SPIR-V -> MSL step live.
//
// What can be translated exactly without a pipeline partner (docs: csshaderlist
// section 9):
//   pixel stage  (st/)   keyed by ps_stage_key(program, stamp, regs, cube mask).
//                        Everything but the cube mask is known from the dump (the
//                        program and its display-list registers). The mask is draw
//                        state: only mask 0 and the masks the shipped list recorded
//                        are produced, one key each; any other mask stays live.
//   vertex stage (st/)   keyed by vs_stage_key(program, regs, signature). The
//                        signature is the fetch layout = draw state: only the
//                        stages the scan built from a harvested signature exist,
//                        nothing is produced for programs without one.
//   MSL          (msl/)  vertex: the stage SPIR-V, state free. Fragment: the
//                        stage SPIR-V after the pipeline's own state steps; the
//                        state is enumerated (injected depth keep/strip x alpha
//                        fold on/off x has depth target), every combination keyed
//                        exactly as the pipeline build looks it up.
// Nothing is produced for the pair translation (tr/): it needs the fetch program.
// The pipeline build itself (Metal compile, format/raster/blend state) stays live.

#include "runtime/pipeline_list.h"
#include "runtime/shader_cache.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>

namespace nwii::runtime::pretranslate {

inline constexpr uint32_t kVersion = 1;  // bump when the set of produced entries changes

bool enabled();                // NWIIU_SHADER_PRETRANSLATE=1
unsigned threads_from_env();   // NWIIU_SHADER_PRETRANSLATE_THREADS (0 = default min(4, cores-2))

struct Options {
    shcache::ShaderDiskCache* disk = nullptr;
    std::string stamp;
    shcache::StageTranslators stages;  // replaceable for tests
    const plist::PsCatalog* catalog = nullptr;  // scanned PS programs + display-list registers
    // Cube masks to translate every scanned PS variant under: 0 plus the masks the shipped list
    // recorded (harvested play: the mask is the bound texture types, not derivable from the dump;
    // Color Splash draws carry 0x8000 almost everywhere). Empty = {0}.
    std::vector<uint32_t> cube_masks;
    std::vector<shcache::ShaderKey> ps_stage_keys;  // list-named PS stages (any cube mask)
    std::vector<shcache::ShaderKey> vs_stage_keys;  // scan-built VS stages (known signatures)
    unsigned threads = 0;
    // MSL part (Metal backend only). The values mirror what the pipeline build reads.
    bool msl = false;
    bool alpha_fold = false;        // latte_alpha_fold_enabled()
    bool optimize_fragments = false;  // spirvopt::enabled() && available()
    bool opt_cache = false;         // msl::opt_cache_enabled()
    std::atomic<uint64_t>* progress_done = nullptr;
    std::atomic<uint64_t>* progress_total = nullptr;
    const std::atomic<bool>* cancel = nullptr;
};

Options options_from_env(shcache::ShaderCache& cache);

struct Result {
    uint64_t ps_variants = 0;     // scanned PS programs (display-list variants)
    uint64_t masks = 0;           // cube masks each variant was translated under
    uint64_t ps_stages = 0;       // distinct PS stages visited (variants + list-named)
    uint64_t ps_translated = 0;   // of those: translated now (not in st/ yet)
    uint64_t vs_stages = 0;       // VS stages visited
    uint64_t msl_new = 0;         // MSL entries written
    uint64_t msl_cached = 0;      // MSL entries already present
    uint64_t failed = 0;
    uint64_t ms = 0;
    uint64_t bytes_st = 0, bytes_msl = 0;  // cache bytes added (st/ and msl/)
    bool cancelled = false;
};

Result run(const Options& o);
std::string log_line(const Result& r, uint64_t vs_programs);

// Marker (<cache>/scan/pretranslate.nwsk): the scan marker text plus this
// build's salts. A warm launch whose marker matches skips the scan AND this pass.
std::string marker(const std::string& scan_marker, const Options& o);
std::filesystem::path marker_path(const std::filesystem::path& cache_dir);
bool needs_run(const std::filesystem::path& cache_dir, const std::string& want);
bool write_marker(const std::filesystem::path& cache_dir, const std::string& want);

}  // namespace nwii::runtime::pretranslate

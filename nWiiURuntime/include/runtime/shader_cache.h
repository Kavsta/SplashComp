#pragma once

// Persistent shader cache + pipeline journal + prewarm (nativeps5 design:
// shader cache standard, pipeline journal, startup prewarm, offline prepare).
//
//  * Translation cache: translate_latte (Latte -> GLSL -> shaderc SPIR-V, the
//    expensive CPU step) is keyed by a 128-bit content hash of everything the
//    translator reads plus a translator stamp, and stored one file per key
//    (`<dir>/tr/<key>.nwtr`). Entries carry a format version, the key and a
//    payload checksum; any mismatch or damage counts as a miss and the entry
//    is replaced (corrupted-entry recovery).
//  * Source blobs (`<dir>/src/<key>.nwsrc`): the translator input, so the
//    journal can be replayed with no game running (offline prepare).
//  * Pipeline journal (`<dir>/pipelines.nwj`): append-only records of every
//    pipeline built during play (shader key, renderer pipeline hash, blend
//    word, vertex stream layout). A damaged or truncated tail is dropped.
//  * Prewarm: replays the journal on worker threads (translation load or
//    translate, then a caller supplied build callback creates the GPU
//    pipeline) feeding progress::counters() for the card.
//
// Local only: caches hold translated shaders derived from game code and must
// never be committed or shipped.
//
//   NWIIU_SHADER_CACHE=1          enable translation cache + journal recording
//                                 (default off; implied by NWIIU_SHADER_CACHE_DIR)
//   NWIIU_SHADER_CACHE_DIR=<dir>  cache directory (default
//                                 $HOME/.cache/nwiiu/shaders/<profile>)
//   NWIIU_SHADER_PROFILE=<name>   per-title profile subdirectory (default "default")
//   NWIIU_SHADER_PREWARM=0|1      replay the journal at start (default 1; a no-op
//                                 when no journal exists; with the cache
//                                 otherwise off it replays read-only)
//   NWIIU_SHADER_PREWARM_HOLD=0|1 hold game start behind the card until the
//                                 replay is done (default 1), max
//                                 NWIIU_SHADER_PREWARM_MAX_S (default 180).
//                                 0 = no card; without a priority tier the
//                                 start still waits for the replay (the
//                                 window is not drawn meanwhile)
//   NWIIU_SHADER_PREWARM_THREADS=n worker threads (default min(4, cores-2));
//                                 `auto` = every core (max 16), see prewarm_thread_count
//   NWIIU_SHADER_PREWARM_TRACE=1  (default off) one SHADER-PREWARM-TRACE line: threads, wall,
//                                 worker utilisation, per-record load/build ms percentiles, tail
//   NWIIU_SHADER_PREWARM_PRIORITY=<tag> (default off) tiered prewarm, see set_prewarm_priority
//   NWIIU_SHADER_CACHE_PAGEIN=1   csplazapre / hitches 12-06 (default off): at cache
//                                 open, one background thread reads the files play
//                                 loaded in earlier sessions (journal <dir>/pagein.nwpi,
//                                 see PageInJournal) so scene-load disk loads hit the
//                                 OS file cache on a cold machine. Nothing is parsed.
//                                 =all reads every tr/ st/ msl/ file instead (12-05).
//                                 Cap NWIIU_SHADER_CACHE_PAGEIN_MB (default 512).

#include "runtime/latte_shader.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <thread>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace nwii::runtime::plist {
struct PsCatalog;
}

namespace nwii::runtime::shcache {

inline constexpr uint32_t kFormatVersion = 1;

struct ShaderKey {
    uint64_t lo{};
    uint64_t hi{};
    bool operator==(const ShaderKey&) const = default;
    bool operator<(const ShaderKey& o) const {
        return hi != o.hi ? hi < o.hi : lo < o.lo;
    }
    std::string hex() const;
};

// 64-bit FNV-1a over bytes (also the payload checksum).
uint64_t fnv64(const void* data, size_t size,
               uint64_t seed = 14695981039346656037ull);

// Owned copy of the translator input.
struct ShaderSource {
    std::vector<uint32_t> vs_regs, ps_regs;
    std::vector<uint8_t> vs_program, ps_program, fetch_program;
    // csshaderlist: the PS cube mask (NWIIU_CUBE) is part of the translator
    // input but was never stored in the src/ blob. It lives in a sidecar
    // (src/<key>.nwcm) so older builds sharing the dir still read the blob;
    // has_cube = false for a blob written before the sidecar existed (the
    // mask is then unknown, not zero).
    uint32_t ps_cube_mask = 0;
    bool has_cube = false;
    static ShaderSource from(const LatteShaderInput& input);
    LatteShaderInput input() const;
};

// Content key: all translator inputs, the cache format, `stamp` (translator
// version, from the build) and the debug env flags that change the output.
ShaderKey content_key(const LatteShaderInput& input, std::string_view stamp);

// pm-silhouette: prewarm decision for one journal record. A record written
// under other gate salts names a stale translation; the renderer would keep the
// prewarmed pipeline and never re-translate. With a source blob the key is
// recomputed (`recomputed` = content_key of the source under the current
// gates) and a stale record is re-keyed. Source-less records (another box,
// prewarm lists, which plist::filter gates separately) keep the stored key.
struct PrewarmPlan {
    ShaderKey key{};       // translation key to load/build
    bool rekeyed = false;  // the stored key was stale
};
PrewarmPlan plan_prewarm_record(const ShaderKey& stored, bool have_source,
                                const ShaderKey& recomputed);

// --- stage keys (the stage-level `st/` cache) ---
// The translator reads exactly: for the pixel stage the PS program; for the
// vertex stage the VS program, the semantic table in vs_regs and the surviving
// vertex inputs as (semantic, components, dst_sel). Keys hash those inputs plus
// the format version, the translator stamp and the debug env flags.
struct VertexSigEntry {
    uint32_t semantic{};
    uint32_t components{};
    std::array<uint32_t, 4> dst_sel{};
    bool operator==(const VertexSigEntry&) const = default;
};
// The canonical vertex signature of the (already semantic-filtered) inputs.
std::vector<VertexSigEntry> vertex_signature(std::span<const LatteVertexInput> inputs);
ShaderKey ps_stage_key(std::span<const uint8_t> ps_program, std::string_view stamp,
                       std::span<const uint32_t> ps_regs = {},
                       uint32_t cube_mask = 0);
ShaderKey vs_stage_key(std::span<const uint8_t> vs_program,
                       std::span<const uint32_t> vs_regs,
                       std::span<const VertexSigEntry> signature,
                       std::string_view stamp);

// --- serialisation (exposed for tests) ---
std::vector<uint8_t> serialize_stage(const LatteStage& s);
bool deserialize_stage(std::span<const uint8_t> bytes, LatteStage& s);
std::vector<uint8_t> serialize_translation(const LatteTranslation& t);
bool deserialize_translation(std::span<const uint8_t> bytes, LatteTranslation& t);
std::vector<uint8_t> serialize_source(const ShaderSource& s);
bool deserialize_source(std::span<const uint8_t> bytes, ShaderSource& s);

struct StreamDesc {
    uint32_t location{};
    uint32_t format{};  // SDL_GPUVertexElementFormat value
    uint32_t pitch{};
    bool operator==(const StreamDesc&) const = default;
};

struct PipelineRecord {
    ShaderKey key;               // translation cache key
    uint64_t pipeline_hash{};    // renderer's content hash (pipeline map key)
    uint32_t blend_word{};
    std::vector<StreamDesc> streams;
    // pmprep (extended records, pipelines2.nwj and pipeline lists): the rest of
    // the renderer's pipeline key. 0 = legacy single RGBA8 target / no raster
    // state, so a v1 record is an extended one with these all zero.
    uint64_t format_pack{};      // host_format_pack of the colour targets
    uint64_t raster_key{};       // pack_raster_key word (bit 63 = active)
    // wwhd7: the rest of PipelineKey (MRT write masks + per-target blend words).
    // Zero = single target; older ext records lack the tail and parse as zero.
    uint32_t mrt_masks{};
    std::array<uint32_t, 7> mrt_blend{};
    // Stamp-free shader identities (zero = unknown), so a record can be
    // resolved against the scan's stage index without a src/ blob or a
    // translator-stamped key: see shader_id functions below.
    ShaderKey vs_id;
    ShaderKey ps_id;
    // csshaderlist: the exact stamp-free PS stage identity. ps_id hashes the
    // program only, but under NWIIU_CUBE / NWIIU_SHADER_MASK / NWIIU_SPI_MAP the
    // PS stage also depends on the PS registers and the cube mask, so a stage
    // resolved by ps_id alone may be the wrong translation for this pipeline.
    // ps_full = ps_stage_full_id(program, ps regs, cube); ps_cube = the mask.
    // Zero = unknown (older records): such a record resolves through st/ only
    // when ps_stage_needs_regs() is false.
    ShaderKey ps_full;
    uint32_t ps_cube{};
    bool operator==(const PipelineRecord&) const = default;
};

// Identity of everything that decides a pipeline besides the translation key
// (what a list/journal dedupes on). Excludes ids (derived data).
inline bool same_pipeline(const PipelineRecord& a, const PipelineRecord& b) {
    return a.key == b.key && a.pipeline_hash == b.pipeline_hash &&
           a.blend_word == b.blend_word && a.streams == b.streams &&
           a.format_pack == b.format_pack && a.raster_key == b.raster_key &&
           a.mrt_masks == b.mrt_masks && a.mrt_blend == b.mrt_blend;
}

// --- stamp-free shader ids (kFormatVersion only; no translator stamp, no env) ---
ShaderKey program_id(std::span<const uint8_t> program);  // plain program hash
ShaderKey ps_stage_id(std::span<const uint8_t> ps_program);
// Everything ps_stage_key hashes except the stamp (program + the gate-dependent
// register words + cube mask): equal ids = the same PS stage translation.
ShaderKey ps_stage_full_id(std::span<const uint8_t> ps_program,
                           std::span<const uint32_t> ps_regs, uint32_t cube_mask);
// True when the PS stage depends on more than the program (cube / shader mask
// / SPI map gates on): then only ps_full identifies a PS stage.
bool ps_stage_needs_regs();
// csshaderlist task 3: key of a staged pair translation (assembled from a VS stage and
// a PS stage, no src/ blob). Exact: the record's translation key, both stage keys (which
// carry the stamp and every gate) and the stamp. Never equal to a live content key, so
// only the prewarm ever reads these entries.
ShaderKey staged_pair_key(const ShaderKey& record_key, const ShaderKey& vs_stage,
                          const ShaderKey& ps_stage, std::string_view stamp);

ShaderKey vs_stage_id(std::span<const uint8_t> vs_program,
                      std::span<const uint32_t> vs_regs,
                      std::span<const VertexSigEntry> signature);

// Extended record payload (layout used by pipelines2.nwj and the list file).
std::vector<uint8_t> serialize_record_ext(const PipelineRecord& r);
bool parse_record_ext(std::span<const uint8_t> bytes, PipelineRecord& r);

struct CacheStats {
    uint64_t hits = 0, misses = 0, corrupt = 0, stores = 0;
};

// csplazapre: reads every regular file under dir/<sub> for each sub (sorted
// order, whole files) until max_bytes is reached; returns the bytes read.
// Missing directories are skipped. Used by NWIIU_SHADER_CACHE_PAGEIN.
uint64_t page_in_dir(const std::filesystem::path& dir, const std::vector<std::string>& subs,
                     uint64_t max_bytes, uint64_t* files = nullptr);

// hitches (2026-12-06) NWIIU_SHADER_CACHE_PAGEIN=1: the page-in reads only the
// cache files play itself loaded. Every tr/ or st/ load that hits outside the
// startup prewarm (progress::t_replay_thread false) appends its cache-relative
// path once ("tr/<32 hex>.nwtr", "st/<32 hex>.nwst"); the next cache open pages
// in exactly those. On the b2 route that is 72 translation loads (~9 MB), not
// the whole directory (692 MB / 4938 files on a shared rig cache). Lines that
// are not such a path (damage, a cut write, anything with a directory part)
// are ignored. Entries whose file is gone (cache cleared, entry replaced) are
// dropped when the page-in finds them missing (prune rewrites the journal);
// when the cap is reached new loads are not recorded and one
// SHADER-CACHE-PAGEIN-FULL line is printed. Local data, never shipped.
class PageInJournal {
public:
    explicit PageInJournal(std::filesystem::path file, size_t cap = kCap);
    // valid entries read at construction, in file order (deduplicated)
    const std::vector<std::string>& entries() const { return entries_; }
    // appends `rel` once; false if already listed, invalid or the cap is hit
    bool record(const std::string& rel);
    // drops `gone` and rewrites the journal (temp file + rename); returns the
    // entries dropped
    size_t prune(const std::vector<std::string>& gone);
    size_t size() const;
    bool full_logged() const;
    static bool valid(const std::string& rel);
    static constexpr size_t kCap = 65536;

private:
    std::filesystem::path file_;
    size_t cap_;
    mutable std::mutex mutex_;
    std::set<std::string> seen_;
    std::vector<std::string> entries_;  // as read at construction
    std::vector<std::string> order_;    // every listed entry, in journal order
    bool cut_line_ = false;
    bool full_logged_ = false;
};
// Reads the named cache-relative files whole (missing ones skipped and, with
// `missing`, returned) until `max_bytes`; returns the bytes read.
uint64_t page_in_list(const std::filesystem::path& dir, const std::vector<std::string>& rel,
                      uint64_t max_bytes, uint64_t* files = nullptr,
                      std::vector<std::string>* missing = nullptr);
// NWIIU_SHADER_CACHE_PAGEIN: 0 off, 1 = journal-scoped, 2 = whole dir ("all").
int parse_page_in_mode(const char* v);

class ShaderDiskCache {
public:
    explicit ShaderDiskCache(std::filesystem::path dir);
    enum class Load { hit, miss, corrupt };
    Load load(const ShaderKey& key, LatteTranslation& out);
    bool store(const ShaderKey& key, const LatteTranslation& t);
    // Stage entries (`st/<key>.nwst`). Misses/corruption are counted in
    // stage_stats().
    Load load_stage(const ShaderKey& key, LatteStage& out);
    bool store_stage(const ShaderKey& key, const LatteStage& s);
    bool has_stage(const ShaderKey& key) const;
    CacheStats stage_stats() const;
    bool has_source(const ShaderKey& key) const;
    bool has_source_cube(const ShaderKey& key) const;  // the src/ cube sidecar exists
    bool store_source(const ShaderKey& key, const ShaderSource& s);
    bool load_source(const ShaderKey& key, ShaderSource& out);
    const std::filesystem::path& dir() const { return dir_; }
    CacheStats stats() const;
    // hitches: record play-time hits for the scoped page-in (null = off)
    void set_page_in_journal(std::shared_ptr<PageInJournal> journal) {
        page_in_ = std::move(journal);
    }

private:
    std::filesystem::path path(const char* sub, const ShaderKey& key,
                               const char* ext) const;
    void record_hit(const char* sub, const ShaderKey& key, const char* ext);
    std::filesystem::path dir_;
    mutable std::mutex mutex_;
    CacheStats stats_;
    CacheStats stage_stats_;
    std::shared_ptr<PageInJournal> page_in_;
};

class PipelineJournal {
public:
    // ext = extended records (pipelines2.nwj: format_pack, raster_key, ids). The
    // legacy file keeps its layout so older builds sharing a cache dir still
    // read it; the extended one has its own magic and file name.
    explicit PipelineJournal(std::filesystem::path file, bool ext = false);
    // Reads every valid record. A damaged record is skipped up to the next whole
    // record; `dropped` counts every byte ignored, `tail` the damaged bytes at
    // the end with no whole record after them (a crash mid-write).
    std::vector<PipelineRecord> read(uint64_t* dropped = nullptr, uint64_t* tail = nullptr) const;
    // Appends unless an identical record was read/appended already.
    bool append(const PipelineRecord& record);
    // csshaderlist S5: replace records in place (same pipeline identity, see
    // same_pipeline minus the key) or append them; the file is rewritten
    // atomically and deduplicated. Returns records written.
    size_t rewrite(const std::vector<PipelineRecord>& updates);
    size_t known() const;
    const std::filesystem::path& file() const { return file_; }

private:
    void load_known();
    std::filesystem::path file_;
    bool ext_ = false;
    mutable std::mutex mutex_;
    std::set<std::vector<uint8_t>> known_;
    bool loaded_ = false;
};

using Translator = LatteTranslation (*)(const LatteShaderInput&);

// Stage-level translators (replaceable for tests). With the default
// ShaderCache translator the real ones are used and a pair miss is assembled
// from cached/translated stages.
struct StageTranslators {
    std::vector<LatteVertexInput> (*inputs)(std::span<const uint8_t>,
                                            std::span<const uint32_t>) = &latte_vertex_inputs;
    LatteStage (*vertex)(std::span<const uint8_t>, std::span<const uint32_t>,
                         std::span<const LatteVertexInput>) = &translate_vertex_stage;
    LatteStage (*pixel)(std::span<const uint8_t>, std::span<const uint32_t>,
                        uint32_t) = &translate_pixel_stage;
};

// csshaderlist S5: rewrite re-keyed journal records (default: on with
// NWIIU_SHADER_LIST=1; NWIIU_JOURNAL_REWRITE=0|1 overrides).
bool journal_rewrite_enabled();

struct PrewarmResult {
    uint64_t entries = 0, built = 0, skipped = 0, failed = 0;
    uint64_t rekeyed = 0, rewritten = 0;  // S5: stale records, and how many were written back
    uint64_t staged = 0;  // of `built`: assembled from scan stages (no tr/ or src/)
    // csshaderlist S2: of `staged`, PS stages translated exactly from the
    // catalog this launch (ps_full matched); skipped records split by why.
    uint64_t ps_exact = 0;
    uint64_t staged_cached = 0;  // of `staged`: loaded from the staged-pair cache (no stage loads / assembly)
    uint64_t unresolved_vs = 0;      // vs_id not in the stage index / st/
    uint64_t unresolved_ps = 0;      // ps_full not matched by any catalog variant
    uint64_t unresolved_legacy = 0;  // record without ps_full under PS-register gates
    // review-shader: of `skipped`, records never looked at because the deadline passed. A prewarm
    // with any is incomplete: the first-launch marker waits for one without (first_launch.h).
    uint64_t deadline_skipped = 0;
    uint64_t cancelled = 0;  // of `skipped`: never looked at because the job was cancelled (quit)
    bool complete() const { return deadline_skipped == 0 && cancelled == 0; }
    // csshaderlist task 3: worker-summed microseconds, where a prewarm spends its time.
    uint64_t us_load = 0;      // tr/ + src/ loads and the staged assembly (VS/PS stage loads)
    uint64_t us_build = 0;     // the build callback for translations loaded/built from tr/ or src/
    uint64_t us_staged = 0;    // the build callback for staged (assembled) translations
};

// Callback that builds the GPU pipeline for one record (the translation is
// already loaded/produced). Return false when it could not be built.
using BuildFn = std::function<bool(const PipelineRecord&, const LatteTranslation&)>;

// A prewarm running on a coordinator thread (the caller keeps pumping the
// window / card). Destruction waits for the job. cancel() asks a job built
// with the cancel-aware constructor to stop: records not yet started are
// skipped (PrewarmResult::cancelled), the ones in flight finish.
class PrewarmJob {
public:
    explicit PrewarmJob(std::function<PrewarmResult()> fn);
    explicit PrewarmJob(std::function<PrewarmResult(const std::atomic<bool>* cancel)> fn);
    ~PrewarmJob();
    bool done() const { return done_.load(std::memory_order_acquire); }
    void cancel() { cancel_.store(true, std::memory_order_release); }
    PrewarmResult wait();

private:
    std::atomic<bool> done_{false};
    std::atomic<bool> cancel_{false};
    PrewarmResult result_;
    std::thread thread_;
};

class ShaderCache {
public:
    ShaderCache(std::filesystem::path dir, std::string stamp,
                Translator translator = nullptr, bool read_only = false);
    // Read-only: never writes translations, sources or journal (prewarm of an
    // existing journal with the cache otherwise off).
    bool read_only() const { return read_only_; }

    // Process-wide instance from the environment, nullptr when the cache is
    // disabled (NWIIU_SHADER_CACHE unset/0 and no NWIIU_SHADER_CACHE_DIR).
    static ShaderCache* instance();
    static std::filesystem::path default_dir();

    // Cache hit -> stored translation; miss -> translate (counted as a live
    // compile on non-prewarm threads), store, remember the source.
    LatteTranslation translate(const LatteShaderInput& input);
    // wwhd3 NWIIU_SHADER_ASYNC_DISK_HIT: the stored translation of `input` (tr/
    // entry under the current stamp and gates) WITHOUT translating on a miss:
    // true + `out` (with its cache key) on a hit, false on a miss or damage.
    // Never writes. Lets the async path adopt a disk hit in-line instead of
    // skipping the draw until a worker has loaded it.
    bool load_hit(const LatteShaderInput& input, LatteTranslation& out);
    // pmprep: journal a built pipeline with its full key (format pack, raster
    // word) and stamp-free shader ids (looked up from the src/ blob) into the
    // extended journal. Deduplicated.
    void note_pipeline_ext(const LatteTranslation& t, uint64_t pipeline_hash,
                           uint32_t blend_word,
                           std::span<const StreamDesc> streams,
                           uint64_t format_pack, uint64_t raster_key,
                           uint32_t mrt_masks = 0,
                           const std::array<uint32_t, 7>& mrt_blend = {});
    // Records the prewarm replays: legacy journal + extended journal, plus the
    // list named by NWIIU_PREWARM_LIST (default off) when it loads, deduped and
    // filtered by the active gates (a record needing a gate that is off is not
    // built). `list_status` (optional) says what happened with the list.
    std::vector<PipelineRecord> replay_records(std::string* list_status = nullptr);
    // Journal a built pipeline (deduplicated).
    void note_pipeline(const LatteTranslation& t, uint64_t pipeline_hash,
                       uint32_t blend_word, std::span<const StreamDesc> streams);

    // Replay the journal: each entry is loaded (or translated from its source
    // blob) and handed to `build`. Fills progress::counters(). `threads` = 0
    // picks the default. Blocks until done or `deadline_ms` (0 = no limit)
    // elapsed; returns what happened. build may be empty (translation only).
    PrewarmResult prewarm(const BuildFn& build, unsigned threads = 0,
                          uint64_t deadline_ms = 0, const std::atomic<bool>* cancel = nullptr);

    std::unique_ptr<PrewarmJob> prewarm_async(BuildFn build, unsigned threads = 0,
                                              uint64_t deadline_ms = 0);

    // Tiered prewarm (default off: never called unless NWIIU_SHADER_PREWARM_PRIORITY names a tag):
    // list records whose plist::record_identity is in `identities` are built FIRST, in list order.
    // prewarm_priority_done() turns true once every one of them has finished (built, skipped or
    // failed), while the rest of the replay keeps running; the caller may close the card then.
    // Never true when no record matched or every record matched (no tier boundary: the caller
    // waits for the whole job). Takes effect for the next prewarm.
    void set_prewarm_priority(std::vector<uint64_t> identities);
    bool prewarm_priority_done() const { return prio_finished_.load(std::memory_order_acquire); }
    uint64_t prewarm_priority_count() const { return prio_total_.load(std::memory_order_relaxed); }
    // Tier-2 tail guard (default on with the tiered prewarm; NWIIU_PREWARM_TAIL_HOLD=0 opts out):
    // between "tier 1 built" and "whole list built" prewarm_tail_pending() is true. An on-demand
    // compile (a draw whose pipeline / stage is not built yet) calls hold_for_prewarm_tail() first:
    // it blocks the caller until the tail is done (the compile card shows the progress, via the
    // pump below) so the pipeline the tail was about to build is a hit instead of a live compile.
    // Returns true when it waited (the caller looks the pipeline up again). Never waits on a
    // prewarm thread, with no tail running (warm cache, opt-out, tiering off), or longer than
    // `max_wait_ms` (a wedged tail must not hang the game).
    bool prewarm_tail_pending() const { return tail_pending_.load(std::memory_order_acquire); }
    bool hold_for_prewarm_tail(uint64_t max_wait_ms = 120000);
    // Optional: called repeatedly while holding, from the holding thread only if it is the thread
    // that registered the pump (the renderer's, so it can present the card); other threads sleep.
    void set_tail_hold_pump(std::function<bool()> pump);  // returns false = stop holding (window quit)
    uint64_t tail_holds() const { return tail_holds_.load(std::memory_order_relaxed); }
    // Threaded mode: a miss on a thread that cannot present (a guest / host thread) waits on the
    // condition variable while the pump owner (the renderer's main thread, idle in its command
    // service loop) calls service_tail_hold() every few ms: it runs one pump step (card frame)
    // when a hold is active and the caller is the pump thread. A pump that returns false (quit)
    // aborts every holder. Returns true when a step ran.
    bool tail_hold_active() const { return tail_holders_.load(std::memory_order_acquire) > 0; }
    bool service_tail_hold();

    // Enable stage assembly with custom stage translators (tests).
    void set_stage_translators(const StageTranslators& s) {
        stages_ = s;
        use_stages_ = true;
    }
    bool use_stages() const { return use_stages_; }
    // Builds the translation for a pair miss: via cached stages (stage mode)
    // or the pair translator. `stage_hits` (optional) receives 0..2 in stage
    // mode, -1 otherwise.
    LatteTranslation build(const LatteShaderInput& input, const ShaderKey& key,
                           int* stage_hits = nullptr);

    // csshaderlist S2: PS programs of the player's dump (in-process scan), so
    // list records with ps_full resolve their PS stage exactly. Optional.
    void set_ps_catalog(std::shared_ptr<const plist::PsCatalog> c) { ps_catalog_ = std::move(c); }
    const std::shared_ptr<const plist::PsCatalog>& ps_catalog() const { return ps_catalog_; }
    const StageTranslators& stage_translators() const { return stages_; }
    ShaderDiskCache& disk() { return disk_; }
    PipelineJournal& journal() { return journal_; }
    PipelineJournal& journal_ext() { return journal_ext_; }
    const std::string& stamp() const { return stamp_; }

private:
    ShaderDiskCache disk_;
    PipelineJournal journal_;
    PipelineJournal journal_ext_;
    std::string stamp_;
    Translator translator_;
    bool read_only_;
    StageTranslators stages_;
    bool use_stages_ = false;
    std::shared_ptr<const plist::PsCatalog> ps_catalog_;
    std::vector<uint64_t> prio_ids_;  // sorted
    std::atomic<uint64_t> prio_total_{0};
    std::atomic<bool> prio_finished_{false};
    std::atomic<bool> tail_pending_{false};
    std::atomic<uint64_t> tail_holds_{0};
    std::atomic<int> tail_holders_{0};
    std::atomic<bool> tail_abort_{false};
    std::mutex tail_mutex_;
    std::condition_variable tail_cv_;
    std::function<bool()> tail_pump_;
    std::thread::id tail_pump_thread_{};
};

// Worker count of a prewarm: `env` is NWIIU_SHADER_PREWARM_THREADS (nullptr = unset): a number
// (1..32), `auto` = every core (max 16), else the default min(4, cores-2) (at least 1).
unsigned prewarm_thread_count(const char* env, unsigned cores);

// Order of prewarm records for a tier set: indices of records whose identity is in the sorted
// `ids` come first (stable); returns how many. Pure helper behind set_prewarm_priority.
size_t partition_priority(std::vector<PipelineRecord>& records, const std::vector<uint64_t>& ids,
                          const std::function<uint64_t(const PipelineRecord&)>& identity);

// Translator stamp compiled into the build (hash of latte_shader.cpp).
std::string build_stamp();

}  // namespace nwii::runtime::shcache

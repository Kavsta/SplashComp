#pragma once

// pmprep: the merged pipeline list and its helpers.
//
// A play session records every pipeline it builds into the cache dir's journals
// (pipelines.nwj legacy, pipelines2.nwj extended with the colour-format pack and
// the raster word). This file turns journals from any number of sessions/boxes
// into ONE deduplicated list per gate configuration, so the startup prewarm can
// build every pipeline we know of behind the progress card.
//
// What is in a list (keys and pipeline state only, never shader binaries):
//   translation key, renderer pipeline hash, blend word, vertex stream layout,
//   format pack, raster word, and the stamp-free vs/ps ids.
// A list is resolved on the machine that has the matching cache: translation
// (tr/), source blob (src/), or - when neither exists, e.g. the journal came
// from another box - the scan's stage cache (st/) through the stage index
// (<dir>/st_index.nwsi: stamp-free id -> stamped stage key), which
// nwiiu_shader_scan writes next to st/.
//
//   NWIIU_PREWARM_LIST=<file>   (default off) prewarm also replays this list.
//
// Versioning: a list header carries kListVersion (file layout), kPipelineKeyVersion
// (what a record means: bump it whenever the renderer's PipelineKey composition
// or the record layout changes) and shcache::kFormatVersion. A list that does
// not match all three is refused whole (the journals still replay).

#include "runtime/shader_cache.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace nwii::runtime::plist {

using shcache::PipelineRecord;

inline constexpr uint32_t kListVersion = 1;
inline constexpr uint32_t kPipelineKeyVersion = 2;  // base+format_pack+raster_key+mrt masks/blend
inline constexpr uint32_t kSigVersion = 1;

// Gate configuration a record is valid under.
struct Gates {
    bool raster = false;   // NWIIU_RASTER_STATE: records with a raster word
    bool formats = false;  // NWIIU_RT_FORMATS: records with a format pack
    bool operator==(const Gates&) const = default;
    uint32_t bits() const { return (raster ? 1u : 0u) | (formats ? 2u : 0u); }
    static Gates from_bits(uint32_t b) { return {(b & 1u) != 0, (b & 2u) != 0}; }
};
Gates gates_from_env();
// "raster,formats" | "all" | "none" | "" (none). Unknown token -> nullopt.
std::optional<Gates> parse_gates(std::string_view text);
bool allowed(const PipelineRecord& r, const Gates& g);
std::vector<PipelineRecord> filter(std::vector<PipelineRecord> records,
                                   const Gates& g);

// First occurrence wins; identity = pipeline hash, blend, streams, format pack,
// raster word (NOT the stamp-bound translation key). A later duplicate that
// knows the ids fills them into the earlier one.
std::vector<PipelineRecord> merge(
    const std::vector<std::vector<PipelineRecord>>& sources);
// The merge the harvest writes (nwiiu_pipeline_merge merge): the same records in any input order
// give the same list bytes. `fresh` (this box's cache dirs, ids recomputed under the profile) wins
// the ids and key of a record `older` (--add lists) also holds, as merge() with fresh first; inside a
// class duplicates are taken in serialized-record order instead of argument order, and the result
// is sorted by merge identity.
std::vector<PipelineRecord> merge_canonical(const std::vector<std::vector<PipelineRecord>>& fresh,
                                            const std::vector<std::vector<PipelineRecord>>& older);

// 64-bit hash of the merge identity above (stable across translator stamps and id
// fills; two records merge() would join have the same value).
uint64_t record_identity(const PipelineRecord& r);

// --- prewarm priority tiers (NWIIU_SHADER_PREWARM_PRIORITY, default off) ---
// A sidecar of the shipped list: per tag (a room / map name) the record identities that tag's
// harvest journal used. A launch that knows its resume tag builds those first and closes the
// card once they are built; the rest of the list continues behind it. Identities only (no
// shader data). Text: `NWPR 1` then one `T <tag> <hex16>...` line per tag, ids ascending.
using PriorityTags = std::map<std::string, std::vector<uint64_t>>;
std::string serialize_priority(const PriorityTags& tags);  // sorted + deduplicated
std::string parse_priority(std::string_view text, PriorityTags& out);  // "" ok, else why
std::string read_priority(const std::filesystem::path& file, PriorityTags& out);
bool write_priority(const std::filesystem::path& file, const PriorityTags& tags);
// Value of the first `key=value` line of a plain-text save (CR/LF and spaces trimmed), "" when none.
std::string save_key_value(std::string_view text, std::string_view key);
// NWIIU_SHADER_PREWARM_PRIORITY value -> tag: a literal tag, or `save:<file>:<key>` = the value of
// <key> in the plain-text save <file> (the resume room). "" and `why` set when it cannot be read.
// `auto` = room_tag(resume room of the save under `save_root`) (resume_tag_from_save_root); with no
// `save_root` it is off ("no save root").
std::string priority_tag_from_spec(std::string_view spec, std::string* why,
                                   const std::filesystem::path& save_root = {});
// Opaque sidecar tag of a room name: "r" + 16 hex digits of the 64-bit FNV-1a of the name, so a shipped
// sidecar holds no game strings. The `auto` spec looks the resume room up under this tag.
std::string room_tag(std::string_view room_name);
// The resume room (key `map_name`) of the game save under `save_root`: slot-1/data00.bin first,
// then the other slot-N dirs in name order. "" and `why` set when no readable save names one.
std::string resume_tag_from_save_root(const std::filesystem::path& save_root, std::string* why);
// Drops from every tag the identities `list` does not contain (a sidecar made against an older
// list); returns how many ids were dropped. Tags left empty are removed.
size_t prune_priority(PriorityTags& tags, const std::vector<PipelineRecord>& list);
// The tiered-prewarm setup of a launch: the tag from `spec` (priority_tag_from_spec) and its ids from
// `file`, or <list>.nwpr when `file` is empty. on = the tag has ids; otherwise `why` says why it is off
// (no usable tag: `tag` empty; the file missing or malformed; the tag not in the file / without ids).
struct PrioritySelection {
    bool on = false;
    std::string tag;
    std::vector<uint64_t> ids;
    std::string why;
};
PrioritySelection select_priority(std::string_view spec, const std::filesystem::path& list,
                                  const std::filesystem::path& file = {},
                                  const std::filesystem::path& save_root = {});
// Identities of `journal` records that are in `list` (a journal record the list lacks cannot
// be prewarmed anyway), ascending and unique.
std::vector<uint64_t> priority_ids(const std::vector<PipelineRecord>& journal,
                                   const std::vector<PipelineRecord>& list);

// --- list file ---
struct ListInfo {
    uint32_t list_version = 0, key_version = 0, format_version = 0;
    uint32_t gate_bits = 0;
    uint64_t count = 0;
};
std::vector<uint8_t> serialize_list(const std::vector<PipelineRecord>& records,
                                    const Gates& built_for);
// Empty string = ok; otherwise why the list was refused (version mismatch,
// truncated, checksum). `out` is only filled on success.
std::string parse_list(std::span<const uint8_t> bytes,
                       std::vector<PipelineRecord>& out, ListInfo* info = nullptr);
bool write_list(const std::filesystem::path& file,
                const std::vector<PipelineRecord>& records, const Gates& g);
std::string read_list(const std::filesystem::path& file,
                      std::vector<PipelineRecord>& out, ListInfo* info = nullptr);

// Records of a cache dir: pipelines.nwj + pipelines2.nwj. Legacy records get
// their ids filled from the dir's src/ blobs when present.
// recompute: ids are computed again from the src blob even when the record
// carries them (harvest: ids must follow the title profile's gates, which the
// tool applies from NWIIU_PROFILE; a journal's stored ids follow whatever
// gates its run had).
std::vector<PipelineRecord> read_cache_dir(const std::filesystem::path& dir, bool recompute = false);
// csshaderlist: the cube mask of a legacy src blob (written before the cube
// sidecar) recovered from the record's pipeline hash, which the renderer
// computes over exactly the blob's words plus the cube mask (shader memo form:
// (combine(vs, ps, fs) ^ cube) * FNV prime, any mask < 2^16; legacy
// whole-triple FNV form seeded with the cube mask, masks < 2^8). nullopt when
// neither form reproduces the hash (the mask then stays unknown).
std::optional<uint32_t> recover_cube(const shcache::ShaderSource& src, uint64_t pipeline_hash);
// Fill vs_id/ps_id of a record from its src blob (false when none/unreadable).
bool fill_ids(const std::filesystem::path& cache_dir, PipelineRecord& r, bool recompute = false);
// csshaderlist H: a record still without ps_full (its own dir had no src blob,
// e.g. a journal copied from another box) is filled from any of `dirs` that
// holds the src blob of its translation key (same key = same shader inputs).
// True when ps_full is known afterwards. recompute: take the ids of the first
// dir holding the src blob even when the record has a ps_full already.
bool fill_ids_any(const std::vector<std::filesystem::path>& dirs, PipelineRecord& r,
                  bool recompute = false);

// csshaderlist task 2: the harvest rule for journal records. Ids are recomputed
// from the record's src blob (its own dir first, then any of `dirs`). A record
// with no src blob anywhere keeps only the ids its journal run stored (that run's
// gates and an older translator), and a legacy blob whose cube mask cannot be
// proven leaves ps_full unknown: neither can ever match a player's pipeline
// exactly, so with drop_unresolved they are skipped, not listed.
struct HarvestIds {
    size_t own = 0, cross = 0, unresolved = 0, dropped = 0;  // own dir / another dir / no src anywhere / of those skipped
};
HarvestIds resolve_harvest_ids(std::vector<PipelineRecord>& recs, size_t own_dir,
                               const std::vector<std::filesystem::path>& dirs, bool drop_unresolved);

// --- stage index: stamp-free id -> stamped stage key ---
class StageIndex {
public:
    void set_ps(const shcache::ShaderKey& id, const shcache::ShaderKey& stage);
    void set_vs(const shcache::ShaderKey& id, const shcache::ShaderKey& stage);
    std::optional<shcache::ShaderKey> ps(const shcache::ShaderKey& id) const;
    std::optional<shcache::ShaderKey> vs(const shcache::ShaderKey& id) const;
    // csshaderlist: exact PS stages (ps_stage_full_id -> stamped stage key),
    // written by the first-launch resolver ("F" lines).
    void set_psf(const shcache::ShaderKey& full_id, const shcache::ShaderKey& stage);
    std::optional<shcache::ShaderKey> psf(const shcache::ShaderKey& full_id) const;
    size_t size() const { return ps_.size() + vs_.size() + psf_.size(); }
    // Distinct stamped stage keys (NWIIU_SHADER_PRETRANSLATE walks these).
    std::vector<shcache::ShaderKey> vs_stage_keys() const;
    std::vector<shcache::ShaderKey> ps_stage_keys() const;  // ps + exact (psf) entries
    // Stamp-free vertex stage ids ("V" lines): what a list record's vs_id resolves against.
    std::vector<shcache::ShaderKey> vs_ids() const;
    // The stamp a serialized index was written for; nullopt when the text is not an index of this format.
    static std::optional<std::string> stamp_of(std::string_view text);
    std::string serialize(std::string_view stamp) const;
    // False (index left empty) for a different stamp / format / garbage.
    bool parse(std::string_view text, std::string_view stamp);
    bool load(const std::filesystem::path& file, std::string_view stamp);
    bool save(const std::filesystem::path& file, std::string_view stamp) const;
    static std::filesystem::path path(const std::filesystem::path& cache_dir) {
        return cache_dir / "st_index.nwsi";
    }

private:
    std::map<shcache::ShaderKey, shcache::ShaderKey> ps_, vs_, psf_;
};

// csshaderlist S2: the PS programs of the player's dump (from the in-process
// scan), so a list record whose PS needs its registers and cube mask
// (ps_full) can be translated exactly: stamp-free ps_id -> program + the PS
// register words the display list sets. Local only (game-derived), never
// written to disk.
struct PsVariant {
    std::vector<uint8_t> program;
    std::vector<uint32_t> regs;
};
struct PsCatalog {
    std::map<shcache::ShaderKey, std::vector<PsVariant>> by_id;
    size_t variants() const {
        size_t n = 0;
        for (const auto& [id, v] : by_id) n += v.size();
        return n;
    }
};
// Picks the variant whose ps_stage_full_id(program, regs, cube) equals
// `full_id`; nullptr when none does (the record then stays unresolved).
const PsVariant* match_ps(const PsCatalog& c, const shcache::ShaderKey& ps_id,
                          const shcache::ShaderKey& full_id, uint32_t cube);

// --- vertex signature file (no programs: program hash + fetch input layout) ---
struct SigRecord {
    shcache::ShaderKey vs_program;  // program_id of the vertex program
    std::vector<LatteVertexInput> inputs;
};
// From a cache dir's src/ blobs, deduplicated and sorted.
std::vector<SigRecord> signatures_from_cache(const std::filesystem::path& dir);
std::vector<uint8_t> serialize_signatures(const std::vector<SigRecord>& s);
std::string parse_signatures(std::span<const uint8_t> bytes, std::vector<SigRecord>& out);
bool write_signatures(const std::filesystem::path& file, const std::vector<SigRecord>& s);
// One record per (program, vertex_signature of the inputs) - the scan keys VS stages by that pair -
// sorted, so the signature file bytes do not depend on the order of the inputs.
std::vector<SigRecord> canonical_signatures(std::vector<SigRecord> all);
std::string read_signatures(const std::filesystem::path& file, std::vector<SigRecord>& out);

// --- vertex register variants (no programs: numbers only) ---
// The game sometimes submits a scanned vertex program with a few register words
// changed (Color Splash: the semantic table trimmed to the bound attributes, the
// GPR count). A variant names the scanned base program (program_id), the register
// word edits (index in the 52 vertex register words, 32-bit value) and the stamp-
// free stage id the edited stage must have; the scan rebuilds it from the
// player's own bytes and keeps it only when the id matches exactly.
//
// Pixel register variants (`pixel` = true) work the same way for pixel shaders: the game submits a scanned
// pixel program with other SPI/export register words than any display list sets, so no first-launch scan could
// rebuild its stage (the list record stays unresolved and compiles live). `vs_id` then holds the stamp-free
// ps_full id (ps_stage_full_id(program, edited regs, cube)), `base_program` the ps_stage_id of the scanned pixel
// program, `cube` the cube mask the id was taken with, `edits` index the 41 pixel register words. The scan applies
// the edits to every scanned register set of that program and adds the result to the PS catalog when the id
// matches exactly (needs the first-launch catalog).
struct VariantRecord {
    shcache::ShaderKey vs_id;       // vs_stage_id(program, edited regs, signature); pixel: ps_full id
    shcache::ShaderKey base_program;  // program_id of the scanned vertex program; pixel: ps_stage_id
    std::vector<std::pair<uint32_t, uint32_t>> edits;  // (register word index, value), ascending
    bool pixel = false;             // pixel-shader variant (text tag P)
    uint32_t cube = 0;              // pixel: cube mask of the id
    bool operator==(const VariantRecord&) const = default;
    bool operator<(const VariantRecord& o) const {
        return std::tie(pixel, vs_id.hi, vs_id.lo, base_program.hi, base_program.lo, cube, edits) <
               std::tie(o.pixel, o.vs_id.hi, o.vs_id.lo, o.base_program.hi, o.base_program.lo, o.cube, o.edits);
    }
};
// Text: one record per line, `V <vs_id hex> <base program hex> <idx>=<hex>,<idx>=<hex>...`; a pixel variant is
// `P <ps_full hex> <base ps_id hex> <cube hex> <idx>=<hex>,...`. 1..kMaxVariantEdits edits, ascending word index.
// write_variants refuses records the parser would refuse (returns false, writes nothing).
inline constexpr size_t kMaxVariantEdits = 64;
std::string serialize_variants(std::vector<VariantRecord> records);  // sorted, deduplicated
std::string parse_variants(std::string_view text, std::vector<VariantRecord>& out);
std::string read_variants(const std::filesystem::path& file, std::vector<VariantRecord>& out);
bool write_variants(const std::filesystem::path& file, const std::vector<VariantRecord>& records);
// Edits that turn `base` into `target` (same length), or nullopt when more than `max_words` differ.
std::optional<std::vector<std::pair<uint32_t, uint32_t>>> diff_words(std::span<const uint32_t> base,
                                                                      std::span<const uint32_t> target,
                                                                      size_t max_words);

// Harvest check (tools/pm_harvest_pipelines.sh): after a merge, the scan a player's first launch runs (same
// signature + variant files, same code) writes a stage index; a list record resolves its vertex stage only when
// its vs_id is in that index. A register variant whose vs_id the index lacks was not rebuilt from the dump (or
// did not translate): it is dropped with every list record that needs it (those could only compile live).
// Records whose vs_id is missing although no variant names it are counted, and dropped only with
// drop_unresolved. Records without both stamp-free ids (legacy) are not checked, like the runtime resolver.
// Pixel variants are checked against `catalog` only (ignored without it): one the catalog cannot match is dropped
// with the records carrying its ps_full, like a vertex variant.
// With `catalog` (the first-launch PS catalog of the same scan) a record whose VS resolves but whose ps_full no
// scanned PS program + register set gives (match_ps, the runtime's rule) is unresolved too (records_unresolved_ps,
// dropped only with drop_unresolved).
struct VariantCheck {
    size_t variants_in = 0, variants_dropped = 0;
    size_t records_in = 0, records_checked = 0;
    size_t records_dropped_variant = 0;     // records of the dropped variants
    size_t records_unresolved = 0;          // vs_id not indexed, no variant record names it
    size_t records_unresolved_ps = 0;       // VS resolves, ps_full matches no catalog entry (catalog given)
    size_t records_dropped_unresolved = 0;  // of the unresolved (vs or ps), dropped (drop_unresolved)
    std::vector<std::string> lines;         // one per dropped variant / unresolved id: ids and counts only
};
VariantCheck check_variants(std::vector<PipelineRecord>& records, std::vector<VariantRecord>& variants,
                            const std::vector<shcache::ShaderKey>& index_vs, bool drop_unresolved,
                            const PsCatalog* catalog = nullptr);

// --- coverage of SHADER-LIVE log lines ---
struct LiveLine {
    bool pipeline = false;       // else a translate line
    uint64_t pipeline_hash = 0;  // pipeline
    uint32_t blend = 0;
    bool has_full = false;       // the line carried fmt= raster=
    uint64_t format_pack = 0, raster_key = 0;
    shcache::ShaderKey key;      // translate
};
std::vector<LiveLine> parse_live_lines(std::string_view log);
struct Coverage {
    size_t pipelines = 0, pipelines_covered = 0;          // by (hash, blend) [+ fmt/raster when logged]
    size_t pipelines_exact = 0, pipelines_exact_covered = 0;  // lines that carried the full key
    size_t translates = 0, translates_covered = 0;
};
Coverage coverage(const std::vector<LiveLine>& lines,
                  const std::vector<PipelineRecord>& list);

}  // namespace nwii::runtime::plist

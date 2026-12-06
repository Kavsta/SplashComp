#pragma once

// csshaderlist S2: first-launch shader prepare on the player's machine.
//
// A shipped pipeline list carries ids only (no shader code). On the first
// launch the runtime scans the player's own dump in-process (the profile's
// [shader_scan] section, the list's .nwsg vertex signatures): VS stages go to
// st/ + st_index.nwsi, the PS programs go to an in-memory catalog that the
// prewarm resolver uses to translate the exact PS variant each list record
// names (ps_full). A marker (<cache>/scan/inproc.nwsk) records stamp + list +
// signatures + gate salt; while it matches, later launches skip the scan (the
// resolved stages are in st/ and the index).
// The exact PS stages of the list reach the index (F lines) only through the
// prewarm that follows the scan, while the catalog is in memory. So the runtime
// defers the marker (Request::defer_marker) until that prewarm completed
// (commit_after_prewarm): a first launch cut short (quit, crash, the prewarm
// deadline) scans again next launch instead of leaving those records
// unresolved for good.
//
// Runs behind the progress card: phase "SCANNING SHADERS", then the prewarm
// ("COMPILING SHADERS"). Gated by NWIIU_SHADER_LIST=1 (title_config.h).
//   NWIIU_SHADER_SCAN=0       skip the scan even when the marker is stale
//   NWIIU_SHADER_SCAN_THREADS worker threads (default min(4, cores-2))

#include "runtime/pipeline_list.h"
#include "runtime/shader_cache.h"
#include "runtime/shader_scan.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace nwii::runtime::firstlaunch {

// The register-variant file that sits next to the signatures (<sigs>.nwvr, optional).
std::filesystem::path variants_path(const std::filesystem::path& sigs);

// Marker text for this build + list + signatures + gate configuration.
std::string marker(std::string_view stamp, const std::filesystem::path& list,
                   const std::filesystem::path& sigs);
std::filesystem::path marker_path(const std::filesystem::path& cache_dir);
bool needs_scan(const std::filesystem::path& cache_dir, const std::string& want);

struct Outcome {
    bool ran = false;        // the scan ran this launch
    bool skipped = false;    // marker matched
    std::string why;         // refusal / skip reason ("" = ok)
    uint64_t ms = 0;
    scan::Report report;
    std::shared_ptr<plist::PsCatalog> catalog;
    std::string marker_pending;  // defer_marker: the marker to commit once the prewarm completed
};

struct Request {
    std::filesystem::path title_root, cache_dir, list, sigs;
    scan::Profile profile;
    std::string stamp;
    unsigned threads = 0;  // 0 = default
    shcache::StageTranslators stages;  // replaceable for tests
    bool force = false;    // ignore the marker
    bool defer_marker = false;  // success leaves Outcome::marker_pending instead of writing it
};

// Runs the scan when needed and writes the marker on success (or leaves it in
// Outcome::marker_pending, defer_marker). Feeds progress::counters()
// scan_done/scan_total. Never throws for content.
Outcome run(const Request& req);

// Writes the marker (temp file + rename: never half a marker).
bool commit_marker(const std::filesystem::path& cache_dir, const std::string& text);
// After the prewarm that used the scan's catalog: commits a pending marker when
// that prewarm completed (no record cut by the deadline or a cancel). True =
// committed.
bool commit_after_prewarm(const std::string& marker_pending, const shcache::PrewarmResult& prewarm,
                          const std::filesystem::path& cache_dir);

// One log line: SHADER-PREPARE-SCAN ...
std::string log_line(const Outcome& o);

}  // namespace nwii::runtime::firstlaunch

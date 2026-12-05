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
};

struct Request {
    std::filesystem::path title_root, cache_dir, list, sigs;
    scan::Profile profile;
    std::string stamp;
    unsigned threads = 0;  // 0 = default
    shcache::StageTranslators stages;  // replaceable for tests
    bool force = false;    // ignore the marker
};

// Runs the scan when needed and writes the marker on success. Feeds
// progress::counters() scan_done/scan_total. Never throws for content.
Outcome run(const Request& req);

// One log line: SHADER-PREPARE-SCAN ...
std::string log_line(const Outcome& o);

}  // namespace nwii::runtime::firstlaunch

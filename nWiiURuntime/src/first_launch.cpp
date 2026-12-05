#include "runtime/first_launch.h"

#include "runtime/compile_progress.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <thread>

namespace nwii::runtime::firstlaunch {
namespace {

uint64_t file_fnv(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return 0;
    std::string bytes((std::istreambuf_iterator<char>(in)), {});
    return shcache::fnv64(bytes.data(), bytes.size());
}

}  // namespace

std::filesystem::path variants_path(const std::filesystem::path& sigs) {
    if (sigs.empty()) return {};
    auto p = sigs;
    p.replace_extension(".nwvr");
    return p;
}

std::string marker(std::string_view stamp, const std::filesystem::path& list,
                   const std::filesystem::path& sigs) {
    // Gate salt: the stage keys of a fixed dummy program carry every
    // output-changing gate (and the stamp), so a gate change rescans.
    static const std::vector<uint8_t> dummy{0x4E, 0x57, 0x49, 0x49};
    const auto ps = shcache::ps_stage_key(dummy, stamp);
    const auto vs = shcache::vs_stage_key(dummy, {}, {}, stamp);
    char buf[512];
    std::snprintf(buf, sizeof buf, "NWSK 1 stamp=%.*s list=%016llx sigs=%016llx vars=%016llx salt=%s%s\n",
                  static_cast<int>(stamp.size()), stamp.data(),
                  static_cast<unsigned long long>(file_fnv(list)),
                  static_cast<unsigned long long>(file_fnv(sigs)),
                  static_cast<unsigned long long>(file_fnv(variants_path(sigs))), ps.hex().c_str(),
                  vs.hex().c_str());
    return buf;
}

std::filesystem::path marker_path(const std::filesystem::path& cache_dir) {
    return cache_dir / "scan" / "inproc.nwsk";
}

bool needs_scan(const std::filesystem::path& cache_dir, const std::string& want) {
    std::ifstream in(marker_path(cache_dir), std::ios::binary);
    if (!in) return true;
    std::string have((std::istreambuf_iterator<char>(in)), {});
    return have != want;
}

Outcome run(const Request& req) {
    Outcome o;
    const std::string want = marker(req.stamp, req.list, req.sigs);
    if (!req.force && !needs_scan(req.cache_dir, want)) {
        o.skipped = true;
        o.why = "marker";
        return o;
    }
    if (req.title_root.empty()) {
        o.why = "no title root";
        return o;
    }
    auto& c = progress::counters();
    o.catalog = std::make_shared<plist::PsCatalog>();
    scan::Options opt;
    opt.title_root = req.title_root;
    opt.profile = req.profile;
    opt.cache_dir = req.cache_dir;
    opt.stamp = req.stamp;
    const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
    opt.threads = req.threads != 0 ? req.threads : std::max(1u, std::min(4u, hw > 2 ? hw - 2 : 1u));
    opt.write_pairs = false;
    opt.signatures_file = req.sigs;
    if (const auto vp = variants_path(req.sigs); !vp.empty() && std::filesystem::exists(vp)) opt.variants_file = vp;
    opt.ps_catalog = o.catalog.get();
    opt.progress_done = &c.scan_done;
    opt.progress_total = &c.scan_total;
    opt.conformance = false;
    opt.stages = req.stages;
    const uint64_t t0 = progress::now_ms();
    o.report = scan::run_scan(opt);
    o.ms = progress::now_ms() - t0;
    o.ran = true;
    if (o.report.refused) {
        o.why = o.report.refusal;
        return o;
    }
    if (o.report.interrupted) {
        o.why = "interrupted";
        return o;
    }
    std::error_code ec;
    std::filesystem::create_directories(marker_path(req.cache_dir).parent_path(), ec);
    std::ofstream(marker_path(req.cache_dir), std::ios::binary | std::ios::trunc) << want;
    return o;
}

std::string log_line(const Outcome& o) {
    std::ostringstream s;
    const auto& r = o.report;
    s << "SHADER-PREPARE-SCAN ran=" << (o.ran ? 1 : 0) << " skipped=" << (o.skipped ? 1 : 0)
      << " ms=" << o.ms << " files=" << r.files_seen << " archives=" << r.archives
      << " archive_errors=" << r.archives_failed << " ps_catalog=" << r.ps_catalog
      << " vs_translated=" << r.vs_translated << " vs_cached=" << r.vs_cached
      << " sig_records=" << r.sig_records << " sig_matched=" << r.sig_matched
      << " variants=" << r.variants_built << "/" << r.variants_loaded
      << " index=" << r.index_entries << " failures=" << r.failures.size();
    if (!o.why.empty()) s << " why=\"" << o.why << "\"";
    return s.str();
}

}  // namespace nwii::runtime::firstlaunch

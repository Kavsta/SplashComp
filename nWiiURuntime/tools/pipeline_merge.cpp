// pmprep: merge pipeline journals into one deduplicated pipeline list, export
// vertex signatures, inspect a list, and count how many SHADER-LIVE log lines a
// list would have covered. Keys and pipeline state only: no shader binary is
// read into or written to any output (signature files carry fetch layouts and a
// program hash, never programs).
//
//   nwiiu_pipeline_merge merge --out LIST [--gates raster,formats|all|none]
//                              [--add LIST]... CACHE_DIR_OR_JOURNAL...
//   nwiiu_pipeline_merge sigs  --out FILE.nwsg CACHE_DIR...
//   nwiiu_pipeline_merge info  LIST
//   nwiiu_pipeline_merge coverage LIST LOG...
//
// A CACHE_DIR contributes pipelines.nwj + pipelines2.nwj (ids filled from its
// src/ blobs when present); a *.nwj file argument is read as one journal (ids
// stay empty unless the file sits in a cache dir that has the src/ blob).
#include "runtime/pipeline_list.h"

#include <cstdio>
#include <array>
#include <fstream>
#include <set>
#include <sstream>
#include <string>

using namespace nwii::runtime;

namespace {
int usage() {
    std::fprintf(stderr,
                 "usage: nwiiu_pipeline_merge merge --out LIST [--gates G] [--add LIST]... SRC...\n"
                 "       nwiiu_pipeline_merge sigs --out FILE CACHE_DIR...\n"
                 "       nwiiu_pipeline_merge info LIST\n"
                 "       nwiiu_pipeline_merge coverage LIST LOG...\n");
    return 3;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return usage();
    const std::string cmd = argv[1];
    if (cmd == "merge" || cmd == "sigs") {
        std::filesystem::path out;
        plist::Gates gates{true, true};
        std::vector<std::filesystem::path> inputs, lists;
        for (int i = 2; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "--out" && i + 1 < argc) out = argv[++i];
            else if (a == "--gates" && i + 1 < argc) {
                const auto g = plist::parse_gates(argv[++i]);
                if (!g) { std::fprintf(stderr, "bad --gates\n"); return 3; }
                gates = *g;
            } else if (a == "--add" && i + 1 < argc) lists.push_back(argv[++i]);
            else inputs.push_back(a);
        }
        if (out.empty()) return usage();
        if (cmd == "sigs") {
            std::vector<plist::SigRecord> all;
            for (const auto& d : inputs) {
                auto s = plist::signatures_from_cache(d);
                all.insert(all.end(), s.begin(), s.end());
            }
            std::vector<plist::SigRecord> prior;
            for (const auto& l : lists) {
                std::vector<plist::SigRecord> s;
                const auto why = plist::read_signatures(l, s);
                if (!why.empty()) { std::fprintf(stderr, "%s: %s\n", l.c_str(), why.c_str()); return 1; }
                all.insert(all.end(), s.begin(), s.end());
            }
            // dedupe by (program, signature)
            std::vector<plist::SigRecord> uniq;
            std::set<std::pair<shcache::ShaderKey, std::vector<std::array<uint32_t, 6>>>> seen;
            for (auto& r : all) {
                std::vector<std::array<uint32_t, 6>> sig;
                for (const auto& v : shcache::vertex_signature(r.inputs))
                    sig.push_back({v.semantic, v.components, v.dst_sel[0], v.dst_sel[1], v.dst_sel[2], v.dst_sel[3]});
                if (seen.insert({r.vs_program, sig}).second) uniq.push_back(std::move(r));
            }
            if (!plist::write_signatures(out, uniq)) { std::fprintf(stderr, "write failed\n"); return 1; }
            std::printf("signatures=%zu -> %s\n", uniq.size(), out.c_str());
            return 0;
        }
        std::vector<std::vector<shcache::PipelineRecord>> sources, from_lists;
        for (const auto& l : lists) {
            std::vector<shcache::PipelineRecord> recs;
            const auto why = plist::read_list(l, recs);
            if (!why.empty()) { std::fprintf(stderr, "%s: %s (skipped)\n", l.c_str(), why.c_str()); continue; }
            from_lists.push_back(std::move(recs));
        }
        size_t raw = 0;
        for (const auto& in : inputs) {
            std::vector<shcache::PipelineRecord> recs;
            if (std::filesystem::is_directory(in)) {
                recs = plist::read_cache_dir(in);
            } else {
                const bool ext = in.filename() == "pipelines2.nwj";
                recs = shcache::PipelineJournal(in, ext).read();
                for (auto& r : recs) plist::fill_ids(in.parent_path(), r);
            }
            raw += recs.size();
            sources.push_back(std::move(recs));
        }
        // local cache dirs first: their translation keys resolve on this box
        for (auto& l : from_lists) sources.push_back(std::move(l));
        // csshaderlist H: records whose own dir lacks the src blob (journals
        // copied from another box, older lists) take ps_full from any input
        // cache dir holding the same translation key.
        std::vector<std::filesystem::path> dirs;
        for (const auto& in : inputs)
            dirs.push_back(std::filesystem::is_directory(in) ? std::filesystem::path(in)
                                                             : std::filesystem::path(in).parent_path());
        size_t cross = 0;
        for (auto& src : sources)
            for (auto& r : src)
                if ((r.ps_full.lo | r.ps_full.hi) == 0 && plist::fill_ids_any(dirs, r)) ++cross;
        std::printf("ps_full filled from other dirs: %zu\n", cross);
        const auto merged = plist::merge(sources);
        const auto kept = plist::filter(merged, gates);
        size_t with_ids = 0, raster = 0, fmt = 0, with_full = 0;
        for (const auto& r : kept) {
            with_ids += (r.vs_id.lo | r.vs_id.hi | r.ps_id.lo | r.ps_id.hi) != 0;
            with_full += (r.ps_full.lo | r.ps_full.hi) != 0;
            raster += r.raster_key != 0;
            fmt += r.format_pack != 0;
        }
        if (!plist::write_list(out, kept, gates)) { std::fprintf(stderr, "write failed\n"); return 1; }
        std::printf("merged raw=%zu unique=%zu kept=%zu pruned_by_gates=%zu (gates raster=%d formats=%d) with_ids=%zu "
                    "with_ps_full=%zu raster=%zu formats=%zu -> %s\n",
                    raw, merged.size(), kept.size(), merged.size() - kept.size(), gates.raster, gates.formats,
                    with_ids, with_full, raster, fmt, out.c_str());
        return 0;
    }
    if (cmd == "info" && argc == 3) {
        std::vector<shcache::PipelineRecord> recs;
        plist::ListInfo info;
        const auto why = plist::read_list(argv[2], recs, &info);
        size_t with_ids = 0, with_full = 0, raster = 0, fmt = 0;
        for (const auto& r : recs) {
            with_ids += (r.vs_id.lo | r.vs_id.hi | r.ps_id.lo | r.ps_id.hi) != 0;
            with_full += (r.ps_full.lo | r.ps_full.hi) != 0;
            raster += r.raster_key != 0;
            fmt += r.format_pack != 0;
        }
        std::printf("list_version=%u key_version=%u format=%u gates=%u count=%llu with_ids=%zu with_ps_full=%zu "
                    "raster=%zu formats=%zu %s\n", info.list_version,
                    info.key_version, info.format_version, info.gate_bits,
                    static_cast<unsigned long long>(info.count), with_ids, with_full, raster, fmt,
                    why.empty() ? "ok" : why.c_str());
        return why.empty() ? 0 : 1;
    }
    if (cmd == "coverage" && argc >= 4) {
        std::vector<shcache::PipelineRecord> recs;
        const auto why = plist::read_list(argv[2], recs);
        if (!why.empty()) { std::fprintf(stderr, "%s\n", why.c_str()); return 1; }
        for (int i = 3; i < argc; ++i) {
            std::ifstream in(argv[i]);
            std::stringstream ss;
            ss << in.rdbuf();
            const auto c = plist::coverage(plist::parse_live_lines(ss.str()), recs);
            std::printf("%s: live pipelines=%zu covered(base hash+blend)=%zu | exact=%zu covered=%zu | live translates=%zu covered=%zu\n",
                        argv[i], c.pipelines, c.pipelines_covered, c.pipelines_exact,
                        c.pipelines_exact_covered, c.translates, c.translates_covered);
        }
        return 0;
    }
    return usage();
}

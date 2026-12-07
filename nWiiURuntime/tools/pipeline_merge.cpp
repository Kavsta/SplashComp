// pmprep: merge pipeline journals into one deduplicated pipeline list, export
// vertex signatures, inspect a list, and count how many SHADER-LIVE log lines a
// list would have covered. Keys and pipeline state only: no shader binary is
// read into or written to any output (signature files carry fetch layouts and a
// program hash, never programs).
//
//   nwiiu_pipeline_merge merge --out LIST [--gates raster,formats|all|none]
//                              [--add LIST]... [--keep-unresolved] CACHE_DIR_OR_JOURNAL...
//   nwiiu_pipeline_merge sigs  --out FILE.nwsg CACHE_DIR...
//   nwiiu_pipeline_merge info  LIST
//   nwiiu_pipeline_merge coverage LIST LOG...
//   nwiiu_pipeline_merge tiers --list LIST --out FILE.nwpr [--keep FILE.nwpr] [--hash-tags] TAG=CACHE_DIR...
//       prewarm priority tiers (NWIIU_SHADER_PREWARM_PRIORITY): per TAG the list records that CACHE_DIR's
//       journals used (identities only; --hash-tags stores plist::room_tag(TAG), what the `auto` spec looks up,
//       so the shipped file holds no room names); --keep carries the tags of an earlier file over (ids the list lacks dropped).
//   nwiiu_pipeline_merge check --list LIST --index st_index.nwsi [--variants F.nwvr] [--drop-unresolved] [--dry-run]
//       harvest check: every list record's vs_id must be in the stage index of the scan a player's first launch
//       runs; a register variant the scan did not rebuild is dropped with the records that need it (printed).
//
// A CACHE_DIR contributes pipelines.nwj + pipelines2.nwj (ids filled from its
// src/ blobs when present); a *.nwj file argument is read as one journal (ids
// stay empty unless the file sits in a cache dir that has the src/ blob).
#include "runtime/env_profile.h"
#include "runtime/pipeline_list.h"
#include "runtime/latte_shader.h"
#include "runtime/shader_cache.h"

#include <cstdio>
#include <cstdlib>
#include <array>
#include <map>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <string>

using namespace nwii::runtime;

namespace {
int usage() {
    std::fprintf(stderr,
                 "usage: nwiiu_pipeline_merge merge --out LIST [--gates G] [--add LIST]... [--keep-unresolved] SRC...\n"
                 "       nwiiu_pipeline_merge sigs --out FILE CACHE_DIR...\n"
                 "       nwiiu_pipeline_merge tiers --list LIST --out FILE.nwpr [--keep FILE.nwpr] [--hash-tags] TAG=CACHE_DIR...\n"
                 "       nwiiu_pipeline_merge info LIST\n"
                 "       nwiiu_pipeline_merge coverage LIST LOG...\n"
                 "       nwiiu_pipeline_merge vsdiag LIST INDEX_FILE SIGS_FILE SRC_CACHE_DIR\n"
                 "       nwiiu_pipeline_merge check --list LIST --index INDEX_FILE [--variants F.nwvr] [--drop-unresolved] [--dry-run]\n");
    return 3;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return usage();
    // csshaderlist H: the stage ids (vs_id, ps_full) depend on the title's
    // gates (NWIIU_SPI_MAP, NWIIU_CUBE, NWIIU_SHADER_MASK). Apply the title
    // profile exactly as the game does, so harvested ids match the runtime's.
    nwii::runtime::envprofile::apply(
        std::getenv("NWIIU_PROFILE"), [](const char* k) { return std::getenv(k); },
        [](const char* k, const char* v) { setenv(k, v, 0); });
    const std::string cmd = argv[1];
    if (cmd == "merge" || cmd == "sigs") {
        std::filesystem::path out;
        plist::Gates gates{true, true};
        std::vector<std::filesystem::path> inputs, lists;
        bool keep_unresolved = false;
        for (int i = 2; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "--out" && i + 1 < argc) out = argv[++i];
            else if (a == "--keep-unresolved") keep_unresolved = true;
            else if (a == "--gates" && i + 1 < argc) {
                const auto g = plist::parse_gates(argv[++i]);
                if (!g) { std::fprintf(stderr, "bad --gates\n"); return 3; }
                gates = *g;
            } else if (a == "--add" && i + 1 < argc) lists.push_back(argv[++i]);
            else inputs.push_back(a);
        }
        if (out.empty()) return usage();
        // an input that is not there is a typo or a missing harvest dir: refuse, the output would be
        // written without it and look complete
        for (const auto& in : inputs) {
            std::error_code ec;
            if (!std::filesystem::exists(in, ec)) {
                std::fprintf(stderr, "%s: no such cache dir or journal\n", in.c_str());
                return 1;
            }
        }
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
            // dedupe by (program, signature), sorted: input order does not change the bytes
            const auto uniq = plist::canonical_signatures(std::move(all));
            if (!plist::write_signatures(out, uniq)) { std::fprintf(stderr, "write failed\n"); return 1; }
            std::printf("signatures=%zu -> %s\n", uniq.size(), out.c_str());
            return 0;
        }
        std::vector<std::vector<shcache::PipelineRecord>> sources, from_lists;
        for (const auto& l : lists) {
            std::vector<shcache::PipelineRecord> recs;
            const auto why = plist::read_list(l, recs);
            // the harvest passes the current list as --add and replaces it with the output: skipping an
            // unreadable one (old version, damaged) would silently drop every record it carried
            if (!why.empty()) { std::fprintf(stderr, "%s: %s\n", l.c_str(), why.c_str()); return 1; }
            from_lists.push_back(std::move(recs));
        }
        std::printf("ids under profile=%s cube=%d shader_mask=%d spi_map=%d\n",
                    std::getenv("NWIIU_PROFILE") ? std::getenv("NWIIU_PROFILE") : "(none)",
                    latte_cube_enabled() ? 1 : 0, latte_shader_mask_enabled() ? 1 : 0,
                    latte_spi_map_enabled() ? 1 : 0);
        std::vector<std::filesystem::path> dirs;
        for (const auto& in : inputs)
            dirs.push_back(std::filesystem::is_directory(in) ? std::filesystem::path(in)
                                                             : std::filesystem::path(in).parent_path());
        size_t raw = 0, cross = 0, no_src = 0;
        for (size_t i = 0; i < inputs.size(); ++i) {
            const std::filesystem::path in = inputs[i];
            std::vector<shcache::PipelineRecord> recs;
            if (std::filesystem::is_directory(in)) {
                recs = plist::merge({shcache::PipelineJournal(in / "pipelines.nwj").read(),
                                     shcache::PipelineJournal(in / "pipelines2.nwj", true).read()});
            } else {
                recs = shcache::PipelineJournal(in, in.filename() == "pipelines2.nwj").read();
            }
            // ids always recomputed under the profile: own dir first, then any
            // input dir holding the same translation key (box 3 journal copies);
            // a record with no src blob anywhere can never match a player's
            // pipelines and is skipped (--keep-unresolved lists it anyway)
            raw += recs.size();
            const auto got = plist::resolve_harvest_ids(recs, i, dirs, !keep_unresolved);
            cross += got.cross;
            no_src += got.unresolved;
            sources.push_back(std::move(recs));
        }
        std::printf("ids from another dir's src: %zu, no src anywhere (%s): %zu\n", cross,
                    keep_unresolved ? "stored ids kept" : "skipped", no_src);
        // local cache dirs win a record an --add list holds too (their ids are recomputed under the
        // profile on this box); the output does not depend on the argument order
        const auto merged = plist::merge_canonical(sources, from_lists);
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
    if (cmd == "tiers") {
        std::filesystem::path list_file, out, keep;
        bool hash_tags = false;
        std::vector<std::pair<std::string, std::filesystem::path>> tags;
        for (int i = 2; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "--list" && i + 1 < argc) list_file = argv[++i];
            else if (a == "--out" && i + 1 < argc) out = argv[++i];
            else if (a == "--keep" && i + 1 < argc) keep = argv[++i];
            else if (a == "--hash-tags") hash_tags = true;
            else if (const auto eq = a.find('='); eq != std::string::npos && eq > 0) {
                tags.emplace_back(a.substr(0, eq), a.substr(eq + 1));
            } else return usage();
        }
        if (list_file.empty() || out.empty()) return usage();
        std::vector<shcache::PipelineRecord> list;
        if (const auto why = plist::read_list(list_file, list); !why.empty()) {
            std::fprintf(stderr, "%s: %s\n", list_file.c_str(), why.c_str());
            return 1;
        }
        plist::PriorityTags all;
        if (!keep.empty()) {
            if (const auto why = plist::read_priority(keep, all); !why.empty()) {
                std::fprintf(stderr, "%s: %s\n", keep.c_str(), why.c_str());
                return 1;
            }
            if (const size_t gone = plist::prune_priority(all, list); gone != 0) {
                std::printf("kept tags: %zu ids not in the list dropped\n", gone);
            }
        }
        for (const auto& [tag, dir] : tags) {
            const auto recs = plist::merge({shcache::PipelineJournal(dir / "pipelines.nwj").read(),
                                            shcache::PipelineJournal(dir / "pipelines2.nwj", true).read()});
            const std::string stored = hash_tags ? plist::room_tag(tag) : tag;
            all[stored] = plist::priority_ids(recs, list);
            std::printf("tier %s: %zu journal records, %zu in the list\n", stored.c_str(), recs.size(),
                        all[stored].size());
        }
        if (!plist::write_priority(out, all)) { std::fprintf(stderr, "write failed\n"); return 1; }
        std::printf("tiers=%zu list=%zu -> %s\n", all.size(), list.size(), out.c_str());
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
    if (cmd == "check") {
        std::filesystem::path list, index, vars;
        bool drop_unresolved = false, dry = false;
        for (int i = 2; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "--list" && i + 1 < argc) list = argv[++i];
            else if (a == "--index" && i + 1 < argc) index = argv[++i];
            else if (a == "--variants" && i + 1 < argc) vars = argv[++i];
            else if (a == "--drop-unresolved") drop_unresolved = true;
            else if (a == "--dry-run") dry = true;
            else return usage();
        }
        if (list.empty() || index.empty()) return usage();
        std::vector<shcache::PipelineRecord> recs;
        plist::ListInfo info;
        if (const auto why = plist::read_list(list, recs, &info); !why.empty()) {
            std::fprintf(stderr, "check: %s: %s\n", list.c_str(), why.c_str());
            return 1;
        }
        std::string text;
        {
            std::ifstream in(index, std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(in), {});
        }
        plist::StageIndex idx;
        const auto stamp = plist::StageIndex::stamp_of(text);
        if (!stamp || !idx.parse(text, *stamp)) {
            std::fprintf(stderr, "check: %s is not a stage index: nothing changed\n", index.c_str());
            return 1;
        }
        const auto ids = idx.vs_ids();
        if (ids.empty()) {
            std::fprintf(stderr, "check: %s has no vertex stages (scan failed?): nothing changed\n", index.c_str());
            return 1;
        }
        std::vector<plist::VariantRecord> variants;
        if (!vars.empty() && std::filesystem::exists(vars)) {
            if (const auto why = plist::read_variants(vars, variants); !why.empty()) {
                std::fprintf(stderr, "check: %s: %s: nothing changed\n", vars.c_str(), why.c_str());
                return 1;
            }
        }
        const auto c = plist::check_variants(recs, variants, ids, drop_unresolved);
        for (const auto& l : c.lines) std::printf("check: %s\n", l.c_str());
        std::printf("check: index vs=%zu variants %zu -> %zu (dropped %zu, not rebuilt) records %zu -> %zu "
                    "(checked %zu, dropped with variants %zu, unresolved %zu, unresolved dropped %zu)%s\n",
                    ids.size(), c.variants_in, c.variants_in - c.variants_dropped, c.variants_dropped, c.records_in,
                    recs.size(), c.records_checked, c.records_dropped_variant, c.records_unresolved,
                    c.records_dropped_unresolved, dry ? " [dry run: files unchanged]" : "");
        if (dry || (c.variants_dropped == 0 && c.records_dropped_unresolved == 0)) return 0;
        if (!plist::write_list(list, recs, plist::Gates::from_bits(info.gate_bits))) {
            std::fprintf(stderr, "check: write %s failed\n", list.c_str());
            return 1;
        }
        if (c.variants_dropped != 0 && !plist::write_variants(vars, variants)) {
            std::fprintf(stderr, "check: write %s failed\n", vars.c_str());
            return 1;
        }
        return 0;
    }
    // csshaderlist R: why list records do not resolve their VS through the
    // first-launch scan's stage index (keys and counts only).
    if (cmd == "vsdiag" && argc == 6) {
        std::vector<shcache::PipelineRecord> recs;
        if (const auto why = plist::read_list(argv[2], recs); !why.empty()) {
            std::fprintf(stderr, "%s\n", why.c_str());
            return 1;
        }
        std::set<std::string> index_vs;
        {
            std::ifstream in(argv[3]);
            std::string tag, id, key;
            std::string line;
            while (std::getline(in, line)) {
                std::istringstream ls(line);
                if (ls >> tag >> id >> key && tag == "V") index_vs.insert(id);
            }
        }
        std::vector<plist::SigRecord> sigs;
        plist::read_signatures(argv[4], sigs);
        std::set<shcache::ShaderKey> sig_programs;
        for (const auto& r : sigs) sig_programs.insert(r.vs_program);
        shcache::ShaderDiskCache disk(argv[5]);
        struct Miss { size_t records = 0; bool in_sigs = false; uint32_t semantics = 0; size_t sig = 0; };
        std::map<shcache::ShaderKey, Miss> by_program;
        size_t current = 0, found = 0, missing = 0, no_src = 0, id_differs = 0;
        std::set<shcache::ShaderKey> distinct, distinct_found;
        for (const auto& r : recs) {
            if ((r.ps_full.lo | r.ps_full.hi) == 0) continue;
            ++current;
            distinct.insert(r.vs_id);
            if (index_vs.count(r.vs_id.hex())) {
                ++found;
                distinct_found.insert(r.vs_id);
                continue;
            }
            ++missing;
            shcache::ShaderSource src;
            if (!disk.load_source(r.key, src)) {
                ++no_src;
                continue;
            }
            const auto inputs = latte_vertex_inputs(src.fetch_program, src.vs_regs);
            const auto sig = shcache::vertex_signature(inputs);
            if (!(shcache::vs_stage_id(src.vs_program, src.vs_regs, sig) == r.vs_id)) ++id_differs;
            auto& m = by_program[shcache::program_id(src.vs_program)];
            ++m.records;
            m.in_sigs = sig_programs.count(shcache::program_id(src.vs_program)) != 0;
            m.semantics = src.vs_regs.size() > 16 ? src.vs_regs[16] : 0;
            m.sig = sig.size();
        }
        std::printf("records with ps_full=%zu vs found=%zu missing=%zu (no src here=%zu, stored id differs=%zu) "
                    "distinct vs ids=%zu found=%zu index V=%zu sig records=%zu sig programs=%zu\n",
                    current, found, missing, no_src, id_differs, distinct.size(), distinct_found.size(),
                    index_vs.size(), sigs.size(), sig_programs.size());
        for (const auto& [prog, m] : by_program)
            std::printf("  missing vs program %s records=%zu in_sigs=%d semantics=%u fetch_inputs=%zu\n",
                        prog.hex().c_str(), m.records, m.in_sigs ? 1 : 0, m.semantics, m.sig);
        return 0;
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

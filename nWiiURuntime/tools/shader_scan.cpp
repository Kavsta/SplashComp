// Offline static shader scanner (no GPU, no game window).
//
//   nwiiu_shader_scan --title-root DIR --profile configs/<game>.toml
//       [--cache DIR] [--threads N] [--dry-run] [--report]
//       [--signatures-from CACHE_DIR] [--verify-journal CACHE_DIR] [--no-pairs]
//       [--variants F.nwvr] [--emit-variants F.nwvr (with --verify-journal)]
//       [--check-list LIST.nwpl [--check-write] [--drop-unresolved]]
//
// --check-list: the harvest check. Scans exactly like a player's first launch (PS catalog, no pairs, no
// conformance; with --signatures-file / --variants), then resolves every list record like the runtime: VS
// through the written stage index, PS through the catalog (match_ps). Prints one line per variant the scan
// did not rebuild and per unresolved id, and a "check:" summary. --check-write rewrites the list (and the
// --variants file) without the dropped variants and their records; --drop-unresolved also drops unresolved
// records. Exit 1 when the list, index or variants cannot be read (nothing changed).
//
// Exit codes: 0 ok, 2 refused (profile without [shader_scan], bad profile, debug
// env set), 3 usage.
#include "runtime/env_profile.h"
#include "runtime/pipeline_list.h"
#include "runtime/shader_scan.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

int main(int argc, char** argv) {
    using namespace nwii::runtime;
    // NWIIU_PROFILE=<title profile>: stage ids and keys follow the title's gates (NWIIU_SPI_MAP, ...) exactly as the
    // game computes them; needed for --emit-variants so harvested ids match a player's run.
    envprofile::apply(std::getenv("NWIIU_PROFILE"), [](const char* k) { return std::getenv(k); },
                      [](const char* k, const char* v) { setenv(k, v, 0); });
    scan::Options opt;
    std::filesystem::path profile_path;
    bool print_report = false;
    std::filesystem::path check_list;
    bool check_write = false, drop_unresolved = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--title-root") opt.title_root = next();
        else if (a == "--profile") profile_path = next();
        else if (a == "--cache") opt.cache_dir = next();
        else if (a == "--threads") opt.threads = static_cast<unsigned>(std::strtoul(next(), nullptr, 10));
        else if (a == "--dry-run") opt.dry_run = true;
        else if (a == "--report") print_report = true;
        else if (a == "--no-pairs") opt.write_pairs = false;
        else if (a == "--signatures-from") opt.signatures_from = next();
        else if (a == "--verify-journal") opt.verify_journal = next();
        else if (a == "--signatures-file") opt.signatures_file = next();
        else if (a == "--variants") opt.variants_file = next();
        else if (a == "--emit-variants") opt.emit_variants = next();
        else if (a == "--variant-max") opt.variant_max_words = std::strtoul(next(), nullptr, 10);
        else if (a == "--no-index") opt.write_index = false;
        else if (a == "--check-list") check_list = next();
        else if (a == "--check-write") check_write = true;
        else if (a == "--drop-unresolved") drop_unresolved = true;
        else {
            std::fprintf(stderr,
                         "usage: nwiiu_shader_scan --title-root DIR --profile TOML [--cache DIR] "
                         "[--threads N] [--dry-run] [--report] [--signatures-from DIR] "
                         "[--verify-journal DIR] [--no-pairs] [--signatures-file F.nwsg] [--no-index] [--variants F.nwvr] [--emit-variants F.nwvr --verify-journal DIR [--variant-max N]] "
                         "[--check-list LIST [--check-write] [--drop-unresolved]]\n");
            return 3;
        }
    }
    if (opt.title_root.empty() || profile_path.empty()) {
        std::fprintf(stderr, "nwiiu_shader_scan: --title-root and --profile are required\n");
        return 3;
    }
    if (opt.variant_max_words == 0 || opt.variant_max_words > plist::kMaxVariantEdits) {
        std::fprintf(stderr, "nwiiu_shader_scan: --variant-max must be 1..%zu (a variant file holds at most that many edits per record)\n",
                     plist::kMaxVariantEdits);
        return 3;
    }
    if (!opt.emit_variants.empty() && opt.verify_journal.empty()) {  // would run a full scan and emit nothing
        std::fprintf(stderr, "nwiiu_shader_scan: --emit-variants needs --verify-journal DIR\n");
        return 3;
    }
    if (opt.cache_dir.empty()) opt.cache_dir = shcache::ShaderCache::default_dir();
    const auto loaded = scan::load_profile(profile_path);
    if (!loaded.profile) {
        std::fprintf(stderr, "nwiiu_shader_scan: %s\n", loaded.error.c_str());
        return 2;
    }
    opt.profile = *loaded.profile;
    plist::PsCatalog catalog;
    if (!check_list.empty()) {  // first-launch mode (runtime/first_launch.cpp)
        opt.ps_catalog = &catalog;
        opt.write_pairs = false;
        opt.conformance = false;
        opt.write_index = true;
        opt.dry_run = false;
    }
    const auto rep = scan::run_scan(opt);
    if (rep.refused) {
        std::fprintf(stderr, "nwiiu_shader_scan: refused: %s\n", rep.refusal.c_str());
        return 2;
    }
    const std::string text = rep.text();
    std::fputs(text.c_str(), print_report || opt.dry_run ? stdout : stderr);
    if (!opt.emit_variants.empty() && !rep.emit_error.empty()) {
        std::fprintf(stderr, "nwiiu_shader_scan: emit-variants: %s\n", rep.emit_error.c_str());
        return 1;
    }
    if (check_list.empty()) return 0;

    std::vector<shcache::PipelineRecord> recs;
    plist::ListInfo info;
    if (const auto why = plist::read_list(check_list, recs, &info); !why.empty()) {
        std::fprintf(stderr, "check: %s: %s\n", check_list.c_str(), why.c_str());
        return 1;
    }
    plist::StageIndex idx;
    {
        std::ifstream in(plist::StageIndex::path(opt.cache_dir), std::ios::binary);
        const std::string itext((std::istreambuf_iterator<char>(in)), {});
        const auto stamp = plist::StageIndex::stamp_of(itext);
        if (!stamp || !idx.parse(itext, *stamp) || idx.vs_ids().empty()) {
            std::fprintf(stderr, "check: the scan wrote no usable stage index: nothing changed\n");
            return 1;
        }
    }
    std::vector<plist::VariantRecord> variants;
    if (!opt.variants_file.empty() && std::filesystem::exists(opt.variants_file)) {
        if (const auto why = plist::read_variants(opt.variants_file, variants); !why.empty()) {
            std::fprintf(stderr, "check: %s: %s: nothing changed\n", opt.variants_file.c_str(), why.c_str());
            return 1;
        }
    }
    const auto c = plist::check_variants(recs, variants, idx.vs_ids(), drop_unresolved, &catalog);
    for (const auto& l : c.lines) std::printf("check: %s\n", l.c_str());
    std::printf("check: index vs=%zu ps_catalog=%zu variants %zu -> %zu (dropped %zu, not rebuilt) records %zu -> %zu "
                "(checked %zu, dropped with variants %zu, unresolved vs %zu ps %zu, unresolved dropped %zu)%s\n",
                idx.vs_ids().size(), catalog.variants(), c.variants_in, c.variants_in - c.variants_dropped,
                c.variants_dropped, c.records_in, recs.size(), c.records_checked, c.records_dropped_variant,
                c.records_unresolved, c.records_unresolved_ps, c.records_dropped_unresolved,
                check_write ? "" : " [files unchanged: no --check-write]");
    if (!check_write || (c.variants_dropped == 0 && c.records_dropped_unresolved == 0)) return 0;
    if (!plist::write_list(check_list, recs, plist::Gates::from_bits(info.gate_bits))) {
        std::fprintf(stderr, "check: write %s failed\n", check_list.c_str());
        return 1;
    }
    if (c.variants_dropped != 0 && !plist::write_variants(opt.variants_file, variants)) {
        std::fprintf(stderr, "check: write %s failed\n", opt.variants_file.c_str());
        return 1;
    }
    return 0;
}

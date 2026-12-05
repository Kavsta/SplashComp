// Offline static shader scanner (no GPU, no game window).
//
//   nwiiu_shader_scan --title-root DIR --profile configs/<game>.toml
//       [--cache DIR] [--threads N] [--dry-run] [--report]
//       [--signatures-from CACHE_DIR] [--verify-journal CACHE_DIR] [--no-pairs]
//       [--variants F.nwvr] [--emit-variants F.nwvr (with --verify-journal)]
//
// Exit codes: 0 ok, 2 refused (profile without [shader_scan], bad profile, debug
// env set), 3 usage.
#include "runtime/env_profile.h"
#include "runtime/shader_scan.h"

#include <cstdio>
#include <cstdlib>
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
        else {
            std::fprintf(stderr,
                         "usage: nwiiu_shader_scan --title-root DIR --profile TOML [--cache DIR] "
                         "[--threads N] [--dry-run] [--report] [--signatures-from DIR] "
                         "[--verify-journal DIR] [--no-pairs] [--signatures-file F.nwsg] [--no-index] [--variants F.nwvr] [--emit-variants F.nwvr --verify-journal DIR [--variant-max N]]\n");
            return 3;
        }
    }
    if (opt.title_root.empty() || profile_path.empty()) {
        std::fprintf(stderr, "nwiiu_shader_scan: --title-root and --profile are required\n");
        return 3;
    }
    if (opt.cache_dir.empty()) opt.cache_dir = shcache::ShaderCache::default_dir();
    const auto loaded = scan::load_profile(profile_path);
    if (!loaded.profile) {
        std::fprintf(stderr, "nwiiu_shader_scan: %s\n", loaded.error.c_str());
        return 2;
    }
    opt.profile = *loaded.profile;
    const auto rep = scan::run_scan(opt);
    if (rep.refused) {
        std::fprintf(stderr, "nwiiu_shader_scan: refused: %s\n", rep.refusal.c_str());
        return 2;
    }
    const std::string text = rep.text();
    std::fputs(text.c_str(), print_report || opt.dry_run ? stdout : stderr);
    return 0;
}

// Static shader scanner: determinism (D), profile gating (G), report and
// robustness (R), harvest/verify (H). Synthetic archives only.
#include "runtime/nw4f_bfsha.h"
#include "support/gfd_builder.h"
#include "support/rpx_builder.h"
#include "runtime/pipeline_list.h"
#include "runtime/pm4_shader.h"
#include "runtime/shader_cache.h"
#include "runtime/shader_scan.h"
#include "support/fsha_builder.h"
#include "support/latte_fixtures.h"
#include "test_support.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sys/wait.h>

#include <zlib.h>

namespace {
using namespace nwii::runtime;
using namespace nwii::runtime::scan;
namespace fx = latte_fx;

int g_checks = 0;
void check(bool ok, const char* msg) {
    ++g_checks;
    test::require(ok, msg);
}
std::string g_tool;
std::string g_merge_tool;  // nwiiu_pipeline_merge (second argument; CLI checks skipped without it)

void write_bytes(const std::filesystem::path& p, const std::vector<uint8_t>& b) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary | std::ios::trunc)
        .write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

Profile profile() {
    Profile p;
    p.containers = {"nw4f_bfsha"};
    p.roots = {"content/shaders"};
    p.compression = {"lz11_wrapped", "none"};
    return p;
}

uint32_t units(const std::vector<uint8_t>& p) { return static_cast<uint32_t>(p.size() / 8); }

// stage helpers with real, translatable programs
fsha::StageSpec vs_stage(uint32_t variant = 0, uint32_t semantic = 0) {
    const auto p = fx::vertex_program(variant);
    return {2, fsha::vs_dl(units(p), {semantic}), p};
}
fsha::StageSpec ps_stage(bool sample = false, uint32_t export_word = 0x14000002) {
    const auto p = sample ? fx::sample_program() : fx::pixel_program();
    return {5, fsha::ps_dl(units(p), export_word), p};
}

// archive A: 2 VS, 2 PS, 3 programs (one shared VS)
fsha::Spec archive_a() {
    fsha::Spec s;
    s.name = "alpha";
    s.stages = {vs_stage(0), vs_stage(3), ps_stage(false), ps_stage(true)};
    s.programs = {{0, 2}, {0, 3}, {1, 2}};
    return s;
}
// archive B: shares PS with A, one new VS
fsha::Spec archive_b() {
    fsha::Spec s;
    s.name = "beta";
    s.stages = {vs_stage(5), ps_stage(false)};
    s.programs = {{0, 1}};
    return s;
}

void make_title(const std::filesystem::path& root, bool compressed = true) {
    const auto put = [&](const char* name, const fsha::Spec& spec) {
        const auto raw = fsha::build(spec);
        write_bytes(root / "content/shaders" / (std::string(name) + (compressed ? ".bfsha.lz" : ".bfsha")),
                    compressed ? fsha::lz11_wrap(raw) : raw);
    };
    put("alpha", archive_a());
    put("beta", archive_b());
}

Options options(const std::filesystem::path& title, const std::filesystem::path& cache) {
    Options o;
    o.title_root = title;
    o.cache_dir = cache;
    o.profile = profile();
    o.stamp = "scanstamp";
    return o;
}

std::map<std::string, std::string> tree(const std::filesystem::path& dir, const char* sub) {
    std::map<std::string, std::string> files;
    if (!std::filesystem::exists(dir / sub)) return files;
    for (const auto& e : std::filesystem::recursive_directory_iterator(dir / sub)) {
        if (!e.is_regular_file()) continue;
        std::ifstream in(e.path(), std::ios::binary);
        files[e.path().filename().string()] = std::string(std::istreambuf_iterator<char>(in), {});
    }
    return files;
}

std::string slurp(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

// ----------------------------------------------------------------- counting

void A1_counts_and_dedupe() {
    test::TempDir tmp;
    make_title(tmp.path());
    const auto rep = run_scan(options(tmp.path(), tmp.path() / "c"));
    check(!rep.refused && rep.failures.empty(), "A1 scan succeeds");
    check(rep.files_seen == 2 && rep.archives == 2 && rep.archives_failed == 0, "A1 two archives parsed");
    check(rep.vs_stages == 3 && rep.ps_stages == 3, "A1 raw stage counts 3 VS + 3 PS");
    std::fprintf(stderr, "A1 unique_vs=%zu unique_ps=%zu\n", rep.unique_vs, rep.unique_ps);
    check(rep.unique_vs == 3 && rep.unique_ps == 2, "A1 stages deduped by content (PS shared)");
    check(rep.programs == 4, "A1 four programs");
    check(rep.ps_translated == 2 && rep.stage_writes >= 2, "A1 both PS stages translated and stored");
    check(rep.vs_no_signature == 3 && rep.vs_conformance == 3,
          "A1 VS without a known signature are conformance-checked only");
    check(tree(tmp.path() / "c", "st").size() == 2, "A1 only the two PS stages are stored");
    check(std::filesystem::exists(tmp.path() / "c/scan/manifest.nwsm") &&
              std::filesystem::exists(tmp.path() / "c/scan/report.txt"),
          "A1 manifest and report written");
}

void A2_uncompressed_archives() {
    test::TempDir tmp;
    make_title(tmp.path(), false);
    const auto rep = run_scan(options(tmp.path(), tmp.path() / "c"));
    check(rep.archives == 2 && rep.unique_ps == 2, "A2 raw .bfsha files are scanned too");
    auto o = options(tmp.path(), tmp.path() / "d");
    o.profile.compression = {"lz11_wrapped"};
    check(run_scan(o).archives == 0, "A2 compression list gates raw files");
}

// ------------------------------------------------------------- determinism

void D1_two_scans_identical() {
    test::TempDir tmp;
    make_title(tmp.path());
    run_scan(options(tmp.path(), tmp.path() / "c1"));
    run_scan(options(tmp.path(), tmp.path() / "c2"));
    check(tree(tmp.path() / "c1", "st") == tree(tmp.path() / "c2", "st") && !tree(tmp.path() / "c1", "st").empty(),
          "D1 identical st/ file set and bytes");
    check(slurp(tmp.path() / "c1/scan/manifest.nwsm") == slurp(tmp.path() / "c2/scan/manifest.nwsm") &&
              slurp(tmp.path() / "c1/scan/report.txt") == slurp(tmp.path() / "c2/scan/report.txt"),
          "D1 identical manifest and report");
}

void D2_thread_counts() {
    test::TempDir tmp;
    make_title(tmp.path());
    std::map<std::string, std::string> ref;
    std::string ref_manifest;
    for (unsigned threads : {1u, 2u, 8u}) {
        const auto cache = tmp.path() / ("t" + std::to_string(threads));
        auto o = options(tmp.path(), cache);
        o.threads = threads;
        run_scan(o);
        const auto files = tree(cache, "st");
        const auto manifest = slurp(cache / "scan/manifest.nwsm");
        if (threads == 1) {
            ref = files;
            ref_manifest = manifest;
        }
        check(files == ref && manifest == ref_manifest, "D2 output independent of the thread count");
    }
}

void D3_listing_order() {
    test::TempDir tmp;
    make_title(tmp.path());
    run_scan(options(tmp.path(), tmp.path() / "a"));
    auto o = options(tmp.path(), tmp.path() / "b");
    o.test_reverse_listing = true;
    run_scan(o);
    check(slurp(tmp.path() / "a/scan/manifest.nwsm") == slurp(tmp.path() / "b/scan/manifest.nwsm") &&
              tree(tmp.path() / "a", "st") == tree(tmp.path() / "b", "st"),
          "D3 directory listing order does not matter");
}

void D4_duplicate_archive() {
    test::TempDir tmp;
    make_title(tmp.path());
    const auto raw = fsha::lz11_wrap(fsha::build(archive_a()));
    write_bytes(tmp.path() / "content/shaders/copy/alpha_copy.bfsha.lz", raw);  // same content, new path
    const auto rep = run_scan(options(tmp.path(), tmp.path() / "c"));
    check(rep.files_seen == 3 && rep.archives == 2 && rep.archives_duplicate == 1,
          "D4 same content under two paths counted once");
    check(rep.ps_translated == 2, "D4 stages written once");
    std::vector<ManifestEntry> m;
    run_scan(options(tmp.path(), tmp.path() / "c2"), &m);
    bool two_sources = false;
    for (const auto& e : m) two_sources |= e.kind == "PS" && e.sources == 2;
    check(two_sources, "D4 manifest lists both sources of the duplicated stage");
}

void D5_rerun_writes_nothing() {
    test::TempDir tmp;
    make_title(tmp.path());
    const auto cache = tmp.path() / "c";
    run_scan(options(tmp.path(), cache));
    const auto before = tree(cache, "st");
    const auto rep = run_scan(options(tmp.path(), cache));
    check(rep.stage_writes == 0 && rep.ps_translated == 0 && rep.ps_cached == 2,
          "D5 rerun over a filled cache: zero writes, all hits");
    check(tree(cache, "st") == before, "D5 st/ unchanged");
}

void D6_interrupted_scan_resumes() {
    test::TempDir tmp;
    make_title(tmp.path());
    const auto cache = tmp.path() / "c";
    auto o = options(tmp.path(), cache);
    o.test_stop_after_stage_writes = 1;
    const auto rep = run_scan(o);
    check(rep.interrupted && rep.stage_writes == 1, "D6 simulated kill after one write");
    size_t tmps = 0;
    for (const auto& [name, _] : tree(cache, "st")) tmps += name.find(".tmp") != std::string::npos;
    check(tmps == 0, "D6 no partial files");
    const auto rep2 = run_scan(options(tmp.path(), cache));
    check(!rep2.interrupted && tree(cache, "st").size() == 2, "D6 rerun completes the cache");
    run_scan(options(tmp.path(), tmp.path() / "full"));
    check(tree(cache, "st") == tree(tmp.path() / "full", "st"), "D6 resumed cache equals an uninterrupted scan");
}

void D7_manifest_round_trip() {
    std::vector<ManifestEntry> m{{"PS", "alpha", 3, "00ff", "ok", 2}, {"VS", "beta", 0, "-", "skipped_streamout", 1},
                                 {"PAIR", "a b", 7, "abcd", "cached", 1}};
    const auto text = write_manifest(m);
    check(parse_manifest(text) == m, "D7 manifest round trip");
    check(!parse_manifest("garbage\n").has_value(), "D7 bad header rejected");
    check(!parse_manifest("NWSM1\nPS\tonly\tthree\n").has_value(), "D7 bad row rejected");
    check(!parse_manifest("NWSM1\nPS\ta\tx\tk\tok\t1\n").has_value(), "D7 bad number rejected");
    check(parse_manifest("NWSM1\n")->empty(), "D7 empty manifest");
    test::TempDir tmp;
    make_title(tmp.path());
    std::vector<ManifestEntry> got;
    run_scan(options(tmp.path(), tmp.path() / "c"), &got);
    check(parse_manifest(slurp(tmp.path() / "c/scan/manifest.nwsm")) == got, "D7 written manifest parses back");
}

void D8_dry_run_writes_nothing() {
    test::TempDir tmp;
    make_title(tmp.path());
    auto o = options(tmp.path(), tmp.path() / "c");
    o.dry_run = true;
    const auto rep = run_scan(o);
    check(rep.archives == 2 && rep.unique_ps == 2 && rep.vs_stages == 3, "D8 dry run still counts");
    check(!std::filesystem::exists(tmp.path() / "c"), "D8 dry run creates no cache dir");
}

// ------------------------------------------------------------------ gating

void G1_profile_gating() {
    const auto none = parse_profile("project_name = \"x\"\n[target]\nsha256 = \"\"\n");
    check(!none.profile && none.error.find("[shader_scan]") != std::string::npos,
          "G1 missing [shader_scan] section names the section");
    test::TempDir tmp;
    {
        std::ofstream(tmp.path() / "p.toml") << "project_name = \"x\"\n";
    }
    if (!g_tool.empty()) {
        const std::string base = "\"" + g_tool + "\" --title-root \"" + tmp.path().string() +
                                 "\" --cache \"" + (tmp.path() / "c").string() + "\" --profile ";
        const int rc = std::system((base + "\"" + (tmp.path() / "p.toml").string() + "\" 2>/dev/null").c_str());
        check(WIFEXITED(rc) && WEXITSTATUS(rc) == 2, "G1 CLI exits 2 for a profile without the section");
        {
            std::ofstream(tmp.path() / "ok.toml") << "[shader_scan]\ncontainers = [\"nw4f_bfsha\"]\nroots = [\"content/shaders\"]\n";
        }
        const int ok = std::system((base + "\"" + (tmp.path() / "ok.toml").string() + "\" --dry-run >/dev/null 2>&1").c_str());
        check(WIFEXITED(ok) && WEXITSTATUS(ok) == 0, "G1 CLI dry run with a valid profile exits 0");
        const int usage = std::system(("\"" + g_tool + "\" --bogus 2>/dev/null").c_str());
        check(WIFEXITED(usage) && WEXITSTATUS(usage) == 3, "G1 CLI usage error exits 3");
    }
}

void G2_unknown_container() {
    auto p = profile();
    p.containers = {"nw4f_bfsh"};
    check(validate_profile(p).find("unknown container") != std::string::npos, "G2 unknown container kind");
    p.containers = {"rpx_gfd"};
    check(validate_profile(p).empty(), "G2 rpx_gfd container accepted");
    p.containers = {"gfd"};
    check(validate_profile(p).empty(), "G2 gfd container accepted");
    p.containers = {"gfd", "nw4f_bfsha"};
    check(validate_profile(p).empty(), "G2 gfd and bfsha together accepted");
    p = profile();
    p.compression = {"yaz0"};
    check(validate_profile(p).find("unknown compression") != std::string::npos, "G2 unknown compression");
    p = profile();
    p.containers.clear();
    check(!validate_profile(p).empty(), "G2 empty container list");
    test::TempDir tmp;
    auto o = options(tmp.path(), tmp.path() / "c");
    o.profile.containers = {"zzz"};
    const auto rep = run_scan(o);
    check(rep.refused && !std::filesystem::exists(tmp.path() / "c"), "G2 run_scan refuses and writes nothing");
}

void G3_container_filtering() {
    test::TempDir tmp;
    make_title(tmp.path());
    write_bytes(tmp.path() / "content/shaders/foo.gsh", std::vector<uint8_t>(64, 1));
    write_bytes(tmp.path() / "content/shaders/readme.txt", std::vector<uint8_t>(8, 2));
    const auto rep = run_scan(options(tmp.path(), tmp.path() / "c"));
    check(rep.files_seen == 2 && rep.archives == 2 && rep.archives_failed == 0,
          "G3 nw4f_bfsha ignores .gsh and other files in the root");
    auto o = options(tmp.path(), tmp.path() / "d");
    o.profile.roots = {"content/elsewhere"};
    check(run_scan(o).files_seen == 0, "G3 roots limit the walk");
}

void G4_key_path() {
    auto p = profile();
    p.key_path = "gx2_struct";
    check(validate_profile(p).find("does not match") != std::string::npos,
          "G4 gx2_struct with a display-list container is refused");
    p.key_path = "pm4_dl";
    check(validate_profile(p).empty(), "G4 pm4_dl accepted");
    p.key_path = "wat";
    check(validate_profile(p).find("unknown key_path") != std::string::npos, "G4 unknown key_path");
}

void G5b_comment_lines_with_quotes() {
    const auto r = parse_profile("[shader_scan]\n# a comment with \"quotes\" and ; punctuation\ncontainers = [\"gfd\"]\n"
                                 "roots = [\"r\"]\nextensions = [\"ptcl\", \"gsh\"]\n");
    check(r.profile && r.profile->containers == std::vector<std::string>{"gfd"} &&
              r.profile->extensions == std::vector<std::string>{"ptcl", "gsh"},
          "G5b a full-line comment containing quotes is skipped; extensions parsed");
}

void G5_profile_parser() {
    const auto r = parse_profile(
        "project_name = \"p\"\n[hle_hooks]\nfoo = 1\n[shader_scan]\n# comment\n"
        "containers = [\"nw4f_bfsha\"]   # trailing\nroots = [\"content/shaders\", \"x/y\"]\n"
        "compression = [\"lz11_wrapped\"]\nkey_path = \"pm4_dl\"\nskip_streamout = false\n"
        "max_vs_signatures_per_program = 3\n[other]\nroots = [\"ignored\"]\n");
    check(r.profile.has_value(), "G5 profile parses");
    check(r.profile->containers.size() == 1 && r.profile->roots.size() == 2 && r.profile->roots[1] == "x/y" &&
              !r.profile->skip_streamout && r.profile->max_vs_signatures_per_program == 3 &&
              r.profile->key_path == "pm4_dl" && r.profile->compression[0] == "lz11_wrapped",
          "G5 values read, other sections ignored");
    check(!parse_profile("[shader_scan]\nbogus = 1\n").profile, "G5 unknown key rejected");
    check(!parse_profile("[shader_scan]\nskip_streamout = maybe\n").profile, "G5 bad bool rejected");
    check(!parse_profile("[shader_scan]\nroots = nope\n").profile, "G5 bad array rejected");
    check(!parse_profile("[shader_scan]\nmax_vs_signatures_per_program = x\n").profile, "G5 bad integer rejected");
    check(parse_profile("[shader_scan]\n").profile.has_value(), "G5 empty section is present (validation refuses later)");
    check(!load_profile("/nonexistent/profile.toml").profile, "G5 unreadable profile file");
}

void G6_streamout() {
    test::TempDir tmp;
    fsha::Spec so;
    so.name = "streamout";
    so.stages = {vs_stage(0), vs_stage(2)};
    so.programs = {{0, -1}, {1, -1}};
    write_bytes(tmp.path() / "content/shaders/streamout.bfsha.lz", fsha::lz11_wrap(fsha::build(so)));
    std::vector<ManifestEntry> m;
    const auto rep = run_scan(options(tmp.path(), tmp.path() / "c"), &m);
    check(rep.streamout_archives == 1 && rep.streamout_skipped == 2 && rep.vs_conformance == 0,
          "G6 skip_streamout skips VS-only programs and counts them");
    size_t skipped = 0;
    for (const auto& e : m) skipped += e.status == "skipped_streamout";
    check(skipped == 2, "G6 skipped programs listed in the manifest");
    auto o = options(tmp.path(), tmp.path() / "d");
    o.profile.skip_streamout = false;
    const auto rep2 = run_scan(o);
    check(rep2.vs_conformance == 2 && rep2.failures.empty(), "G6 skip_streamout=false attempts them");
    // an unsupported stream-out program is reported, not fatal
    fsha::Spec bad = so;
    bad.stages[1].program = fsha::program(6, 3);  // garbage CF words
    write_bytes(tmp.path() / "content/shaders/streamout.bfsha.lz", fsha::lz11_wrap(fsha::build(bad)));
    auto o3 = options(tmp.path(), tmp.path() / "e");
    o3.profile.skip_streamout = false;
    const auto rep3 = run_scan(o3);
    check(!rep3.refused && rep3.failures.size() == 1 && rep3.vs_conformance == 1,
          "G6 unsupported stream-out VS reported without crashing");
}

// ------------------------------------------------------- report / robustness

void R1_failure_does_not_stop_the_scan() {
    test::TempDir tmp;
    auto a = archive_a();
    a.stages[3].program = fsha::program(4, 9);  // PS with a garbage program
    write_bytes(tmp.path() / "content/shaders/alpha.bfsha.lz", fsha::lz11_wrap(fsha::build(a)));
    write_bytes(tmp.path() / "content/shaders/beta.bfsha.lz", fsha::lz11_wrap(fsha::build(archive_b())));
    const auto rep = run_scan(options(tmp.path(), tmp.path() / "c"));
    check(!rep.refused && rep.failures.size() == 1, "R1 one failing program recorded");
    check(rep.failures[0].where == "alpha:PS#3" && !rep.failures[0].message.empty() &&
              rep.failures[0].message.find('\n') == std::string::npos,
          "R1 failure names the stage and keeps the first line of the message");
    check(rep.ps_translated == 1, "R1 the healthy PS was still translated");
    const auto text = slurp(tmp.path() / "c/scan/report.txt");
    check(text.find("failures=1") != std::string::npos, "R1 report states failures=1");
}

void R2_failures_grouped() {
    test::TempDir tmp;
    fsha::Spec s;
    s.name = "gamma";
    for (uint8_t i = 0; i < 3; ++i) {
        auto st = ps_stage();
        st.program = fsha::program(4, static_cast<uint8_t>(20 + i));
        st.dl = fsha::ps_dl(4, 0x14000002 + i);
        s.stages.push_back(st);
    }
    s.stages.push_back(vs_stage());
    for (int i = 0; i < 3; ++i) s.programs.push_back({3, i});
    write_bytes(tmp.path() / "content/shaders/gamma.bfsha.lz", fsha::lz11_wrap(fsha::build(s)));
    const auto rep = run_scan(options(tmp.path(), tmp.path() / "c"));
    check(rep.failures.size() == 3, "R2 three garbage PS fail");
    size_t biggest = 0;
    for (const auto& [group, count] : rep.failure_groups) biggest = std::max(biggest, count);
    check(biggest >= 2 && rep.failure_groups.size() < rep.failures.size(),
          "R2 failures differing only in numbers share a group");
    check(normalise_failure("unsupported Latte pixel instruction at byte 0x30 raw=0x0000A000:0x1234\nsource") ==
              "unsupported Latte pixel instruction at byte # raw=#:#",
          "R2 normalisation strips numbers and the source dump");
    check(normalise_failure("unsupported Latte vertex format 25") == "unsupported Latte vertex format #",
          "R2 vertex format group");
    check(normalise_failure(std::string(300, 'x')).size() == 100, "R2 group key capped");
    check(normalise_failure("abc9 x1") == "abc9 x1", "R2 digits inside words stay");
}

void R3_bad_archive_reported() {
    test::TempDir tmp;
    make_title(tmp.path());
    auto raw = fsha::build(archive_a());
    raw[0] = 'X';
    write_bytes(tmp.path() / "content/shaders/broken.bfsha.lz", fsha::lz11_wrap(raw));
    write_bytes(tmp.path() / "content/shaders/notlz.bfsha.lz", std::vector<uint8_t>(40, 0x55));
    const auto rep = run_scan(options(tmp.path(), tmp.path() / "c"));
    check(rep.archives_failed == 2 && rep.archive_errors.size() == 2 && rep.archives == 2,
          "R3 broken archives reported, healthy ones still scanned");
    check(rep.text().find("archive error: broken") != std::string::npos, "R3 report lists the archive error");
}

void R4_debug_env_refused() {
    test::TempDir tmp;
    make_title(tmp.path());
    setenv("NWIIU_GPU_DEBUG_SOLID", "1", 1);
    const auto rep = run_scan(options(tmp.path(), tmp.path() / "c"));
    unsetenv("NWIIU_GPU_DEBUG_SOLID");
    check(rep.refused && rep.refusal.find("NWIIU_GPU_DEBUG_SOLID") != std::string::npos &&
              !std::filesystem::exists(tmp.path() / "c"),
          "R4 debug env set: refuse and write nothing");
    check(debug_env_set().empty(), "R4 env clean again");
}

void R6_register_size_larger_than_record() {
    // real archives: some lists declare more program bytes than the record holds;
    // the runtime reads them from the contiguous memory = the bytes after the record
    test::TempDir tmp;
    fsha::Spec s;
    s.name = "tail";
    auto v = vs_stage();
    v.dl = fsha::vs_dl(units(v.program) + 4);  // 32 bytes more than the record
    v.program.insert(v.program.end(), 32, 0);  // keep the file bytes after it plausible
    v.program.resize(48);                       // record size stays 48
    s.stages = {v, ps_stage()};
    s.programs = {{0, 1}};
    // put the program bytes the list asks for right after the record's 48
    auto raw = fsha::build(s);
    write_bytes(tmp.path() / "content/shaders/tail.bfsha.lz", fsha::lz11_wrap(raw));
    const auto rep = run_scan(options(tmp.path(), tmp.path() / "c"));
    check(rep.failures.empty() && rep.unique_vs == 2,
          "R6 register size beyond the record is read from the file bytes after it (plus the record-size sibling)");
}

void R5_stage_without_registers() {
    test::TempDir tmp;
    fsha::Spec s;
    s.name = "noreg";
    auto vs = vs_stage();
    vs.dl.clear();
    fsha::set_regs(vs.dl, 0x1B1, {2});  // a list without SQ_PGM_START_VS
    auto ps = ps_stage();
    s.stages = {vs, ps};
    s.programs = {{0, 1}};
    write_bytes(tmp.path() / "content/shaders/noreg.bfsha.lz", fsha::lz11_wrap(fsha::build(s)));
    const auto rep = run_scan(options(tmp.path(), tmp.path() / "c"));
    check(rep.failures.size() == 1 && rep.failures[0].message.find("no program registers") != std::string::npos,
          "R5 stage list without program registers is reported");
    auto mism = fsha::Spec{};
    mism.name = "mism";
    auto v2 = vs_stage();
    v2.dl = fsha::vs_dl(4000);  // registers claim 32000 bytes, record has 48, tail cap 8 KB
    mism.stages = {v2, ps_stage()};
    mism.programs = {{0, 1}};
    write_bytes(tmp.path() / "content/shaders/mism.bfsha.lz", fsha::lz11_wrap(fsha::build(mism)));
    const auto rep2 = run_scan(options(tmp.path(), tmp.path() / "d"));
    bool found = false;
    for (const auto& f : rep2.failures) found |= f.message.find("program size mismatch") != std::string::npos;
    check(found, "R5 register/record program size mismatch reported");
}

// ------------------------------------------------- harvest / verify (H)

shcache::ShaderSource blob_for(const fsha::Spec& spec, int vs, int ps,
                               const std::vector<uint8_t>& fetch) {
    const auto parsed = *nw4f::parse_bfsha(fsha::build(spec)).archive;
    const auto v = *pm4::synth_vertex(pm4::decode_list(parsed.stages[vs].dl_words));
    const auto p = *pm4::synth_pixel(pm4::decode_list(parsed.stages[ps].dl_words));
    shcache::ShaderSource s;
    s.vs_regs.assign(pm4::vs_regs(v).begin(), pm4::vs_regs(v).end());
    s.ps_regs.assign(pm4::ps_regs(p).begin(), pm4::ps_regs(p).end());
    s.vs_program = parsed.stages[vs].program;
    s.ps_program = parsed.stages[ps].program;
    s.fetch_program = fetch;
    return s;
}

void make_journal(const std::filesystem::path& dir, const std::vector<std::vector<uint8_t>>& fetches) {
    shcache::ShaderDiskCache disk(dir);
    for (const auto& f : fetches) {
        const auto s = blob_for(archive_a(), 0, 2, f);
        disk.store_source(shcache::content_key(s.input(), "scanstamp"), s);
    }
}

void H1_harvested_signatures_fill_vs_stages() {
    test::TempDir tmp;
    make_title(tmp.path());
    const auto journal = tmp.path() / "journal";
    make_journal(journal, {fx::fetch_program({{.semantic = 0, .format = 30}}),
                           fx::fetch_program({{.semantic = 0, .format = 31}})});
    auto o = options(tmp.path(), tmp.path() / "c");
    o.signatures_from = journal;
    const auto rep = run_scan(o);
    check(rep.blobs_harvested == 2 && rep.blobs_failed == 0, "H1 two blobs harvested");
    check(rep.vs_translated == 2 && rep.vs_no_signature == 2,
          "H1 the matching VS gets one stage per signature; the others stay conformance-only");
    check(tree(tmp.path() / "c", "st").size() == 4, "H1 2 PS + 2 VS signature stages stored");
    // pair entries for (VS0, PS) x 2 fetches (program 0: VS0+PS2 and VS0+PS3 -> 4 pairs)
    check(rep.pair_written == 4 && rep.failures.empty(), "H1 pair entries for known fetch programs");
}

void H2_runtime_hits_scanner_output() {
    test::TempDir tmp;
    make_title(tmp.path());
    const auto journal = tmp.path() / "journal";
    const auto fetch = fx::fetch_program({{.semantic = 0, .format = 30}});
    make_journal(journal, {fetch});
    auto o = options(tmp.path(), tmp.path() / "c");
    o.signatures_from = journal;
    run_scan(o);
    // the runtime builds this exact input for (VS0, PS2): a pair hit, no translation
    const auto s = blob_for(archive_a(), 0, 2, fetch);
    shcache::ShaderCache cache(tmp.path() / "c", "scanstamp");
    const auto t = cache.translate(s.input());
    check(cache.disk().stats().hits == 1 && cache.disk().stats().misses == 0,
          "H2 runtime pair lookup hits the scanner-written entry");
    check(!t.vertex_spirv.empty(), "H2 translation usable");
    // a different pair (VS1 + PS0) was not pre-filled: pair miss, but its PS stage hits
    auto s2 = blob_for(archive_a(), 1, 2, fetch);
    cache.translate(s2.input());
    check(cache.disk().stage_stats().hits >= 1, "H2 pair miss still hits the scanned PS stage");
}

void H3_verify_journal() {
    test::TempDir tmp;
    make_title(tmp.path());
    const auto journal = tmp.path() / "journal";
    make_journal(journal, {fx::fetch_program({{.semantic = 0, .format = 30}}),
                           fx::fetch_program({{.semantic = 0, .format = 31}})});
    // a foreign blob: program not in the archives
    shcache::ShaderDiskCache disk(journal);
    auto foreign = blob_for(archive_a(), 0, 2, fx::fetch_program());
    foreign.vs_program = fx::vertex_program(99);
    disk.store_source(shcache::content_key(foreign.input(), "scanstamp"), foreign);
    auto o = options(tmp.path(), tmp.path() / "c");
    o.verify_journal = journal;
    const auto rep = run_scan(o);
    check(rep.verify_blobs == 3 && rep.verify_pair_hit == 2 && rep.verify_vs_hit == 2 && rep.verify_ps_hit == 3,
          "H3 verify counts: recorded blobs reproduce their pair key from scanned words");
}

void H4_signature_cap() {
    test::TempDir tmp;
    make_title(tmp.path());
    const auto journal = tmp.path() / "journal";
    make_journal(journal, {fx::fetch_program({{.semantic = 0, .format = 22}}),
                           fx::fetch_program({{.semantic = 0, .format = 30}}),
                           fx::fetch_program({{.semantic = 0, .format = 31}})});
    auto o = options(tmp.path(), tmp.path() / "c");
    o.signatures_from = journal;
    o.profile.max_vs_signatures_per_program = 2;
    const auto rep = run_scan(o);
    check(rep.vs_translated == 2, "H4 max_vs_signatures_per_program caps VS stages");
    auto o2 = options(tmp.path(), tmp.path() / "d");
    o2.signatures_from = journal;
    run_scan(o2);
    check(tree(tmp.path() / "d", "st").size() > tree(tmp.path() / "c", "st").size(), "H4 uncapped writes more");
}

void H5_unsupported_vertex_format_reported() {
    test::TempDir tmp;
    make_title(tmp.path());
    const auto journal = tmp.path() / "journal";
    make_journal(journal, {fx::fetch_program({{.semantic = 0, .format = 63}})});  // unsupported format
    auto o = options(tmp.path(), tmp.path() / "c");
    o.signatures_from = journal;
    const auto rep = run_scan(o);
    bool found = false;
    for (const auto& [g, n] : rep.failure_groups) found |= g.find("unsupported Latte vertex format") != std::string::npos;
    check(found && !rep.refused, "H5 unsupported vertex format from a journal fetch shader is reported");
}

void H6_stub_translators_are_used() {
    test::TempDir tmp;
    make_title(tmp.path());
    static std::atomic<int> vs_calls, ps_calls;
    vs_calls = ps_calls = 0;
    auto o = options(tmp.path(), tmp.path() / "c");
    o.stages.pixel = [](std::span<const uint8_t> p, std::span<const uint32_t>, uint32_t) {
        ++ps_calls;
        LatteStage s;
        s.spirv = {0x07230203u, static_cast<uint32_t>(p.size())};
        return s;
    };
    o.stages.vertex = [](std::span<const uint8_t>, std::span<const uint32_t>, std::span<const LatteVertexInput>) {
        ++vs_calls;
        LatteStage s;
        s.spirv = {0x07230203u, 1};
        return s;
    };
    const auto rep = run_scan(o);
    check(ps_calls == 2 && vs_calls == 3 && rep.failures.empty(), "H6 injected stage translators drive the scan");
}

void P1b_harvested_layouts_survive_the_cap() {
    // Two harvests each saw a different vertex-fetch layout of the same VS program; the merged signature
    // file holds all of them and the scan must resolve every one, even above max_vs_signatures_per_program.
    test::TempDir tmp;
    make_title(tmp.path());
    const auto j1 = tmp.path() / "j1", j2 = tmp.path() / "j2";
    make_journal(j1, {fx::fetch_program({{.semantic = 0, .format = 22}}), fx::fetch_program({{.semantic = 0, .format = 30}})});
    make_journal(j2, {fx::fetch_program({{.semantic = 0, .format = 31}}), fx::fetch_program({{.semantic = 0, .format = 30}})});
    auto merged = plist::signatures_from_cache(j1);
    const auto more = plist::signatures_from_cache(j2);
    merged.insert(merged.end(), more.begin(), more.end());
    std::vector<plist::SigRecord> uniq;  // same dedupe as nwiiu_pipeline_merge sigs: (program, signature)
    for (const auto& r : merged) {
        bool dup = false;
        for (const auto& u : uniq) {
            dup = dup || (u.vs_program == r.vs_program && shcache::vertex_signature(u.inputs) == shcache::vertex_signature(r.inputs));
        }
        if (!dup) uniq.push_back(r);
    }
    check(uniq.size() == 3, "P1b three distinct layouts after the merge");
    const auto sig_file = tmp.path() / "m.nwsg";
    check(plist::write_signatures(sig_file, uniq), "P1b merged signature file written");
    auto o = options(tmp.path(), tmp.path() / "c");
    o.signatures_file = sig_file;
    o.profile.max_vs_signatures_per_program = 1;
    const auto rep = run_scan(o);
    check(rep.sig_matched == 3 && rep.vs_translated == 3, "P1b every harvested layout resolves above the per-program cap");
    auto o2 = options(tmp.path(), tmp.path() / "d");
    o2.signatures_from = j1;  // guessed layouts stay capped
    o2.profile.max_vs_signatures_per_program = 1;
    check(run_scan(o2).vs_translated == 1, "P1b the cap still bounds layouts that were not harvested into a file");
}

void P1_signature_file_and_stage_index() {
    test::TempDir tmp;
    make_title(tmp.path());
    const auto journal = tmp.path() / "journal";
    make_journal(journal, {fx::fetch_program({{.semantic = 0, .format = 30}}),
                           fx::fetch_program({{.semantic = 0, .format = 31}})});
    const auto sigs = plist::signatures_from_cache(journal);
    check(sigs.size() == 2, "P1 two signatures exported from the journal sources");
    const auto sig_file = tmp.path() / "pm.nwsg";
    check(plist::write_signatures(sig_file, sigs), "P1 signature file written");
    auto o = options(tmp.path(), tmp.path() / "c");
    o.signatures_file = sig_file;
    const auto rep = run_scan(o);
    check(rep.sig_records == 2 && rep.sig_matched == 2 && rep.failures.empty(), "P1 signature file matched by program hash");
    check(rep.vs_translated == 2 && rep.blobs_harvested == 0, "P1 same VS stages as a src/ harvest, no blobs");
    check(rep.pair_written == 0, "P1 no fetch programs, so no pair entries");
    check(rep.index_entries == 4 && std::filesystem::exists(plist::StageIndex::path(tmp.path() / "c")),
          "P1 stage index written (2 PS + 2 VS signature stages)");
    plist::StageIndex idx;
    check(idx.load(plist::StageIndex::path(tmp.path() / "c"), "scanstamp"), "P1 index loads with the scan stamp");
    check(!idx.load(plist::StageIndex::path(tmp.path() / "c"), "otherstamp"), "P1 index refused for another stamp");
    auto o2 = options(tmp.path(), tmp.path() / "d");
    o2.signatures_file = sig_file;
    o2.write_index = false;
    run_scan(o2);
    check(!std::filesystem::exists(plist::StageIndex::path(tmp.path() / "d")), "P1 --no-index writes none");
    auto o3 = options(tmp.path(), tmp.path() / "e");
    o3.signatures_file = tmp.path() / "missing.nwsg";
    const auto rep3 = run_scan(o3);
    check(!rep3.failures.empty() && rep3.sig_records == 0, "P1 missing signature file is reported, scan continues");
}

void P2_list_from_another_box_prewarms_from_scan_stages() {
    test::TempDir tmp;
    make_title(tmp.path());
    // "box A": played, has the src blob; its record gets stamp-free ids.
    const auto box_a = tmp.path() / "a";
    const auto fetch = fx::fetch_program({{.semantic = 0, .format = 30}});
    make_journal(box_a, {fetch});
    const auto blob = blob_for(archive_a(), 0, 2, fetch);
    shcache::PipelineRecord rec;
    rec.key = shcache::content_key(blob.input(), "scanstamp");
    rec.pipeline_hash = 0x1122334455667788ull;
    rec.blend_word = 0x80000000u;
    rec.streams = {{0, 30, 8}};
    rec.raster_key = (1ull << 63) | 7;
    check(plist::fill_ids(box_a, rec), "P2 ids filled from the src blob");
    check(!(rec.vs_id == shcache::ShaderKey{}) && !(rec.ps_id == shcache::ShaderKey{}), "P2 both ids set");
    // only the list and the signature file travel (no src/, tr/ or st/)
    check(plist::write_list(tmp.path() / "pm.nwpl", {rec}, {true, false}), "P2 list written");
    check(plist::write_signatures(tmp.path() / "pm.nwsg", plist::signatures_from_cache(box_a)), "P2 signatures written");
    // "box B": scans the title with the signature file only
    const auto box_b = tmp.path() / "b";
    auto o = options(tmp.path(), box_b);
    o.signatures_file = tmp.path() / "pm.nwsg";
    check(run_scan(o).failures.empty(), "P2 scan on box B");
    check(!std::filesystem::exists(box_b / "src") && !std::filesystem::exists(box_b / "tr"),
          "P2 box B has no src/ and no tr/ entries before the replay");
    setenv("NWIIU_PREWARM_LIST", (tmp.path() / "pm.nwpl").c_str(), 1);
    setenv("NWIIU_RASTER_STATE", "1", 1);
    shcache::ShaderCache cache(box_b, "scanstamp");
    std::vector<uint32_t> got_vs, got_ps;
    const auto res = cache.prewarm([&](const shcache::PipelineRecord& r, const LatteTranslation& t) {
        check(r.raster_key == ((1ull << 63) | 7) && r.pipeline_hash == 0x1122334455667788ull, "P2 build gets the full record");
        got_vs = t.vertex_spirv;
        got_ps = t.fragment_spirv;
        return true;
    }, 1);
    unsetenv("NWIIU_PREWARM_LIST");
    unsetenv("NWIIU_RASTER_STATE");
    check(res.entries == 1 && res.built == 1 && res.staged == 1 && res.skipped == 0,
          "P2 the pipeline is built from scan stages alone");
    // identical SPIR-V to a direct translation of the played shader pair
    shcache::ShaderCache direct(tmp.path() / "x", "scanstamp");
    const auto want = direct.translate(blob.input());
    check(got_vs == want.vertex_spirv && got_ps == want.fragment_spirv, "P2 assembled translation equals the live one");
}


// ----------------------------------------------------------- gfd container

// A particle-pack style file (*.ptcl.lz) with GX2 shader structs embedded: stages are keyed
// from the struct words, deduped across files, and the PS lands in the catalog / st cache.
void C1_gfd_container() {
    test::TempDir tmp;
    const auto vp = fx::vertex_program(0), pp = fx::pixel_program(), pp2 = fx::sample_program();
    const std::vector<uint32_t> vregs{0x108, 0, 4, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x7F, 1, 0x100};
    const std::vector<uint32_t> pregs{2, 2, 0x14000002, 0, 1, 0x100};
    const auto c1 = gfd_fx::container({vp}, {vregs}, {pp, pp2}, {pregs, pregs});
    auto file = std::vector<uint8_t>(0x40, 0x77);
    file.insert(file.end(), c1.begin(), c1.end());
    write_bytes(tmp.path() / "content/Effect/a.ptcl.lz", fsha::lz11_wrap(file));
    write_bytes(tmp.path() / "content/Effect/dup.ptcl.lz", fsha::lz11_wrap(file));  // same content
    write_bytes(tmp.path() / "content/Effect/raw.gsh", c1);                          // same shaders, raw file
    write_bytes(tmp.path() / "content/Effect/skip.bin", c1);                         // extension not listed
    auto o = options(tmp.path(), tmp.path() / "c");
    o.profile.containers = {"gfd"};
    o.profile.roots = {"content/Effect"};
    const auto rep = run_scan(o);
    check(!rep.refused && rep.failures.empty(), "C1 gfd scan succeeds");
    check(rep.gfd_files == 2 && rep.archives_duplicate == 1, "C1 two distinct gfd files, one duplicate by content");
    check(rep.unique_vs == 1 && rep.unique_ps == 2 && rep.ps_translated == 2, "C1 stages deduped, PS translated and stored");
    // the stored PS stage is the one the runtime's struct path asks for: key = program hash + stamp
    LatteStage st;
    shcache::ShaderDiskCache disk(tmp.path() / "c");
    check(disk.load_stage(shcache::ps_stage_key(pp, "scanstamp"), st) == shcache::ShaderDiskCache::Load::hit,
          "C1 PS stage under the exact stage key");
    // catalog: the PS regs words are the struct words (41), not display-list synth words
    plist::PsCatalog cat;
    auto o2 = options(tmp.path(), tmp.path() / "c2");
    o2.profile = o.profile;
    o2.ps_catalog = &cat;
    check(run_scan(o2).ps_catalog == 2, "C1 catalog collects the PS variants");
    const auto& vars = cat.by_id.at(shcache::ps_stage_id(pp));
    check(vars.size() == 1 && vars[0].program == pp && vars[0].regs.size() == pm4::kPsRegWords &&
              vars[0].regs[2] == 0x14000002 && vars[0].regs[1] == 2,
          "C1 catalog regs are the GX2 struct words");
    auto c1b = c1;  // same shaders, other program pointer in the structs
    for (size_t i = 0; i + 4 <= c1b.size(); ++i) {
        if (c1b[i] == 0x30 && c1b[i + 1] == 0x00 && c1b[i + 2] == 0x10 && c1b[i + 3] == 0) c1b[i] = 0x31;
    }
    auto o3 = options(tmp.path(), tmp.path() / "c3");
    o3.profile = o.profile;
    o3.profile.roots = {"content/Effect2"};
    o3.profile.extensions = {"gsh"};
    write_bytes(tmp.path() / "content/Effect2/b.gsh", c1b);
    write_bytes(tmp.path() / "content/Effect2/c.ptcl.lz", fsha::lz11_wrap(c1));
    const auto r3 = run_scan(o3);
    check(r3.gfd_files == 1 && r3.unique_vs == 1 && r3.unique_ps == 2,
          "C1 extension list honoured; a different program pointer is the same stage");
    // both containers in one profile
    make_title(tmp.path());
    auto o4 = options(tmp.path(), tmp.path() / "c4");
    o4.profile.containers = {"nw4f_bfsha", "gfd"};
    o4.profile.roots = {"content/shaders", "content/Effect"};
    const auto r4 = run_scan(o4);
    check(r4.archives == 2 && r4.gfd_files == 2 && r4.unique_ps == 4, "C1 bfsha and gfd together");
}

// gzip-wrapped resource pack (`*.pack.gz`: a TMPK-style table, then GX2 shader files): found only when the
// profile names the "gzip" compression; the decompressed bytes dedupe against a raw copy; damage is reported.
std::vector<uint8_t> gzip_bytes(const std::vector<uint8_t>& raw) {
    z_stream zs{};
    deflateInit2(&zs, 6, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
    std::vector<uint8_t> out(deflateBound(&zs, static_cast<uLong>(raw.size())) + 64);
    zs.next_in = const_cast<Bytef*>(raw.data());
    zs.avail_in = static_cast<uInt>(raw.size());
    zs.next_out = out.data();
    zs.avail_out = static_cast<uInt>(out.size());
    deflate(&zs, Z_FINISH);
    out.resize(zs.total_out);
    deflateEnd(&zs);
    return out;
}

void C4_gzip_pack() {
    test::TempDir tmp;
    const auto vp = fx::vertex_program(0), pp = fx::pixel_program();
    const std::vector<uint32_t> vregs{0x108, 0, 4, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x7F, 1, 0x100};
    const std::vector<uint32_t> pregs{2, 2, 0x14000002, 0, 1, 0x100};
    const auto c = gfd_fx::container({vp}, {vregs}, {pp}, {pregs});
    std::vector<uint8_t> pack{'T', 'M', 'P', 'K', 0, 0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0};
    pack.resize(0x100, 0);
    pack.insert(pack.end(), c.begin(), c.end());
    write_bytes(tmp.path() / "content/Shaders.pack.gz", gzip_bytes(pack));
    auto o = options(tmp.path(), tmp.path() / "c");
    o.profile.containers = {"gfd"};
    o.profile.roots = {"content"};
    o.profile.extensions = {"pack"};
    check(run_scan(o).gfd_files == 0, "C4 gzip packs are not read unless the profile names gzip");
    o.profile.compression = {"gzip", "none"};
    check(validate_profile(o.profile).empty(), "C4 gzip compression accepted");
    const auto r = run_scan(o);
    check(!r.refused && r.failures.empty() && r.gfd_files == 1 && r.unique_vs == 1 && r.unique_ps == 1 &&
              r.ps_translated == 1,
          "C4 shaders found inside the gzip pack and translated");
    write_bytes(tmp.path() / "content/raw/Shaders.pack", pack);  // same bytes uncompressed
    auto gz = gzip_bytes(pack);
    gz.resize(gz.size() / 2);
    write_bytes(tmp.path() / "content/broken.pack.gz", gz);
    auto o2 = options(tmp.path(), tmp.path() / "c2");
    o2.profile = o.profile;
    const auto r2 = run_scan(o2);
    check(r2.gfd_files == 1 && r2.archives_duplicate == 1 && r2.archives_failed == 1 &&
              r2.archive_errors.size() == 1 && r2.archive_errors[0].find("broken.pack.gz") == 0,
          "C4 raw copy deduped by content, truncated gzip reported");
    auto o3 = options(tmp.path(), tmp.path() / "c3");
    o3.profile = o.profile;
    o3.profile.compression = {"gzip"};
    const auto r3 = run_scan(o3);
    check(r3.gfd_files == 1 && r3.archives_duplicate == 0 && r3.archives_failed == 1,
          "C4 compression gzip alone skips raw files");
    // NWIIU_SCAN_MSL_DIR: every translated stage (PS, VS conformance) converted to MSL and written
    const auto msl_dir = tmp.path() / "msl";
    std::filesystem::create_directories(msl_dir);
    setenv("NWIIU_SCAN_MSL_DIR", msl_dir.c_str(), 1);
    auto o4 = options(tmp.path(), tmp.path() / "c4");
    o4.profile = o3.profile;
    const auto r4 = run_scan(o4);
    unsetenv("NWIIU_SCAN_MSL_DIR");
    const auto ps_msl = slurp(msl_dir / "ps_Shaders.pack_1.metal");
    const auto vs_msl = slurp(msl_dir / "vs_Shaders.pack_0.metal");
    check(r4.failures.empty() && r4.vs_conformance == 1 && ps_msl.find("fragment") != std::string::npos &&
              ps_msl.find("main0") != std::string::npos && vs_msl.find("vertex") != std::string::npos,
          "C4 MSL aid writes the converted PS and VS stages");
}

// ------------------------------------------------- rpx_gfd + record-size sibling

// A static GX2 shader struct in code/main.rpx's data: keyed from the struct words like the gfd container.
void C2_rpx_gfd_container() {
    test::TempDir tmp;
    const auto vp = fx::vertex_program(0), pp = fx::pixel_program();
    std::vector<uint8_t> data(0x800, 0);
    std::copy(vp.begin(), vp.end(), data.begin() + 0x100);
    std::copy(pp.begin(), pp.end(), data.begin() + 0x400);
    const auto vs = rpx_fx::struct_bytes(rpx_fx::vs_regs(1, 0, 0x108), 52, static_cast<uint32_t>(vp.size()), 0x10000100, 60);
    const auto ps = rpx_fx::struct_bytes({2, 2, 0x14000002, 0, 1}, 41, static_cast<uint32_t>(pp.size()), 0x10000400, 50);
    std::copy(vs.begin(), vs.end(), data.begin() + 0x500);
    std::copy(ps.begin(), ps.end(), data.begin() + 0x600);
    write_bytes(tmp.path() / "code/main.rpx", rpx_fx::build({{1, 3, 0x10000000, data, true}}));
    auto o = options(tmp.path(), tmp.path() / "c");
    o.profile.containers = {"rpx_gfd"};
    o.profile.roots = {};
    plist::PsCatalog cat;
    o.ps_catalog = &cat;
    const auto rep = run_scan(o);
    for (const auto& f : rep.failures) std::fprintf(stderr, "C2 failure %s: %s\n", f.where.c_str(), f.message.c_str());
    if (rep.refused) std::fprintf(stderr, "C2 refused: %s\n", rep.refusal.c_str());
    check(!rep.refused && rep.failures.empty(), "C2 rpx scan succeeds");
    check(rep.gfd_files == 1 && rep.unique_vs == 1 && rep.unique_ps == 1 && rep.gfd_shaders == 2,
          "C2 one VS and one PS struct found in the rpx");
    const auto it = cat.by_id.find(shcache::ps_stage_id(pp));
    check(it != cat.by_id.end() && it->second.size() == 1 && it->second[0].regs.size() == pm4::kPsRegWords &&
              it->second[0].regs[2] == 0x14000002,
          "C2 the PS lands in the catalog under its struct words");
    // no rpx in code/: nothing found, no failure
    test::TempDir none;
    auto o2 = options(none.path(), none.path() / "c");
    o2.profile.containers = {"rpx_gfd"};
    const auto r2 = run_scan(o2);
    check(!r2.refused && r2.unique_vs == 0 && r2.archives_failed == 0, "C2 title without an rpx scans clean");
    // a broken rpx is reported, never fatal
    write_bytes(none.path() / "code/main.rpx", std::vector<uint8_t>(100, 7));
    check(run_scan(o2).archives_failed == 1, "C2 unreadable rpx is reported");
}

// The display list's program size and the record's own size can disagree; both programs are emitted.
void C3_record_size_sibling() {
    test::TempDir tmp;
    const auto vp = fx::vertex_program(0), pp = fx::pixel_program();
    fsha::Spec s;
    s.name = "sized";
    // display lists claim 2 more 8-byte units than the records hold (the bytes exist: they follow in the file)
    s.stages = {{2, fsha::vs_dl(units(vp) + 2, {0}), vp}, {5, fsha::ps_dl(units(pp) + 2, 0x14000002), pp}, vs_stage(3)};
    s.programs = {{0, 1}, {2, 1}};
    write_bytes(tmp.path() / "content/shaders/sized.bfsha", fsha::build(s));
    auto o = options(tmp.path(), tmp.path() / "c");
    plist::PsCatalog cat;
    o.ps_catalog = &cat;
    const auto rep = run_scan(o);
    for (const auto& f : rep.failures) std::fprintf(stderr, "C3 failure %s: %s\n", f.where.c_str(), f.message.c_str());
    check(!rep.refused && rep.failures.empty(), "C3 scan succeeds");
    check(rep.unique_vs == 3 && rep.unique_ps == 2, "C3 display-list size and record size are both emitted");
    check(cat.by_id.count(shcache::ps_stage_id(pp)) == 1 &&
              cat.by_id.at(shcache::ps_stage_id(pp)).size() >= 1,
          "C3 the exact record-size PS program is in the catalog");
    // equal sizes: no sibling
    fsha::Spec t;
    t.name = "plain";
    t.stages = {vs_stage(0), ps_stage(false)};
    t.programs = {{0, 1}};
    test::TempDir tmp2;
    write_bytes(tmp2.path() / "content/shaders/plain.bfsha", fsha::build(t));
    const auto r2 = run_scan(options(tmp2.path(), tmp2.path() / "c"));
    check(r2.unique_vs == 1 && r2.unique_ps == 1, "C3 no sibling when the sizes agree");
}

// --------------------------------------------------------- register variants

void V1_register_variants() {
    test::TempDir tmp;
    make_title(tmp.path());
    const auto fetch = fx::fetch_program({{.semantic = 0, .format = 30}});
    // the game submits archive A's first VS with a longer semantic table (words 16, 17+n): the stage id changes
    auto blob = blob_for(archive_a(), 0, 2, fetch);
    const uint32_t n_old = blob.vs_regs[16];
    blob.vs_regs[16] = n_old + 1;
    blob.vs_regs[17 + n_old] = 5;
    const auto sig = shcache::vertex_signature(latte_vertex_inputs(blob.fetch_program, blob.vs_regs));
    const auto target = shcache::vs_stage_id(blob.vs_program, blob.vs_regs, sig);
    const auto base_id = shcache::program_id(blob.vs_program);
    const auto plain_blob = blob_for(archive_a(), 0, 2, fetch);
    check(!(shcache::vs_stage_id(plain_blob.vs_program, plain_blob.vs_regs, sig) == target), "V1 the edit changes the stage id");
    const auto journal = tmp.path() / "journal";  // what the harvest saw: the edited blob
    {
        shcache::ShaderDiskCache disk(journal);
        disk.store_source(shcache::content_key(blob.input(), "scanstamp"), blob);
    }
    const auto sig_file = tmp.path() / "pm.nwsg";
    check(plist::write_signatures(sig_file, plist::signatures_from_cache(journal)), "V1 signatures written");

    // text round trip
    plist::VariantRecord rec{target, base_id, {{16, n_old + 1}, {17 + n_old, 5}}};
    const auto text = plist::serialize_variants({rec, rec});
    std::vector<plist::VariantRecord> back;
    check(plist::parse_variants(text, back).empty() && back.size() == 1 && back[0] == rec,
          "V1 variant text round trip, duplicates dropped");
    check(!plist::parse_variants("V zz yy 0=1\n", back).empty(), "V1 bad key refused");
    check(!plist::parse_variants("V " + target.hex() + " " + base_id.hex() + " 5=1,3=2\n", back).empty(),
          "V1 non-ascending edits refused");
    check(!plist::parse_variants("V " + target.hex() + " " + base_id.hex() + " 3=\n", back).empty(), "V1 empty value refused");
    check(!plist::diff_words(std::vector<uint32_t>{1, 2, 3}, std::vector<uint32_t>{9, 8, 7}, 2) &&
              plist::diff_words(std::vector<uint32_t>{1, 2, 3}, std::vector<uint32_t>{1, 9, 3}, 2)->size() == 1,
          "V1 diff_words honours its cap");

    // without variants the edited id is unknown to the scan; with the variant it is rebuilt from the scanned
    // base, verified by its id, translated and added to the stage index
    auto o = options(tmp.path(), tmp.path() / "c0");
    o.signatures_file = sig_file;
    const auto r0 = run_scan(o);
    check(plist::write_variants(tmp.path() / "pm.nwvr", {rec}), "V1 variant file written");
    auto o1 = options(tmp.path(), tmp.path() / "c1");
    o1.signatures_file = sig_file;
    o1.variants_file = tmp.path() / "pm.nwvr";
    const auto r1 = run_scan(o1);
    check(r1.failures.empty() && r1.variants_loaded == 1 && r1.variants_built == 1 && r1.unique_vs == r0.unique_vs + 1 &&
              r1.index_entries == r0.index_entries + 1,
          "V1 the edited stage is built and indexed");
    plist::StageIndex idx;
    check(idx.load(plist::StageIndex::path(tmp.path() / "c1"), "scanstamp") && idx.vs(target).has_value() &&
              *idx.vs(target) == shcache::vs_stage_key(blob.vs_program, blob.vs_regs, sig, "scanstamp"),
          "V1 the index maps the variant id to the stage key the runtime asks for");
    // the same edited words seen with a second vertex layout: both ids resolve, one shared stage
    {
        auto blob2 = blob;
        blob2.fetch_program = fx::fetch_program({{.semantic = 0, .format = 31}});
        const auto sig2 = shcache::vertex_signature(latte_vertex_inputs(blob2.fetch_program, blob2.vs_regs));
        const auto target2 = shcache::vs_stage_id(blob2.vs_program, blob2.vs_regs, sig2);
        check(!(target2 == target), "V1 a second layout gives a second stage id");
        const auto journal2 = tmp.path() / "journal2";
        {
            shcache::ShaderDiskCache disk(journal2);
            disk.store_source(shcache::content_key(blob.input(), "scanstamp"), blob);
            disk.store_source(shcache::content_key(blob2.input(), "scanstamp"), blob2);
        }
        const auto sig_file2 = tmp.path() / "pm2.nwsg";
        check(plist::write_signatures(sig_file2, plist::signatures_from_cache(journal2)), "V1 two-layout signatures written");
        plist::VariantRecord rec2{target2, base_id, rec.edits};
        check(plist::write_variants(tmp.path() / "pm2.nwvr", {rec, rec2}), "V1 two variants written");
        auto oa = options(tmp.path(), tmp.path() / "c4");
        oa.signatures_file = sig_file2;
        const auto ra = run_scan(oa);
        auto ob = options(tmp.path(), tmp.path() / "c5");
        ob.signatures_file = sig_file2;
        ob.variants_file = tmp.path() / "pm2.nwvr";
        const auto rb = run_scan(ob);
        plist::StageIndex idx2;
        check(rb.variants_built == 2 && rb.unique_vs == ra.unique_vs + 1 &&
                  idx2.load(plist::StageIndex::path(tmp.path() / "c5"), "scanstamp") && idx2.vs(target).has_value() &&
                  idx2.vs(target2).has_value(),
              "V1 two layouts of one edited stage both resolve");
    }
    // a record whose id does not match the edits is rejected, an out-of-range edit too
    plist::VariantRecord wrong = rec;
    wrong.edits = {{16, n_old + 1}, {17 + n_old, 6}};
    plist::VariantRecord far = rec;
    far.edits = {{500, 1}};
    check(plist::write_variants(tmp.path() / "bad.nwvr", {wrong, far}), "V1 bad variants written");
    auto o2 = options(tmp.path(), tmp.path() / "c2");
    o2.signatures_file = sig_file;
    o2.variants_file = tmp.path() / "bad.nwvr";
    const auto r2 = run_scan(o2);
    check(r2.variants_loaded == 2 && r2.variants_built == 0 && r2.unique_vs == r0.unique_vs,
          "V1 variants whose id does not verify are not built");

    // harvest: a journal with the edited blob and the plain one yields the variant (and only that one)
    const auto edited = tmp.path() / "edited";
    {
        shcache::ShaderDiskCache disk(edited);
        disk.store_source(shcache::content_key(blob.input(), "scanstamp"), blob);
        disk.store_source(shcache::content_key(plain_blob.input(), "scanstamp"), plain_blob);
    }
    auto o3 = options(tmp.path(), tmp.path() / "c3");
    o3.verify_journal = edited;
    o3.emit_variants = tmp.path() / "emit.nwvr";
    const auto r3 = run_scan(o3);
    std::vector<plist::VariantRecord> emitted;
    check(plist::read_variants(o3.emit_variants, emitted).empty() && emitted.size() == 1 && r3.variants_emitted == 1 &&
              emitted[0] == rec,
          "V1 harvest emits the one edited blob as a variant with the exact id and edit list");
}

// The harvest check end to end: the scan says why a variant does not rebuild, and the check (library and
// nwiiu_pipeline_merge check) drops exactly the variants the scan's stage index lacks plus the list records
// that need them; the rebuilt variant, the scanned stage and their records stay.
void V2_variant_misses_and_harvest_check() {
    test::TempDir tmp;
    make_title(tmp.path());
    const auto fetch = fx::fetch_program({{.semantic = 0, .format = 30}});
    auto blob = blob_for(archive_a(), 0, 2, fetch);
    const uint32_t n_old = blob.vs_regs[16];
    blob.vs_regs[16] = n_old + 1;
    blob.vs_regs[17 + n_old] = 5;
    const auto sig = shcache::vertex_signature(latte_vertex_inputs(blob.fetch_program, blob.vs_regs));
    const auto good_id = shcache::vs_stage_id(blob.vs_program, blob.vs_regs, sig);
    const auto base_id = shcache::program_id(blob.vs_program);
    const auto plain = blob_for(archive_a(), 0, 2, fetch);
    const auto scanned_id = shcache::vs_stage_id(plain.vs_program, plain.vs_regs, sig);
    const auto other_base = shcache::program_id(blob_for(archive_a(), 1, 2, fetch).vs_program);  // scanned, no layout
    check(!(other_base == base_id), "V2 archive A's second VS is another program");
    const auto journal = tmp.path() / "journal";
    {
        shcache::ShaderDiskCache disk(journal);
        disk.store_source(shcache::content_key(blob.input(), "scanstamp"), blob);
    }
    const auto sig_file = tmp.path() / "pm.nwsg";
    check(plist::write_signatures(sig_file, plist::signatures_from_cache(journal)), "V2 signatures written");
    const std::vector<std::pair<uint32_t, uint32_t>> edits = {{16, n_old + 1}, {17 + n_old, 5}};
    const shcache::ShaderKey no_base{0x77, 0x77}, wrong{0x78, 0x78}, far{0x79, 0x79}, no_layout{0x80, 0x80}, ps{0x99, 1};
    const std::vector<plist::VariantRecord> vars = {{good_id, base_id, edits},
                                                    {no_base, {0x66, 0x66}, edits},
                                                    {wrong, base_id, edits},
                                                    {far, base_id, {{500, 1}}},
                                                    {no_layout, other_base, edits}};
    const auto var_file = tmp.path() / "pm.nwvr";
    check(plist::write_variants(var_file, vars), "V2 variant file written");
    auto o = options(tmp.path(), tmp.path() / "c");
    o.signatures_file = sig_file;
    o.variants_file = var_file;
    o.write_pairs = false;
    const auto rep = run_scan(o);
    check(rep.variants_loaded == 5 && rep.variants_built == 1 && rep.variant_misses.size() == 4,
          "V2 one variant rebuilt, four reported as misses");
    const auto has = [&](const shcache::ShaderKey& id, const char* why) {
        for (const auto& m : rep.variant_misses)
            if (m.rfind(id.hex(), 0) == 0 && m.find(why) != std::string::npos) return true;
        return false;
    };
    check(has(no_base, "base program not in the scanned dump") && has(far, "edit word out of range") &&
              has(wrong, "no harvested vertex layout gives the id (1 tried)") &&
              has(no_layout, "no harvested vertex layout for the base program"),
          "V2 each miss names its variant and the reason");
    check(rep.text().find("  variant miss " + far.hex()) != std::string::npos, "V2 the report lists the misses");

    // the list a merge would ship: two records on the rebuilt variant, one on the scanned stage, three on lost
    // variants, one unresolved for another reason
    const auto record = [&](uint64_t hash, const shcache::ShaderKey& vs) {
        shcache::PipelineRecord r;
        r.key = {hash, hash};
        r.pipeline_hash = hash;
        r.blend_word = 0x80000000u;
        r.vs_id = vs;
        r.ps_id = ps;
        return r;
    };
    const std::vector<shcache::PipelineRecord> list = {record(1, good_id), record(2, good_id), record(3, scanned_id),
                                                       record(4, wrong), record(5, wrong), record(6, far),
                                                       record(7, {0x81, 0x81})};
    plist::StageIndex idx;
    check(idx.load(plist::StageIndex::path(tmp.path() / "c"), "scanstamp"), "V2 stage index written");
    auto l = list;
    auto v = vars;
    const auto c = plist::check_variants(l, v, idx.vs_ids(), false);
    check(c.variants_dropped == 4 && v.size() == 1 && v[0].vs_id == good_id, "V2 check keeps only the rebuilt variant");
    check(c.records_dropped_variant == 3 && c.records_unresolved == 1 && l.size() == 4 && l[0].pipeline_hash == 1 &&
              l[1].pipeline_hash == 2 && l[2].pipeline_hash == 3 && l[3].pipeline_hash == 7,
          "V2 check drops the 3 records of lost variants, keeps the rest (the unresolved one is only counted)");

    if (!g_merge_tool.empty()) {
        const auto list_file = tmp.path() / "pm.nwpl";
        check(plist::write_list(list_file, list, plist::Gates{true, true}), "V2 list file written");
        const std::string cmd = "\"" + g_merge_tool + "\" check --list \"" + list_file.string() + "\" --index \"" +
                                plist::StageIndex::path(tmp.path() / "c").string() + "\" --variants \"" +
                                var_file.string() + "\"";
        const int dry = std::system((cmd + " --dry-run >/dev/null").c_str());
        std::vector<shcache::PipelineRecord> back;
        check(WIFEXITED(dry) && WEXITSTATUS(dry) == 0 && plist::read_list(list_file, back).empty() && back == list,
              "V2 CLI dry run changes nothing");
        const int rc = std::system((cmd + " > \"" + (tmp.path() / "check.out").string() + "\"").c_str());
        plist::ListInfo info;
        std::vector<plist::VariantRecord> vback;
        check(WIFEXITED(rc) && WEXITSTATUS(rc) == 0 && plist::read_list(list_file, back, &info).empty() && back == l &&
                  info.gate_bits == 3 && plist::read_variants(var_file, vback).empty() && vback == v,
              "V2 CLI check rewrites the list (same gates) and the variant file like the library");
        const auto out = slurp(tmp.path() / "check.out");
        check(out.find("drop variant " + wrong.hex()) != std::string::npos &&
                  out.find("variants 5 -> 1 (dropped 4, not rebuilt) records 7 -> 4") != std::string::npos,
              "V2 CLI prints the dropped variants and the counts");
        const int again = std::system((cmd + " > \"" + (tmp.path() / "again.out").string() + "\"").c_str());
        check(WIFEXITED(again) && WEXITSTATUS(again) == 0 &&
                  slurp(tmp.path() / "again.out").find("variants 1 -> 1 (dropped 0") != std::string::npos,
              "V2 CLI check is idempotent");
        {
            std::ofstream(tmp.path() / "bad.nwsi") << "not an index\n";
        }
        const int bad = std::system(("\"" + g_merge_tool + "\" check --list \"" + list_file.string() + "\" --index \"" +
                                     (tmp.path() / "bad.nwsi").string() + "\" 2>/dev/null").c_str());
        std::vector<shcache::PipelineRecord> after;
        check(WIFEXITED(bad) && WEXITSTATUS(bad) == 1 && plist::read_list(list_file, after).empty() && after == l,
              "V2 CLI refuses a file that is not a stage index and changes nothing");
    }

    // nwiiu_shader_scan --check-list: the first-launch scan (PS catalog) + the runtime's resolve rules in one step;
    // a record whose PS stage the dump does not have is reported (and dropped with --drop-unresolved)
    if (!g_tool.empty()) {
        const auto ps_blob = blob_for(archive_a(), 0, 2, fetch);
        const auto ps_id = shcache::ps_stage_id(ps_blob.ps_program);
        auto patched = ps_blob.ps_program;
        patched.back() ^= 0x5a;  // a PS the scan never sees
        const auto record_ps = [&](uint64_t hash, const shcache::ShaderKey& vs, const std::vector<uint8_t>& prog) {
            auto r = record(hash, vs);
            r.ps_id = ps_id;
            r.ps_cube = 0;
            r.ps_full = shcache::ps_stage_full_id(prog, ps_blob.ps_regs, 0);
            return r;
        };
        const std::vector<shcache::PipelineRecord> list2 = {record_ps(11, good_id, ps_blob.ps_program),
                                                            record_ps(12, scanned_id, patched),
                                                            record_ps(13, wrong, ps_blob.ps_program)};
        const auto list2_file = tmp.path() / "pm2.nwpl", var2_file = tmp.path() / "pm2.nwvr";
        check(plist::write_list(list2_file, list2, plist::Gates{true, true}) && plist::write_variants(var2_file, vars),
              "V2 check-list inputs written");
        {
            std::ofstream(tmp.path() / "scan.toml") << "[shader_scan]\ncontainers = [\"nw4f_bfsha\"]\nroots = [\"content/shaders\"]\n"
                                                       "compression = [\"lz11_wrapped\", \"none\"]\n";
        }
        const std::string base = "\"" + g_tool + "\" --title-root \"" + tmp.path().string() + "\" --profile \"" +
                                 (tmp.path() / "scan.toml").string() + "\" --signatures-file \"" + sig_file.string() +
                                 "\" --variants \"" + var2_file.string() + "\" --check-list \"" + list2_file.string() + "\"";
        const int rc = std::system((base + " --cache \"" + (tmp.path() / "k1").string() + "\" --check-write > \"" +
                                    (tmp.path() / "k1.out").string() + "\" 2>/dev/null").c_str());
        const auto out = slurp(tmp.path() / "k1.out");
        std::vector<shcache::PipelineRecord> back;
        std::vector<plist::VariantRecord> vback;
        check(WIFEXITED(rc) && WEXITSTATUS(rc) == 0 && plist::read_list(list2_file, back).empty() && back.size() == 2 &&
                  back[0].pipeline_hash == 11 && back[1].pipeline_hash == 12 &&
                  plist::read_variants(var2_file, vback).empty() && vback.size() == 1 && vback[0].vs_id == good_id,
              "V2 check-list drops the lost variants with their record, keeps the PS-unresolved one by default");
        check(out.find("keep unresolved ps " + ps_id.hex()) != std::string::npos &&
                  out.find("PS register variant") != std::string::npos &&
                  out.find("unresolved vs 0 ps 1, unresolved dropped 0") != std::string::npos,
              "V2 check-list names the unresolved PS and counts it");
        const int rc2 = std::system((base + " --cache \"" + (tmp.path() / "k2").string() + "\" --check-write --drop-unresolved > \"" +
                                     (tmp.path() / "k2.out").string() + "\" 2>/dev/null").c_str());
        check(WIFEXITED(rc2) && WEXITSTATUS(rc2) == 0 && plist::read_list(list2_file, back).empty() && back.size() == 1 &&
                  back[0].pipeline_hash == 11 &&
                  slurp(tmp.path() / "k2.out").find("records 2 -> 1") != std::string::npos,
              "V2 check-list --drop-unresolved drops the PS-unresolved record too");
        const int rc3 = std::system((base + " --cache \"" + (tmp.path() / "k3").string() + "\" > \"" +
                                     (tmp.path() / "k3.out").string() + "\" 2>/dev/null").c_str());
        check(WIFEXITED(rc3) && WEXITSTATUS(rc3) == 0 &&
                  slurp(tmp.path() / "k3.out").find("variants 1 -> 1 (dropped 0, not rebuilt) records 1 -> 1") != std::string::npos,
              "V2 check-list on the checked files finds nothing more");
    }
}

// Pixel register variants: the game submits a scanned pixel program with register words no display list sets
// (here the shader-mask word, a gate-hashed one), so no scan could rebuild its stage. The harvest emits a P
// record, the first-launch scan rebuilds the stage into the PS catalog from the scanned set + edits (verified by
// the exact ps_full id), and the harvest check drops what the catalog cannot give.
void V3_pixel_register_variants() {
    test::TempDir tmp;
    make_title(tmp.path());
    const auto fetch = fx::fetch_program({{.semantic = 0, .format = 30}});
    const auto plain = blob_for(archive_a(), 0, 2, fetch);
    auto blob = plain;
    blob.ps_regs[37] = 0x1234;  // CB_SHADER_MASK word: hashed under NWIIU_SHADER_MASK
    const uint32_t cube = 0;
    const auto want = shcache::ps_stage_full_id(blob.ps_program, blob.ps_regs, cube);
    const auto plain_id = shcache::ps_stage_full_id(plain.ps_program, plain.ps_regs, cube);
    const auto ps_id = shcache::ps_stage_id(blob.ps_program);
    check(!(want == plain_id), "V3 the register edit changes the ps_full id (gate on)");
    plist::VariantRecord rec{want, ps_id, {{37, 0x1234}}};
    rec.pixel = true;
    rec.cube = cube;

    // text round trip next to a vertex variant; ordering puts V before P; malformed pixel lines are refused
    const plist::VariantRecord vrec{{0x11, 0x22}, {0x33, 0x44}, {{16, 3}}};
    const auto text = plist::serialize_variants({rec, vrec, rec});
    std::vector<plist::VariantRecord> back;
    check(plist::parse_variants(text, back).empty() && back.size() == 2 && back[0] == vrec && back[1] == rec &&
              back[1].pixel && back[1].cube == cube && !back[0].pixel,
          "V3 P record round trip, V sorted first, duplicates dropped");
    check(text.find("\nP " + want.hex() + " " + ps_id.hex() + " 0 37=1234\n") != std::string::npos, "V3 P line format");
    check(plist::serialize_variants({vrec}).find("pixel variants") == std::string::npos,
          "V3 a vertex-only file keeps its old text");
    check(!plist::parse_variants("P " + want.hex() + " " + ps_id.hex() + " 37=1\n", back).empty() &&
              !plist::parse_variants("P " + want.hex() + " " + ps_id.hex() + " zz 37=1\n", back).empty() &&
              !plist::parse_variants("P " + want.hex() + " " + ps_id.hex() + " 123456789 37=1\n", back).empty() &&
              !plist::parse_variants("P " + want.hex() + " " + ps_id.hex() + " 0\n", back).empty() &&
              !plist::parse_variants("Q " + want.hex() + " " + ps_id.hex() + " 0 37=1\n", back).empty(),
          "V3 malformed P lines refused (no cube, bad cube, long cube, no edits, unknown tag)");

    // harvest: the journal holds the edited blob and the plain one; only the edited one yields a record
    const auto journal = tmp.path() / "journal";
    {
        shcache::ShaderDiskCache disk(journal);
        disk.store_source(shcache::content_key(blob.input(), "scanstamp"), blob);
        disk.store_source(shcache::content_key(plain.input(), "scanstamp"), plain);
    }
    auto oe = options(tmp.path(), tmp.path() / "ce");
    oe.verify_journal = journal;
    oe.emit_variants = tmp.path() / "emit.nwvr";
    const auto re = run_scan(oe);
    std::vector<plist::VariantRecord> emitted;
    check(plist::read_variants(oe.emit_variants, emitted).empty() && emitted.size() == 1 && re.variants_emitted == 1 &&
              emitted[0] == rec,
          "V3 harvest emits the edited pixel set as a P record with the exact id, cube and edit list");
    auto oe2 = oe;  // idempotent: re-running over the same journal adds nothing
    (void)run_scan(oe2);
    check(plist::read_variants(oe.emit_variants, emitted).empty() && emitted.size() == 1, "V3 harvest is idempotent");
    // too many differing words: not emitted
    {
        auto far_blob = plain;
        for (uint32_t i = 30; i < 40; ++i) far_blob.ps_regs[i] ^= 0x100 + i;
        far_blob.ps_regs[37] = 0x77;
        const auto dir = tmp.path() / "far";
        shcache::ShaderDiskCache disk(dir);
        disk.store_source(shcache::content_key(far_blob.input(), "scanstamp"), far_blob);
        auto of = options(tmp.path(), tmp.path() / "cf");
        of.verify_journal = dir;
        of.emit_variants = tmp.path() / "far.nwvr";
        of.variant_max_words = 4;
        const auto rf = run_scan(of);
        check(rf.variants_emitted == 0, "V3 a set more than variant_max_words away is not emitted");
    }

    // first-launch scan: without the variant the catalog has no match; with it the edited set is added
    plist::PsCatalog c0;
    auto o0 = options(tmp.path(), tmp.path() / "c0");
    o0.ps_catalog = &c0;
    const auto r0 = run_scan(o0);
    check(plist::match_ps(c0, ps_id, want, cube) == nullptr && plist::match_ps(c0, ps_id, plain_id, cube) != nullptr,
          "V3 without the variant only the scanned set resolves");
    check(plist::write_variants(tmp.path() / "pm.nwvr", {rec}), "V3 variant file written");
    plist::PsCatalog c1;
    auto o1 = options(tmp.path(), tmp.path() / "c1");
    o1.ps_catalog = &c1;
    o1.variants_file = tmp.path() / "pm.nwvr";
    const auto r1 = run_scan(o1);
    const auto* hit = plist::match_ps(c1, ps_id, want, cube);
    check(r1.failures.empty() && r1.variants_loaded == 1 && r1.variants_built == 1 && r1.variant_misses.empty() &&
              hit != nullptr && hit->regs[37] == 0x1234 && hit->program == blob.ps_program &&
              c1.variants() == c0.variants() + 1 && r1.ps_catalog == r0.ps_catalog,
          "V3 the edited pixel set is rebuilt into the catalog (id verified)");
    plist::PsCatalog c1b;
    o1.ps_catalog = &c1b;
    (void)run_scan(o1);
    check(c1b.variants() == c1.variants(), "V3 rebuilding is deterministic (no duplicate catalog entries)");

    // misses name the reason; nothing is added
    const shcache::ShaderKey wrong_id{0x71, 0x71}, no_base{0x72, 0x72}, far_edit{0x73, 0x73};
    plist::VariantRecord bad_id = rec;
    bad_id.vs_id = wrong_id;
    plist::VariantRecord bad_base = rec;
    bad_base.base_program = {0x66, 0x66};
    bad_base.vs_id = no_base;
    plist::VariantRecord bad_cube = rec;  // the cube mask is part of the id
    bad_cube.cube = 5;
    plist::VariantRecord bad_word = rec;
    bad_word.vs_id = far_edit;
    bad_word.edits = {{500, 1}};
    check(plist::write_variants(tmp.path() / "bad.nwvr", {bad_id, bad_base, bad_cube, bad_word}), "V3 bad variants written");
    plist::PsCatalog c2;
    auto o2 = options(tmp.path(), tmp.path() / "c2");
    o2.ps_catalog = &c2;
    o2.variants_file = tmp.path() / "bad.nwvr";
    const auto r2 = run_scan(o2);
    const auto has = [&](const shcache::ShaderKey& id, const char* why) {
        for (const auto& m : r2.variant_misses)
            if (m.rfind(id.hex(), 0) == 0 && m.find(why) != std::string::npos) return true;
        return false;
    };
    check(r2.variants_loaded == 4 && r2.variants_built == 0 && c2.variants() == c0.variants() &&
              has(wrong_id, "no scanned register set gives the id") && has(no_base, "base program not in the scanned dump") &&
              has(far_edit, "edit word out of range") && has(want, "no scanned register set gives the id"),
          "V3 variants whose id does not verify, unknown programs and out-of-range edits are misses with reasons");
    // outside the first-launch scan there is no catalog: reported, not silently ignored
    auto o3 = options(tmp.path(), tmp.path() / "c3");
    o3.variants_file = tmp.path() / "pm.nwvr";
    const auto r3 = run_scan(o3);
    check(r3.variants_built == 0 && r3.variant_misses.size() == 1 &&
              r3.variant_misses[0].find("first-launch PS catalog") != std::string::npos,
          "V3 without a PS catalog the pixel variant is a reported miss");
    // a mixed file: the vertex part is unaffected by a pixel record
    {
        const auto vfetch_blob = blob_for(archive_a(), 0, 2, fetch);
        auto vb = vfetch_blob;
        const uint32_t n_old = vb.vs_regs[16];
        vb.vs_regs[16] = n_old + 1;
        vb.vs_regs[17 + n_old] = 5;
        const auto sig = shcache::vertex_signature(latte_vertex_inputs(vb.fetch_program, vb.vs_regs));
        const plist::VariantRecord vv{shcache::vs_stage_id(vb.vs_program, vb.vs_regs, sig),
                                      shcache::program_id(vb.vs_program), {{16, n_old + 1}, {17 + n_old, 5}}};
        const auto jv = tmp.path() / "jv";
        {
            shcache::ShaderDiskCache disk(jv);
            disk.store_source(shcache::content_key(vb.input(), "scanstamp"), vb);
        }
        const auto sigf = tmp.path() / "mix.nwsg";
        check(plist::write_signatures(sigf, plist::signatures_from_cache(jv)) &&
                  plist::write_variants(tmp.path() / "mix.nwvr", {vv, rec}),
              "V3 mixed variant file written");
        plist::PsCatalog cm;
        auto om = options(tmp.path(), tmp.path() / "cm");
        om.signatures_file = sigf;
        om.variants_file = tmp.path() / "mix.nwvr";
        om.ps_catalog = &cm;
        const auto rm = run_scan(om);
        check(rm.variants_loaded == 2 && rm.variants_built == 2 && rm.variant_misses.empty() &&
                  plist::match_ps(cm, ps_id, want, cube) != nullptr,
              "V3 a vertex and a pixel variant in one file are both rebuilt");
    }

    // harvest check (library): the pixel variant is judged by the catalog; ignored without one
    const auto record = [&](uint64_t hash, const shcache::ShaderKey& full) {
        shcache::PipelineRecord r;
        r.key = {hash, hash};
        r.pipeline_hash = hash;
        r.blend_word = 0x80000000u;
        r.vs_id = {0x5, 0x5};
        r.ps_id = ps_id;
        r.ps_full = full;
        r.ps_cube = cube;
        return r;
    };
    const std::vector<shcache::PipelineRecord> list = {record(1, want), record(2, want), record(3, plain_id)};
    const std::vector<shcache::ShaderKey> index_vs = {{0x5, 0x5}};
    {
        auto l = list;
        auto v = std::vector<plist::VariantRecord>{rec};
        const auto c = plist::check_variants(l, v, index_vs, false, &c1);
        check(c.variants_dropped == 0 && v.size() == 1 && l.size() == 3 && c.records_unresolved_ps == 0,
              "V3 check keeps a pixel variant the catalog rebuilt, with its records");
    }
    {
        auto l = list;
        auto v = std::vector<plist::VariantRecord>{rec};
        const auto c = plist::check_variants(l, v, index_vs, false, &c0);
        check(c.variants_dropped == 1 && v.empty() && l.size() == 1 && l[0].pipeline_hash == 3 &&
                  c.records_dropped_variant == 2 && c.records_unresolved_ps == 0 && c.lines.size() == 1 &&
                  c.lines[0].find("drop pixel variant " + want.hex()) != std::string::npos,
              "V3 check drops a pixel variant the catalog lacks and exactly its 2 records");
    }
    {
        auto l = list;
        auto v = std::vector<plist::VariantRecord>{rec};
        const auto c = plist::check_variants(l, v, index_vs, false, nullptr);
        check(c.variants_dropped == 0 && v.size() == 1 && l.size() == 3,
              "V3 check without a catalog leaves pixel variants and their records alone");
    }

    // nwiiu_shader_scan --check-list end to end: unresolved without the variant, resolved with it
    if (!g_tool.empty()) {
        const auto sig = shcache::vertex_signature(latte_vertex_inputs(plain.fetch_program, plain.vs_regs));
        const auto vs_id = shcache::vs_stage_id(plain.vs_program, plain.vs_regs, sig);
        const auto jv = tmp.path() / "jc";
        {
            shcache::ShaderDiskCache disk(jv);
            disk.store_source(shcache::content_key(plain.input(), "scanstamp"), plain);
        }
        const auto sigf = tmp.path() / "chk.nwsg";
        check(plist::write_signatures(sigf, plist::signatures_from_cache(jv)), "V3 check-list signatures written");
        auto r = record(21, want);
        r.vs_id = vs_id;
        const auto lf = tmp.path() / "chk.nwpl";
        check(plist::write_list(lf, {r}, plist::Gates{true, true}), "V3 check-list list written");
        {
            std::ofstream(tmp.path() / "scan.toml") << "[shader_scan]\ncontainers = [\"nw4f_bfsha\"]\nroots = [\"content/shaders\"]\n"
                                                       "compression = [\"lz11_wrapped\", \"none\"]\n";
        }
        const std::string base = "\"" + g_tool + "\" --title-root \"" + tmp.path().string() + "\" --profile \"" +
                                 (tmp.path() / "scan.toml").string() + "\" --signatures-file \"" + sigf.string() +
                                 "\" --check-list \"" + lf.string() + "\"";
        const int rc0 = std::system((base + " --cache \"" + (tmp.path() / "d0").string() + "\" > \"" +
                                     (tmp.path() / "d0.out").string() + "\" 2>/dev/null").c_str());
        check(WIFEXITED(rc0) && WEXITSTATUS(rc0) == 0 &&
                  slurp(tmp.path() / "d0.out").find("unresolved vs 0 ps 1") != std::string::npos,
              "V3 check-list without the variant reports the PS-unresolved record");
        const std::string with = base + " --variants \"" + (tmp.path() / "pm.nwvr").string() + "\"";
        const int rc1 = std::system((with + " --cache \"" + (tmp.path() / "d1").string() + "\" --check-write > \"" +
                                     (tmp.path() / "d1.out").string() + "\" 2>/dev/null").c_str());
        std::vector<shcache::PipelineRecord> after;
        check(WIFEXITED(rc1) && WEXITSTATUS(rc1) == 0 && plist::read_list(lf, after).empty() && after.size() == 1 &&
                  slurp(tmp.path() / "d1.out").find("variants 1 -> 1 (dropped 0, not rebuilt) records 1 -> 1") != std::string::npos &&
                  slurp(tmp.path() / "d1.out").find("unresolved vs 0 ps 0") != std::string::npos,
              "V3 check-list with the variant resolves the record (nothing dropped)");
        std::vector<plist::VariantRecord> lost = {bad_id};
        check(plist::write_variants(tmp.path() / "lost.nwvr", lost), "V3 lost variant written");
        auto r2l = record(22, wrong_id);  // a record that needs the lost pixel variant
        r2l.vs_id = vs_id;
        check(plist::write_list(lf, {r, r2l}, plist::Gates{true, true}), "V3 check-list list 2 written");
        const int rc2 = std::system((base + " --variants \"" + (tmp.path() / "lost.nwvr").string() + "\" --cache \"" +
                                     (tmp.path() / "d2").string() + "\" --check-write > \"" + (tmp.path() / "d2.out").string() +
                                     "\" 2>/dev/null").c_str());
        std::vector<plist::VariantRecord> vleft;
        check(WIFEXITED(rc2) && WEXITSTATUS(rc2) == 0 && plist::read_list(lf, after).empty() && after.size() == 1 &&
                  after[0].pipeline_hash == 21 && plist::read_variants(tmp.path() / "lost.nwvr", vleft).empty() && vleft.empty() &&
                  slurp(tmp.path() / "d2.out").find("drop pixel variant " + wrong_id.hex()) != std::string::npos,
              "V3 check-list drops a pixel variant the dump cannot give with its record");
    }
}

// review-shader: the variant harvest (--emit-variants) fails loudly instead of replacing a file it cannot
// read with the new records alone, and the CLI exit status says so
void E1_emit_variants_fails_loudly() {
    test::TempDir tmp;
    make_title(tmp.path());
    const auto journal = tmp.path() / "journal";  // a cache dir without blobs: nothing new to emit
    std::filesystem::create_directories(journal / "src");
    const auto good = tmp.path() / "good.nwvr";
    plist::VariantRecord kept{{1, 2}, {3, 4}, {{5, 6}}};
    check(plist::write_variants(good, {kept}), "E1 existing variant file");
    auto o = options(tmp.path(), tmp.path() / "c");
    o.verify_journal = journal;
    o.emit_variants = good;
    const auto r = run_scan(o);
    std::vector<plist::VariantRecord> back;
    check(r.emit_error.empty() && plist::read_variants(good, back).empty() && back.size() == 1 && back[0] == kept,
          "E1 a readable file keeps its records");
    const auto bad = tmp.path() / "bad.nwvr";
    const std::string bad_text = "V zz yy 0=1\n";
    std::ofstream(bad) << bad_text;
    o.emit_variants = bad;
    const auto rb = run_scan(o);
    check(!rb.emit_error.empty() && slurp(bad) == bad_text, "E1 an unreadable variant file is reported and left as is");
    o.emit_variants = tmp.path() / "new.nwvr";
    check(run_scan(o).emit_error.empty() && std::filesystem::exists(o.emit_variants),
          "E1 a missing file is the first harvest: written");
    std::ofstream(tmp.path() / "plainfile") << "x";
    o.emit_variants = tmp.path() / "plainfile" / "sub.nwvr";
    check(!run_scan(o).emit_error.empty(), "E1 a failed write is reported");
    {   // the writer never writes what the reader refuses: one such record would cost every variant of the file
        plist::VariantRecord big{{1, 2}, {3, 4}, {}};
        for (uint32_t i = 0; i < plist::kMaxVariantEdits; ++i) big.edits.emplace_back(i, i + 1);
        std::vector<plist::VariantRecord> rb;
        check(plist::write_variants(tmp.path() / "64.nwvr", {big}) &&
                  plist::read_variants(tmp.path() / "64.nwvr", rb).empty() && rb.size() == 1 && rb[0] == big,
              "E1 a record with the maximum edit count round-trips");
        big.edits.emplace_back(plist::kMaxVariantEdits, 1);
        check(!plist::write_variants(tmp.path() / "65.nwvr", {kept, big}) && !std::filesystem::exists(tmp.path() / "65.nwvr"),
              "E1 a record over the edit cap is refused, nothing written");
        plist::VariantRecord unsorted{{1, 2}, {3, 4}, {{5, 1}, {2, 1}}}, none{{1, 2}, {3, 4}, {}};
        check(!plist::write_variants(tmp.path() / "u.nwvr", {unsorted}) && !plist::write_variants(tmp.path() / "n.nwvr", {none}),
              "E1 unsorted or empty edit lists are refused");
    }
    if (g_tool.empty()) return;
    std::ofstream(tmp.path() / "scan.toml") << "[shader_scan]\ncontainers = [\"nw4f_bfsha\"]\nroots = [\"content/shaders\"]\n"
                                               "compression = [\"lz11_wrapped\", \"none\"]\n";
    const std::string base = "\"" + g_tool + "\" --title-root \"" + tmp.path().string() + "\" --profile \"" +
                             (tmp.path() / "scan.toml").string() + "\" --cache \"" + (tmp.path() / "k").string() + "\" ";
    const auto exit_of = [](const std::string& cmd) {
        const int rc = std::system((cmd + " >/dev/null 2>&1").c_str());
        return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
    };
    check(exit_of(base + "--verify-journal \"" + journal.string() + "\" --emit-variants \"" + bad.string() + "\"") == 1 &&
              slurp(bad) == bad_text,
          "E1 CLI: an unreadable variant file exits 1");
    check(exit_of(base + "--verify-journal \"" + journal.string() + "\" --emit-variants \"" + good.string() + "\"") == 0,
          "E1 CLI: a good harvest exits 0");
    check(exit_of(base + "--emit-variants \"" + good.string() + "\"") == 3, "E1 CLI: --emit-variants without a journal is a usage error");
    check(exit_of(base + "--verify-journal \"" + journal.string() + "\" --emit-variants \"" + good.string() +
                  "\" --variant-max 65") == 3 &&
              exit_of(base + "--verify-journal \"" + journal.string() + "\" --emit-variants \"" + good.string() +
                      "\" --variant-max 0") == 3,
          "E1 CLI: --variant-max outside 1..64 is a usage error");
}

// review-shader: nwiiu_pipeline_merge CLI (the harvest's merge step)
shcache::PipelineRecord merge_rec(uint64_t hash, uint64_t key = 1) {
    shcache::PipelineRecord r;
    r.key = {key, key + 100};
    r.pipeline_hash = hash;
    r.blend_word = 0x80000000u;
    r.streams = {{0, 30, 8}};
    r.vs_id = {hash + 1, 1};
    r.ps_id = {hash + 2, 2};
    r.ps_full = {hash + 3, 3};
    return r;
}

int run_merge(const std::string& args) {
    const int rc = std::system(("\"" + g_merge_tool + "\" " + args + " >/dev/null 2>&1").c_str());
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
}

std::string q(const std::filesystem::path& p) { return "\"" + p.string() + "\" "; }

void M1_merge_refuses_unreadable_inputs() {
    if (g_merge_tool.empty()) return;
    test::TempDir tmp;
    const auto dir = tmp.path() / "c1";
    std::filesystem::create_directories(dir);
    check(shcache::PipelineJournal(dir / "pipelines2.nwj", true).append(merge_rec(10)), "M1 journal written");
    const auto base = std::string("merge --gates all --keep-unresolved ");
    const auto list = tmp.path() / "pm.nwpl";
    std::vector<shcache::PipelineRecord> back;
    check(run_merge(base + "--out " + q(list) + q(dir)) == 0 && plist::read_list(list, back).empty() &&
              back.size() == 1 && back[0].pipeline_hash == 10,
          "M1 merge of one cache dir");
    // the harvest passes the current list as --add and replaces it with the output: a list this build
    // cannot read (damaged, other version) must stop the merge, never shrink the union to the new dirs
    write_bytes(tmp.path() / "bad.nwpl", {'N', 'W', 'P', 'L', 9, 9, 9, 9});
    const auto out2 = tmp.path() / "out2.nwpl";
    check(run_merge(base + "--add " + q(tmp.path() / "bad.nwpl") + "--out " + q(out2) + q(dir)) == 1 &&
              !std::filesystem::exists(out2),
          "M1 an unreadable --add list fails the merge and writes nothing");
    const auto out3 = tmp.path() / "out3.nwpl";
    check(run_merge(base + "--out " + q(out3) + q(dir) + q(tmp.path() / "no-such-dir")) == 1 &&
              !std::filesystem::exists(out3),
          "M1 a missing input dir fails the merge and writes nothing");
    check(run_merge("sigs --out " + q(tmp.path() / "s.nwsg") + q(tmp.path() / "no-such-dir")) == 1,
          "M1 sigs: a missing input dir fails");
    // a readable --add list is kept: union of the dir and the list
    const auto dir2 = tmp.path() / "c2";
    std::filesystem::create_directories(dir2);
    check(shcache::PipelineJournal(dir2 / "pipelines2.nwj", true).append(merge_rec(20)), "M1 second journal");
    const auto out4 = tmp.path() / "out4.nwpl";
    check(run_merge(base + "--add " + q(list) + "--out " + q(out4) + q(dir2)) == 0 &&
              plist::read_list(out4, back).empty() && back.size() == 2,
          "M1 --add list records kept with the new dir's");
}

void M2_merge_output_independent_of_argument_order() {
    if (g_merge_tool.empty()) return;
    test::TempDir tmp;
    for (const char* n : {"a", "b", "c"}) std::filesystem::create_directories(tmp.path() / n);
    shcache::PipelineJournal(tmp.path() / "a/pipelines2.nwj", true).append(merge_rec(30, 1));
    shcache::PipelineJournal(tmp.path() / "a/pipelines2.nwj", true).append(merge_rec(10, 1));
    shcache::PipelineJournal(tmp.path() / "b/pipelines2.nwj", true).append(merge_rec(20, 2));
    shcache::PipelineJournal(tmp.path() / "b/pipelines2.nwj", true).append(merge_rec(30, 2));  // same pipeline, other key
    shcache::PipelineJournal(tmp.path() / "c/pipelines2.nwj", true).append(merge_rec(40, 3));
    const auto base = std::string("merge --gates all --keep-unresolved ");
    const auto a = tmp.path() / "a", b = tmp.path() / "b", c = tmp.path() / "c";
    const auto l1 = tmp.path() / "1.nwpl", l2 = tmp.path() / "2.nwpl", l3 = tmp.path() / "3.nwpl";
    check(run_merge(base + "--out " + q(l1) + q(a) + q(b) + q(c)) == 0 &&
              run_merge(base + "--out " + q(l2) + q(c) + q(b) + q(a)) == 0 &&
              run_merge(base + "--out " + q(l3) + q(b) + q(a) + q(c)) == 0,
          "M2 three merges");
    std::vector<shcache::PipelineRecord> back;
    check(!slurp(l1).empty() && slurp(l1) == slurp(l2) && slurp(l1) == slurp(l3) &&
              plist::read_list(l1, back).empty() && back.size() == 4,
          "M2 the same dirs in any argument order give the same list bytes");
    // the next harvest: the list as --add plus a new dir, in either order of the dirs
    const auto h1 = tmp.path() / "h1.nwpl", h2 = tmp.path() / "h2.nwpl";
    check(run_merge(base + "--add " + q(l1) + "--out " + q(h1) + q(c) + q(a)) == 0 &&
              run_merge(base + "--out " + q(h2) + q(a) + q(c) + "--add " + q(l2)) == 0 && slurp(h1) == slurp(h2),
          "M2 re-harvest with the list as --add is order independent too");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1) g_tool = argv[1];
    if (argc > 2) g_merge_tool = argv[2];
    if (argc > 3 && std::string(argv[3]) == "pixel") {
        // V3 only, with the gate that makes a pixel register word part of the stage id (read once per process, so
        // it cannot share a process with the gate-off checks); the CLI children inherit it
        setenv("NWIIU_SHADER_MASK", "1", 1);
        setenv("NWIIU_CUBE", "1", 1);  // the cube mask is part of the id too
        V3_pixel_register_variants();
        std::printf("shader_scan_test pixel: %d checks passed\n", g_checks);
        return 0;
    }
    A1_counts_and_dedupe();
    A2_uncompressed_archives();
    D1_two_scans_identical();
    D2_thread_counts();
    D3_listing_order();
    D4_duplicate_archive();
    D5_rerun_writes_nothing();
    D6_interrupted_scan_resumes();
    D7_manifest_round_trip();
    D8_dry_run_writes_nothing();
    G1_profile_gating();
    G2_unknown_container();
    G3_container_filtering();
    G4_key_path();
    G5_profile_parser();
    G5b_comment_lines_with_quotes();
    G6_streamout();
    R1_failure_does_not_stop_the_scan();
    R2_failures_grouped();
    R3_bad_archive_reported();
    R4_debug_env_refused();
    R5_stage_without_registers();
    R6_register_size_larger_than_record();
    H1_harvested_signatures_fill_vs_stages();
    H2_runtime_hits_scanner_output();
    H3_verify_journal();
    H4_signature_cap();
    P1b_harvested_layouts_survive_the_cap();
    H5_unsupported_vertex_format_reported();
    H6_stub_translators_are_used();
    P1_signature_file_and_stage_index();
    P2_list_from_another_box_prewarms_from_scan_stages();
    C1_gfd_container();
    C2_rpx_gfd_container();
    C4_gzip_pack();
    C3_record_size_sibling();
    V1_register_variants();
    V2_variant_misses_and_harvest_check();
    E1_emit_variants_fails_loudly();
    M1_merge_refuses_unreadable_inputs();
    M2_merge_output_independent_of_argument_order();
    std::printf("shader_scan_test: %d checks passed\n", g_checks);
    return 0;
}

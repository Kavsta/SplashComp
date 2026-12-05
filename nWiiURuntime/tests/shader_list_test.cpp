// csshaderlist (S1, S2 and the exact PS identity): shipped list wiring, the
// first-launch scan + exact resolve, card progress. Synthetic archives only.
// Runs with NWIIU_CUBE=1 NWIIU_SPI_MAP=1 (ctest ENVIRONMENT): the PS stage then
// depends on its registers and cube mask, as under the Color Splash profile.
#include "runtime/compile_progress.h"
#include "runtime/first_launch.h"
#include "runtime/nw4f_bfsha.h"
#include "runtime/pipeline_list.h"
#include "runtime/pm4_shader.h"
#include "runtime/shader_cache.h"
#include "runtime/shader_scan.h"
#include "runtime/title_config.h"
#include "support/fsha_builder.h"
#include "support/latte_fixtures.h"
#include "test_support.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>

namespace {
using namespace nwii::runtime;
namespace fx = latte_fx;

int g_checks = 0;
void check(bool ok, const char* msg) {
    ++g_checks;
    test::require(ok, msg);
}

void write_bytes(const std::filesystem::path& p, const std::vector<uint8_t>& b) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary | std::ios::trunc)
        .write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

uint32_t units(const std::vector<uint8_t>& p) { return static_cast<uint32_t>(p.size() / 8); }

fsha::Spec archive() {
    fsha::Spec s;
    s.name = "alpha";
    const auto v = fx::vertex_program(0);
    const auto p0 = fx::pixel_program();
    const auto p1 = fx::sample_program();
    s.stages = {{2, fsha::vs_dl(units(v), {0}), v},
                {5, fsha::ps_dl(units(p0), 0x14000002), p0},
                {5, fsha::ps_dl(units(p1), 0x14000002), p1}};
    s.programs = {{0, 1}, {0, 2}};
    return s;
}

void make_title(const std::filesystem::path& root) {
    write_bytes(root / "content/shaders/alpha.bfsha.lz", fsha::lz11_wrap(fsha::build(archive())));
}

scan::Profile profile() {
    scan::Profile p;
    p.containers = {"nw4f_bfsha"};
    p.roots = {"content/shaders"};
    p.compression = {"lz11_wrapped", "none"};
    return p;
}

// The runtime's translator input for (VS0, PS ps) with this cube mask.
shcache::ShaderSource blob(int ps, const std::vector<uint8_t>& fetch, uint32_t cube) {
    const auto parsed = *nw4f::parse_bfsha(fsha::build(archive())).archive;
    const auto v = *pm4::synth_vertex(pm4::decode_list(parsed.stages[0].dl_words));
    const auto p = *pm4::synth_pixel(pm4::decode_list(parsed.stages[ps].dl_words));
    shcache::ShaderSource s;
    s.vs_regs.assign(pm4::vs_regs(v).begin(), pm4::vs_regs(v).end());
    s.ps_regs.assign(pm4::ps_regs(p).begin(), pm4::ps_regs(p).end());
    s.vs_program = parsed.stages[0].program;
    s.ps_program = parsed.stages[ps].program;
    s.fetch_program = fetch;
    s.ps_cube_mask = cube;
    s.has_cube = true;
    return s;
}

// ------------------------------------------------------------------- S1

void S1_profile_section_and_precedence() {
    using namespace titlecfg;
    const std::string toml =
        "[shader_scan]\ncontainers = [\"nw4f_bfsha\"]\n\n"
        "[shader_list]\n"
        "list = \"configs/t/t.nwpl\"   # the list\n"
        "signatures = \"configs/t/t.nwsg\"\n"
        "gates = \"raster,formats\"\n"
        "allow = \"configs/t/live-allow.tsv\"\n";
    const auto r = parse_shader_list(toml, "/repo");
    check(r.error.empty() && r.shader_list, "S1 section parsed");
    check(r.shader_list->list == "/repo/configs/t/t.nwpl" &&
              r.shader_list->signatures == "/repo/configs/t/t.nwsg" &&
              r.shader_list->allow == "/repo/configs/t/live-allow.tsv" &&
              r.shader_list->gates == "raster,formats",
          "S1 paths are relative to the repo root, comment stripped");
    check(repo_base("/repo/configs/t.toml") == "/repo" && repo_base("/x/y/t.toml") == "/x/y",
          "S1 repo base = parent of configs/");
    check(!parse_shader_list("[shader_scan]\nkey_path = \"pm4_dl\"\n", "/r").shader_list,
          "S1 no section = no list");
    check(!parse_shader_list("[shader_list]\nbogus = \"x\"\n", "/r").error.empty(),
          "S1 unknown key refused");
    check(!parse_shader_list("[shader_list]\nsignatures = \"x\"\n", "/r").error.empty(),
          "S1 a section without a list is refused");
    const auto cfg = r.shader_list;
    check(!decide(nullptr, nullptr, cfg, true).set_list, "S1 NWIIU_SHADER_LIST unset: off");
    check(!decide("0", nullptr, cfg, true).set_list, "S1 NWIIU_SHADER_LIST=0: off");
    const auto d = decide("1", nullptr, cfg, true);
    check(d.set_list && d.list == "/repo/configs/t/t.nwpl" && d.sigs == "/repo/configs/t/t.nwsg" &&
              d.why == "profile",
          "S1 on + env unset: the profile list");
    check(!decide("1", "0", cfg, true).set_list && decide("1", "0", cfg, true).why == "opted-out",
          "S1 NWIIU_PREWARM_LIST=0 opts out");
    check(!decide("1", "/x.nwpl", cfg, true).set_list && decide("1", "/x.nwpl", cfg, true).why == "env-list",
          "S1 an explicit NWIIU_PREWARM_LIST wins");
    check(!decide("1", nullptr, cfg, false).set_list && decide("1", nullptr, cfg, false).why == "list-missing",
          "S1 a missing list file is not exported");
    check(!decide("1", nullptr, std::nullopt, true).set_list, "S1 no section: nothing");
#ifdef NWIIU_REPO_DIR
    // the shipped Color Splash profile: both sections parse, paths in the repo
    const std::filesystem::path real_toml = std::filesystem::path(NWIIU_REPO_DIR) / "configs/color-splash.toml";
    const auto real = load_shader_list(real_toml);
    check(real.error.empty() && real.shader_list &&
              real.shader_list->list == std::filesystem::path(NWIIU_REPO_DIR) /
                                            "configs/color-splash/color-splash.nwpl",
          "S1 configs/color-splash.toml [shader_list] parses");
    check(scan::load_profile(real_toml).profile.has_value(), "S1 its [shader_scan] still parses");
#endif
}

// ------------------------------------------------------- exact PS identity

void X1_record_tail_sidecar_index() {
    shcache::PipelineRecord r;
    r.key = {1, 2};
    r.pipeline_hash = 9;
    r.streams = {{0, 30, 8}};
    r.vs_id = {3, 4};
    r.ps_id = {5, 6};
    auto legacy = shcache::serialize_record_ext(r);
    r.ps_full = {7, 8};
    r.ps_cube = 0x5;
    shcache::PipelineRecord back, back_legacy;
    check(shcache::parse_record_ext(shcache::serialize_record_ext(r), back) && back == r,
          "X1 ps_full + cube survive the record tail");
    check(shcache::parse_record_ext(legacy, back_legacy) && back_legacy.ps_full == shcache::ShaderKey{} &&
              back_legacy.vs_id == r.vs_id,
          "X1 a record without the tail still parses (ps_full unknown)");
    // merge: a later duplicate fills ps_full into a legacy first entry
    shcache::PipelineRecord old = r;
    old.ps_full = {};
    old.ps_cube = 0;
    const auto merged = plist::merge({{old}, {r}});
    check(merged.size() == 1 && merged[0].ps_full == r.ps_full && merged[0].ps_cube == 5,
          "X1 merge dedupes and fills ps_full");
    // stage index F lines
    plist::StageIndex idx;
    idx.set_psf({7, 8}, {9, 10});
    plist::StageIndex again;
    check(again.parse(idx.serialize("s"), "s") && again.psf({7, 8}) == shcache::ShaderKey{9, 10},
          "X1 stage index keeps the exact PS entries");
    // src sidecar: cube known for new blobs, unknown for legacy ones
    test::TempDir tmp;
    shcache::ShaderDiskCache disk(tmp.path());
    auto s = blob(1, fx::fetch_program({{.semantic = 0, .format = 30}}), 3);
    check(disk.store_source({1, 1}, s), "X1 store");
    shcache::ShaderSource got;
    check(disk.load_source({1, 1}, got) && got.has_cube && got.ps_cube_mask == 3 &&
              got.input().ps_cube_mask == 3,
          "X1 cube mask round trip through the sidecar");
    s.has_cube = false;
    check(disk.store_source({2, 2}, s) && disk.load_source({2, 2}, got) && !got.has_cube,
          "X1 a blob without sidecar reads as cube unknown");
    // the PS full id separates cube masks and register words; ps_id does not
    check(shcache::ps_stage_needs_regs(), "X1 test runs with PS-register gates on");
    const auto a = blob(1, {}, 0), b = blob(1, {}, 1);
    check(!(shcache::ps_stage_full_id(a.ps_program, a.ps_regs, 0) ==
            shcache::ps_stage_full_id(b.ps_program, b.ps_regs, 1)) &&
              shcache::ps_stage_id(a.ps_program) == shcache::ps_stage_id(b.ps_program),
          "X1 full id differs by cube mask, program id does not");
}

// ------------------------------------------------------------------- S2

// Box A plays (src blob with cube sidecar -> record with ps_full), ships list +
// signatures. Box B (the player): first launch scans in-process, prewarm
// resolves the exact PS, the draw then hits both stages (no live translate).
void S2_first_launch_resolves_exactly() {
    test::TempDir tmp;
    make_title(tmp.path());
    const auto fetch = fx::fetch_program({{.semantic = 0, .format = 30}});
    const auto box_a = tmp.path() / "a";
    const uint32_t cube = 1;  // the draw had a cube map in slot 0
    const auto played = blob(2, fetch, cube);
    shcache::ShaderDiskCache disk_a(box_a);
    const auto key = shcache::content_key(played.input(), "st");
    disk_a.store_source(key, played);
    shcache::PipelineRecord rec;
    rec.key = key;
    rec.pipeline_hash = 0xABCDull;
    rec.blend_word = 0x80000000u;
    rec.streams = {{0, 30, 8}};
    check(plist::fill_ids(box_a, rec) && !(rec.ps_full == shcache::ShaderKey{}) && rec.ps_cube == cube,
          "S2 record carries ps_full + cube from the sidecar");
    // a legacy record (no ps_full) for the other pair: must not be built
    shcache::PipelineRecord legacy = rec;
    legacy.pipeline_hash = 0xBEEFull;
    legacy.key = {0x51, 0x52};
    legacy.ps_full = {};
    legacy.ps_cube = 0;
    const auto list = tmp.path() / "t.nwpl";
    const auto sigs = tmp.path() / "t.nwsg";
    check(plist::write_list(list, {rec, legacy}, {}), "S2 list written");
    check(plist::write_signatures(sigs, plist::signatures_from_cache(box_a)), "S2 signatures written");

    const auto box_b = tmp.path() / "b";
    firstlaunch::Request req;
    req.title_root = tmp.path();
    req.cache_dir = box_b;
    req.list = list;
    req.sigs = sigs;
    req.profile = profile();
    req.stamp = "st";
    req.threads = 2;
    auto& c = progress::counters();
    const uint64_t done0 = c.scan_done, total0 = c.scan_total;
    const auto out = firstlaunch::run(req);
    check(out.ran && out.why.empty() && out.report.failures.empty(), "S2 scan ran clean");
    check(out.catalog && out.report.ps_catalog == 2 && out.report.ps_translated == 0,
          "S2 PS programs go to the catalog, none translated by the scan");
    check(c.scan_total - total0 >= 2 && c.scan_done - done0 == c.scan_total - total0,
          "S2 scan progress counts up to its total");
    check(std::filesystem::exists(firstlaunch::marker_path(box_b)), "S2 marker written");
    check(!firstlaunch::needs_scan(box_b, firstlaunch::marker("st", list, sigs)),
          "S2 the next launch skips the scan");
    check(firstlaunch::needs_scan(box_b, firstlaunch::marker("other", list, sigs)),
          "S2 another build stamp rescans");
    check(firstlaunch::run(req).skipped, "S2 run() honours the marker");

    setenv("NWIIU_PREWARM_LIST", list.c_str(), 1);
    {
        shcache::ShaderCache cache(box_b, "st");
        cache.set_ps_catalog(out.catalog);
        std::vector<uint32_t> got_vs, got_ps;
        uint64_t built_hash = 0;
        const auto res = cache.prewarm([&](const shcache::PipelineRecord& r, const LatteTranslation& t) {
            built_hash = r.pipeline_hash;
            got_vs = t.vertex_spirv;
            got_ps = t.fragment_spirv;
            return true;
        }, 1);
        check(res.entries == 2 && res.built == 1 && res.staged == 1 && res.ps_exact == 1 &&
                  res.unresolved_legacy == 1 && built_hash == 0xABCDull,
              "S2 exact record built, legacy record left to play (not guessed)");
        shcache::ShaderCache direct(tmp.path() / "x", "st");
        const auto want = direct.translate(played.input());
        check(got_vs == want.vertex_spirv && got_ps == want.fragment_spirv,
              "S2 prewarmed translation equals the live one (cube mask honoured)");
    }
    {
        // second launch: no catalog, the exact PS comes from the index
        shcache::ShaderCache cache(box_b, "st");
        const auto res = cache.prewarm({}, 1);
        check(res.built == 1 && res.staged == 1 && res.ps_exact == 0 && res.unresolved_ps == 0,
              "S2 warm launch resolves through the index without a scan");
        // the draw: content-key miss, both stages hit -> no live translate
        const auto before = progress::read();
        cache.translate(played.input());
        check(progress::read().live_translate == before.live_translate,
              "S2 the draw assembles from stored stages (no live translate)");
    }
    unsetenv("NWIIU_PREWARM_LIST");
}

// The card: scan phase shows the scan counters, the bar never moves back.
void S2_card_progress_monotonic() {
    progress::Overlay o;
    progress::Snapshot s;
    s.phase = progress::kPhaseScan;
    s.scan_total = 10;
    s.scan_done = 5;
    auto v = o.step(s, 1000);
    check(v.mode == progress::Mode::Card && v.phase == progress::kPhaseScan && v.fraction == 0.5f,
          "S2 scan phase card at 50 %");
    s.scan_total = 40;  // VS jobs became known
    s.scan_done = 6;
    v = o.step(s, 1016);
    check(v.fraction == 0.5f, "S2 bar does not step back when the total grows");
    s.scan_done = 40;
    v = o.step(s, 1032);
    check(v.fraction == 1.0f, "S2 bar completes");
    check(progress::format_status(v) == "scanning shaders 40/40", "S2 status text");
    s.phase = progress::kPhaseBuild;
    s.replay_total = 4;
    s.replay_done = 1;
    v = o.step(s, 1048);
    check(v.mode == progress::Mode::Card && v.fraction == 0.25f &&
              progress::format_status(v) == "compiling shaders 1/4",
          "S2 then the build phase card");
}

}  // namespace

int main() {
    S1_profile_section_and_precedence();
    X1_record_tail_sidecar_index();
    S2_first_launch_resolves_exactly();
    S2_card_progress_monotonic();
    std::printf("shader_list_test: %d checks passed\n", g_checks);
    return 0;
}

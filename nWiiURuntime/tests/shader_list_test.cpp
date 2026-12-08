// csshaderlist (S1, S2 and the exact PS identity): shipped list wiring, the
// first-launch scan + exact resolve, card progress. Synthetic archives only.
// Runs with NWIIU_CUBE=1 NWIIU_SPI_MAP=1 (ctest ENVIRONMENT): the PS stage then
// depends on its registers and cube mask, as under the Color Splash profile.
#include "runtime/compile_progress.h"
#include "runtime/first_launch.h"
#include "runtime/gx2_draw_prep.h"
#include "runtime/nw4f_bfsha.h"
#include "runtime/pipeline_list.h"
#include "runtime/pm4_shader.h"
#include "runtime/shader_cache.h"
#include "runtime/shader_scan.h"
#include "runtime/title_config.h"
#include "support/fsha_builder.h"
#include "support/latte_fixtures.h"
#include "test_support.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <thread>
#include <unistd.h>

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

// A guest memory holding three descriptors + programs, so the renderer's own
// hash functions (gx2_draw_prep.h) give the pipeline hash a legacy record has.
struct FakeMem {
    std::map<uint32_t, uint8_t> bytes;
    void put32(uint32_t a, uint32_t v) {
        for (int i = 0; i < 4; ++i) bytes[a + i] = static_cast<uint8_t>(v >> (24 - 8 * i));
    }
    uint32_t read32(uint32_t a, int) const {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const auto it = bytes.find(a + i);
            v = (v << 8) | (it == bytes.end() ? 0u : it->second);
        }
        return v;
    }
};

void X2_cube_recovered_from_pipeline_hash() {
    shcache::ShaderSource s;
    s.vs_regs.resize(0xD0 / 4);
    s.ps_regs.resize(0xA4 / 4);
    for (size_t i = 0; i < s.vs_regs.size(); ++i) s.vs_regs[i] = 0x1000u + static_cast<uint32_t>(i);
    for (size_t i = 0; i < s.ps_regs.size(); ++i) s.ps_regs[i] = 0x2000u + static_cast<uint32_t>(i) * 3;
    s.vs_program = {1, 2, 3, 4, 5, 6, 7, 8};
    s.ps_program = {9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20};
    s.fetch_program = {0xA0, 0xA1, 0xA2, 0xA3};
    FakeMem m;
    const auto place = [&](uint32_t desc, uint32_t data, const std::vector<uint32_t>& regs,
                           uint32_t size_off, uint32_t data_off, const std::vector<uint8_t>& prog) {
        for (size_t i = 0; i < regs.size(); ++i) m.put32(desc + static_cast<uint32_t>(i) * 4, regs[i]);
        m.put32(desc + size_off, static_cast<uint32_t>(prog.size()));
        m.put32(desc + data_off, data);
        for (size_t i = 0; i < prog.size(); ++i) m.bytes[data + static_cast<uint32_t>(i)] = prog[i];
    };
    place(0x10000, 0x40000, s.vs_regs, 0xD0, 0xD4, s.vs_program);
    place(0x20000, 0x50000, s.ps_regs, 0xA4, 0xA8, s.ps_program);
    place(0x30000, 0x60000, {}, 0x08, 0x0C, s.fetch_program);
    const drawprep::ShaderTriple t{0x10000, 0x20000, 0x30000};
    const uint64_t memo = drawprep::shader_combined_hash(m, t);
    const auto with_cube = [&](uint64_t hash, uint32_t cube) {  // the renderer's memo mixing
        return cube == 0 ? hash : (hash ^ cube) * 1099511628211ull;
    };
    check(plist::recover_cube(s, with_cube(memo, 0)) == 0u, "X2 memo form, no cube");
    check(plist::recover_cube(s, with_cube(memo, 0x5)) == 5u, "X2 memo form, cube 0x5 recovered");
    check(plist::recover_cube(s, with_cube(memo, 0x8001)) == 0x8001u, "X2 memo form, high slot");
    // memo off: the renderer seeds the whole-triple FNV with the cube mask
    // (h = (basis ^ cube) * prime, then drawprep's program mixing)
    const auto seeded = [&](uint32_t cube) {
        uint64_t h = (1469598103934665603ull ^ cube) * 1099511628211ull;
        const auto mix = [&h](uint32_t v) { h = (h ^ v) * 1099511628211ull; };
        const auto prog = [&](uint32_t d, uint32_t regs_bytes, uint32_t so, uint32_t dof) {
            for (uint32_t i = 0; i < regs_bytes / 4; ++i) mix(m.read32(d + i * 4, 0));
            const uint32_t size = m.read32(d + so, 0), data = m.read32(d + dof, 0);
            mix(size);
            for (uint32_t i = 0; i + 4 <= size; i += 4) mix(m.read32(data + i, 0));
        };
        prog(0x10000, 0xD0, 0xD0, 0xD4);
        prog(0x20000, 0xA4, 0xA4, 0xA8);
        prog(0x30000, 0, 0x08, 0x0C);
        return h;
    };
    check(plist::recover_cube(s, seeded(0)) == 0u && plist::recover_cube(s, seeded(3)) == 3u,
          "X2 memo-off form recovered too");
    check(!plist::recover_cube(s, 0x123456789ull).has_value(), "X2 an unrelated hash recovers nothing");
    auto other = s;
    other.ps_program[0] ^= 1;
    check(!plist::recover_cube(other, with_cube(memo, 0x5)).has_value(),
          "X2 a different program never matches");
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
    {  // H: a journal copied from another box (no src there) fills from box A
        shcache::PipelineRecord copied = rec;
        copied.vs_id = copied.ps_id = copied.ps_full = {};
        copied.ps_cube = 0;
        const auto other = tmp.path() / "copied";
        std::filesystem::create_directories(other);
        check(!plist::fill_ids_any({other}, copied) && copied.ps_full == shcache::ShaderKey{},
              "H no src anywhere: ps_full stays unknown");
        check(plist::fill_ids_any({other, box_a}, copied) && copied.ps_full == rec.ps_full &&
                  copied.ps_cube == cube && copied.vs_id == rec.vs_id,
              "H ps_full filled from another dir holding the key");
    }
    {  // H2: records with no resolvable source are skipped by the harvest rule (never matchable)
        const auto other = tmp.path() / "copied";
        std::vector<shcache::PipelineRecord> recs(3, rec);
        recs[0].vs_id = {0x11, 0x22};  // own dir has the blob: ids recomputed
        recs[1].key = {0xDEAD, 0xBEEF};  // no src blob anywhere: stored ids only
        recs[1].vs_id = {0x55, 0x66};
        recs[1].ps_full = {0x77, 0x88};
        recs[2].vs_id = recs[2].ps_id = recs[2].ps_full = {};  // from a dir without src, key held by box A
        auto own_dir_first = recs;
        const auto got = plist::resolve_harvest_ids(recs, 0, {box_a, other}, true);
        check(got.own == 2 && got.cross == 0 && got.dropped == 1 && recs.size() == 2,
              "H2 the record without any src blob is dropped");
        check(recs[0].vs_id == rec.vs_id && recs[1].ps_full == rec.ps_full,
              "H2 kept records carry ids recomputed from the src blob");
        const auto cross = plist::resolve_harvest_ids(own_dir_first, 1, {box_a, other}, true);
        check(cross.own == 0 && cross.cross == 2 && cross.dropped == 1 && own_dir_first.size() == 2,
              "H2 records resolved through another dir's src are kept");
        {  // a legacy blob (no cube sidecar) whose cube mask the pipeline hash cannot prove: ps_full unknown
            auto legacy = blob(2, fetch, cube);
            legacy.has_cube = false;
            legacy.ps_cube_mask = 0;
            const auto lkey = shcache::content_key(legacy.input(), "legacy");
            disk_a.store_source(lkey, legacy);
            shcache::PipelineRecord lrec = rec;
            lrec.key = lkey;
            lrec.pipeline_hash = 0x1234567ull;  // not the renderer's hash for any cube mask
            lrec.ps_full = {};
            std::vector<shcache::PipelineRecord> two{rec, lrec};
            const auto lg = plist::resolve_harvest_ids(two, 0, {box_a}, true);
            check(lg.unresolved == 1 && lg.dropped == 1 && two.size() == 1 && two[0].key == rec.key,
                  "H2 a legacy record whose ps_full stays unknown is dropped");
        }
        auto keep = std::vector<shcache::PipelineRecord>{rec, rec};
        keep[1].key = {0xDEAD, 0xBEEF};
        const auto kept = plist::resolve_harvest_ids(keep, 0, {box_a}, false);
        check(kept.unresolved == 1 && kept.dropped == 0 && keep.size() == 2, "H2 drop_unresolved=false lists them anyway (counted)");
    }
    {  // H: harvest recomputes stored ids (they follow the journal run's gates)
        shcache::PipelineRecord stale = rec;
        stale.vs_id = {0x11, 0x22};
        stale.ps_full = {0x33, 0x44};
        auto kept = stale;
        check(plist::fill_ids(box_a, kept) && kept.vs_id == stale.vs_id,
              "H without recompute the stored ids stay");
        check(plist::fill_ids(box_a, stale, true) && stale.vs_id == rec.vs_id && stale.ps_full == rec.ps_full,
              "H recompute replaces stored ids from the src blob");
        auto far = rec;
        far.vs_id = {0x11, 0x22};
        const auto empty_dir = tmp.path() / "nosrc";
        std::filesystem::create_directories(empty_dir);
        check(plist::fill_ids_any({empty_dir, box_a}, far, true) && far.vs_id == rec.vs_id,
              "H recompute through another dir");
    }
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
    // a register-variant file next to the signatures (<sigs>.nwvr) is part of the marker and is loaded by the scan
    check(firstlaunch::variants_path(sigs) == tmp.path() / "t.nwvr" && firstlaunch::variants_path({}).empty(),
          "S2 variants file sits next to the signatures");
    {
        const auto before = firstlaunch::marker("st", list, sigs);
        check(plist::write_variants(firstlaunch::variants_path(sigs),
                                    {{{1, 2}, {3, 4}, {{16, 3}}}}),
              "S2 variants file written");
        check(firstlaunch::marker("st", list, sigs) != before && firstlaunch::needs_scan(box_b, firstlaunch::marker("st", list, sigs)),
              "S2 a new variants file rescans");
        check(firstlaunch::run(req).report.variants_loaded == 1, "S2 the scan loads the variants file");
    }

    setenv("NWIIU_PREWARM_LIST", list.c_str(), 1);
    std::vector<uint32_t> want_vs, want_ps;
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
        check(res.staged_cached == 0, "S3 the first launch assembles (nothing cached yet)");
        want_vs = got_vs;
        want_ps = got_ps;
    }
    {
        // second launch: no catalog, the exact PS comes from the index
        shcache::ShaderCache cache(box_b, "st");
        std::vector<uint32_t> warm_vs, warm_ps;
        const auto res = cache.prewarm([&](const shcache::PipelineRecord&, const LatteTranslation& t) {
            warm_vs = t.vertex_spirv;
            warm_ps = t.fragment_spirv;
            return true;
        }, 1);
        check(res.built == 1 && res.staged == 1 && res.ps_exact == 0 && res.unresolved_ps == 0,
              "S2 warm launch resolves through the index without a scan");
        check(res.staged_cached == 1 && warm_vs == want_vs && warm_ps == want_ps,
              "S3 the warm launch loads the assembled pair whole, identical to the first launch's");
        // the draw: content-key miss, both stages hit -> no live translate
        const auto before = progress::read();
        cache.translate(played.input());
        check(progress::read().live_translate == before.live_translate,
              "S2 the draw assembles from stored stages (no live translate)");
    }
    unsetenv("NWIIU_PREWARM_LIST");
}

// review-shader: a first launch cut short (deadline, quit, crash) must not commit the scan marker. The exact PS
// stages reach the index only through the prewarm that runs while the catalog is in memory; with the marker
// committed early, every later launch skipped the scan and left the cut records unresolved for good.
void S4_interrupted_first_launch_rescans() {
    test::TempDir tmp;
    make_title(tmp.path());
    const auto fetch = fx::fetch_program({{.semantic = 0, .format = 30}});
    const auto box_a = tmp.path() / "a";
    shcache::ShaderDiskCache disk_a(box_a);
    std::vector<shcache::PipelineRecord> recs;
    for (int ps : {1, 2}) {
        const auto played = blob(ps, fetch, 1);
        const auto key = shcache::content_key(played.input(), "st");
        disk_a.store_source(key, played);
        shcache::PipelineRecord r;
        r.key = key;
        r.pipeline_hash = 0x100ull + static_cast<uint64_t>(ps);
        r.blend_word = 0x80000000u;
        r.streams = {{0, 30, 8}};
        check(plist::fill_ids(box_a, r) && !(r.ps_full == shcache::ShaderKey{}), "S4 exact record");
        recs.push_back(r);
    }
    const auto list = tmp.path() / "t.nwpl", sigs = tmp.path() / "t.nwsg";
    check(plist::write_list(list, recs, {}) && plist::write_signatures(sigs, plist::signatures_from_cache(box_a)),
          "S4 list + signatures");
    const auto box_b = tmp.path() / "b";
    firstlaunch::Request req;
    req.title_root = tmp.path();
    req.cache_dir = box_b;
    req.list = list;
    req.sigs = sigs;
    req.profile = profile();
    req.stamp = "st";
    req.threads = 1;
    req.defer_marker = true;
    const auto want = firstlaunch::marker("st", list, sigs);
    const auto first = firstlaunch::run(req);
    check(first.ran && first.why.empty() && first.marker_pending == want &&
              !std::filesystem::exists(firstlaunch::marker_path(box_b)),
          "S4 defer_marker: the scan leaves the marker pending");
    setenv("NWIIU_PREWARM_LIST", list.c_str(), 1);
    const auto slow_build = [](const shcache::PipelineRecord&, const LatteTranslation&) {
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        return true;
    };
    const auto fast_build = [](const shcache::PipelineRecord&, const LatteTranslation&) { return true; };
    {   // launch 1: the prewarm deadline passes after the first record (the player quits, the machine is slow)
        shcache::ShaderCache cache(box_b, "st");
        cache.set_ps_catalog(first.catalog);
        const auto res = cache.prewarm(slow_build, 1, 30);
        check(res.built == 1 && res.deadline_skipped == 1 && res.skipped == 1 && !res.complete(),
              "S4 one record built, one cut by the deadline");
        check(!firstlaunch::commit_after_prewarm(first.marker_pending, res, box_b) &&
                  firstlaunch::needs_scan(box_b, want),
              "S4 an incomplete prewarm does not commit the marker");
    }
    {   // what an early marker caused: a launch without the catalog cannot resolve the cut record
        shcache::ShaderCache cache(box_b, "st");
        const auto res = cache.prewarm(fast_build, 1);
        check(res.built == 1 && res.unresolved_ps == 1, "S4 (without a rescan the cut record stays unresolved)");
    }
    {   // launch 2: the marker is still pending, so the scan runs again and the prewarm completes
        const auto again = firstlaunch::run(req);
        check(again.ran && !again.skipped && again.catalog, "S4 the next launch scans again");
        shcache::ShaderCache cache(box_b, "st");
        cache.set_ps_catalog(again.catalog);
        const auto res = cache.prewarm(fast_build, 1);
        check(res.built == 2 && res.unresolved_ps == 0 && res.deadline_skipped == 0 && res.complete(),
              "S4 every record resolves");
        check(firstlaunch::commit_after_prewarm(again.marker_pending, res, box_b) &&
                  !firstlaunch::needs_scan(box_b, want),
              "S4 a complete prewarm commits the marker");
        check(!std::filesystem::exists(firstlaunch::marker_path(box_b).string() + ".tmp." + std::to_string(::getpid())),
              "S4 no temp marker left");
    }
    {   // launch 3: scan skipped, the index resolves both records without the catalog
        check(firstlaunch::run(req).skipped, "S4 the marker is honoured");
        shcache::ShaderCache cache(box_b, "st");
        const auto res = cache.prewarm(fast_build, 1);
        check(res.built == 2 && res.unresolved_ps == 0, "S4 warm launch resolves everything");
    }
    check(!firstlaunch::commit_after_prewarm("", shcache::PrewarmResult{}, tmp.path() / "none") &&
              !std::filesystem::exists(firstlaunch::marker_path(tmp.path() / "none")),
          "S4 nothing pending (scan skipped): nothing written");
    unsetenv("NWIIU_PREWARM_LIST");
}

// S3: the staged-pair key is exact (every component matters) and never a live content key.
void S3_staged_pair_key() {
    const shcache::ShaderKey rk{1, 2}, vk{3, 4}, pk{5, 6};
    const auto base = shcache::staged_pair_key(rk, vk, pk, "st");
    check(base == shcache::staged_pair_key(rk, vk, pk, "st"), "S3 deterministic");
    check(!(base == shcache::staged_pair_key({9, 2}, vk, pk, "st")) &&
              !(base == shcache::staged_pair_key(rk, {3, 9}, pk, "st")) &&
              !(base == shcache::staged_pair_key(rk, vk, {9, 6}, "st")) &&
              !(base == shcache::staged_pair_key(rk, vk, pk, "st2")),
          "S3 record key, VS stage, PS stage and stamp each change the key");
    check(!(base == shcache::staged_pair_key(rk, pk, vk, "st")), "S3 stage order matters");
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

// pm33: the shipped Color Splash prewarm data is self-consistent. Lists from two lines (wiiu/main's
// harvests, upstream's) are combined with nwiiu_pipeline_merge; a binary conflict resolved by taking
// one side's file, or a sidecar left from an older list, shows up here instead of in a player's run.
void S5_shipped_prewarm_data_consistent() {
#ifdef NWIIU_REPO_DIR
    const std::filesystem::path dir = std::filesystem::path(NWIIU_REPO_DIR) / "configs/color-splash";
    std::vector<shcache::PipelineRecord> list;
    plist::ListInfo info;
    check(plist::read_list(dir / "color-splash.nwpl", list, &info).empty() && !list.empty() &&
              info.count == list.size(),
          "S5 shipped list reads with this build's key/list version");
    bool ids = true;
    std::set<uint64_t> identities;
    for (const auto& r : list) {
        ids &= (r.vs_id.lo | r.vs_id.hi) != 0 && (r.ps_id.lo | r.ps_id.hi) != 0 &&
               (r.ps_full.lo | r.ps_full.hi) != 0 && r.raster_key != 0;
        identities.insert(plist::record_identity(r));
    }
    check(ids, "S5 every shipped record carries vs/ps ids, ps_full and a raster word (no unresolved record)");
    check(identities.size() == list.size(), "S5 no two shipped records share a merge identity");
    check(plist::merge_canonical({}, {list}) == list,
          "S5 the shipped list is in the merge tool's canonical form (a union with any subset reproduces it)");
    std::vector<shcache::PipelineRecord> half(list.begin(), list.begin() + list.size() / 2);
    check(plist::merge_canonical({}, {half, list}) == list && plist::merge_canonical({}, {list, half}) == list,
          "S5 union with a subset, either order: unchanged");
    plist::PriorityTags tags;
    check(plist::read_priority(dir / "color-splash.nwpr", tags).empty() && !tags.empty(),
          "S5 prewarm sidecar parses");
    auto pruned = tags;
    check(plist::prune_priority(pruned, list) == 0,
          "S5 every sidecar id is a record of the shipped list (sidecar not stale)");
    std::vector<plist::SigRecord> sigs;
    check(plist::read_signatures(dir / "color-splash.nwsg", sigs).empty() && !sigs.empty(),
          "S5 signature file parses");
    check(plist::serialize_signatures(plist::canonical_signatures(sigs)) == plist::serialize_signatures(sigs),
          "S5 signature file is canonical (deduplicated by program + signature, sorted)");
    std::vector<plist::VariantRecord> variants;
    check(plist::read_variants(dir / "color-splash.nwvr", variants).empty() && !variants.empty(),
          "S5 register-variant file parses");
#endif
}

int main() {
    S1_profile_section_and_precedence();
    X1_record_tail_sidecar_index();
    X2_cube_recovered_from_pipeline_hash();
    S2_first_launch_resolves_exactly();
    S4_interrupted_first_launch_rescans();
    S2_card_progress_monotonic();
    S3_staged_pair_key();
    S5_shipped_prewarm_data_consistent();
    std::printf("shader_list_test: %d checks passed\n", g_checks);
    return 0;
}

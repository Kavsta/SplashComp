// NWIIU_SHADER_PRETRANSLATE: exact keys. A synthetic title (one VS with a harvested
// signature, one VS without, two PS) goes through the first-launch scan; the pass then
// produces what the runtime lookups hit and nothing under a key they would not match.
// Runs with NWIIU_CUBE=1 NWIIU_SPI_MAP=1 (ctest ENVIRONMENT), as the Color Splash profile.
#include "runtime/compile_progress.h"
#include "runtime/first_launch.h"
#include "runtime/latte_shader.h"
#include "runtime/msl_convert.h"
#include "runtime/nw4f_bfsha.h"
#include "runtime/pipeline_list.h"
#include "runtime/pm4_shader.h"
#include "runtime/pretranslate.h"
#include "runtime/shader_cache.h"
#include "runtime/shader_optimizer.h"
#include "runtime/shader_scan.h"
#include "support/fsha_builder.h"
#include "support/latte_fixtures.h"
#include "test_support.h"

#include <cstdio>
#include <fstream>
#include <set>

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
    const auto v0 = fx::vertex_program(0);
    const auto v1 = fx::vertex_program(1);
    const auto p0 = fx::pixel_program();
    const auto p1 = fx::sample_program();
    s.stages = {{2, fsha::vs_dl(units(v0), {0}), v0},
                {5, fsha::ps_dl(units(p0), 0x14000002), p0},
                {5, fsha::ps_dl(units(p1), 0x14000002), p1},
                {2, fsha::vs_dl(units(v1), {0}), v1}};
    s.programs = {{0, 1}, {0, 2}, {3, 1}};
    return s;
}

scan::Profile profile() {
    scan::Profile p;
    p.containers = {"nw4f_bfsha"};
    p.roots = {"content/shaders"};
    p.compression = {"lz11_wrapped", "none"};
    return p;
}

shcache::ShaderSource blob(int vs, int ps, const std::vector<uint8_t>& fetch, uint32_t cube) {
    const auto parsed = *nw4f::parse_bfsha(fsha::build(archive())).archive;
    const auto v = *pm4::synth_vertex(pm4::decode_list(parsed.stages[vs].dl_words));
    const auto p = *pm4::synth_pixel(pm4::decode_list(parsed.stages[ps].dl_words));
    shcache::ShaderSource s;
    s.vs_regs.assign(pm4::vs_regs(v).begin(), pm4::vs_regs(v).end());
    s.ps_regs.assign(pm4::ps_regs(p).begin(), pm4::ps_regs(p).end());
    s.vs_program = parsed.stages[vs].program;
    s.ps_program = parsed.stages[ps].program;
    s.fetch_program = fetch;
    s.ps_cube_mask = cube;
    s.has_cube = true;
    return s;
}

size_t count_files(const std::filesystem::path& d) {
    size_t n = 0;
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file()) ++n;
    }
    return n;
}

constexpr const char* kStamp = "st";

struct Rig {
    test::TempDir tmp;
    std::filesystem::path cache;
    std::vector<uint8_t> fetch = fx::fetch_program({{.semantic = 0, .format = 30}});
    std::shared_ptr<plist::PsCatalog> catalog;
    plist::StageIndex index;
    scan::Report report;
    Rig() {
        write_bytes(tmp.path() / "content/shaders/alpha.bfsha.lz", fsha::lz11_wrap(fsha::build(archive())));
        // box A played VS0 with PS0: its signature ships in the .nwsg; VS1 is never played
        const auto box_a = tmp.path() / "a";
        const auto played = blob(0, 1, fetch, 0);
        shcache::ShaderDiskCache disk_a(box_a);
        disk_a.store_source(shcache::content_key(played.input(), kStamp), played);
        const auto list = tmp.path() / "t.nwpl";
        const auto sigs = tmp.path() / "t.nwsg";
        check(plist::write_list(list, {}, {}), "rig list written");
        check(plist::write_signatures(sigs, plist::signatures_from_cache(box_a)), "rig signatures written");
        cache = tmp.path() / "player";
        firstlaunch::Request req;
        req.title_root = tmp.path();
        req.cache_dir = cache;
        req.list = list;
        req.sigs = sigs;
        req.profile = profile();
        req.stamp = kStamp;
        req.threads = 2;
        const auto out = firstlaunch::run(req);
        check(out.ran && out.why.empty() && out.catalog, "rig first-launch scan ran");
        catalog = out.catalog;
        report = out.report;
        check(index.load(plist::StageIndex::path(cache), kStamp), "rig stage index written by the scan");
    }
    pretranslate::Options options(bool msl, bool alpha, bool optimize, bool opt_cache) const {
        pretranslate::Options o;
        o.stamp = kStamp;
        o.catalog = catalog.get();
        o.ps_stage_keys = index.ps_stage_keys();
        o.vs_stage_keys = index.vs_stage_keys();
        o.threads = 2;
        o.msl = msl;
        o.alpha_fold = alpha;
        o.optimize_fragments = optimize;
        o.opt_cache = opt_cache;
        return o;
    }
};

void exact_stage_keys() {
    Rig rig;
    shcache::ShaderDiskCache disk(rig.cache);
    const auto st_before = count_files(rig.cache / "st");
    check(rig.catalog->variants() == 2 && rig.report.unique_vs == 2 && rig.index.vs_stage_keys().size() == 1,
          "scan: 2 PS variants in the catalog, 2 VS programs, one VS stage (the harvested signature)");

    // before: a runtime pair lookup (VS0 + PS0, no cube) finds the VS stage only
    shcache::ShaderCache cache(rig.cache, kStamp);
    const auto in0 = blob(0, 1, rig.fetch, 0);
    int hits = -1;
    (void)cache.build(in0.input(), shcache::content_key(in0.input(), kStamp), &hits);
    // build() translated the PS live and stored it: use a fresh dir for the before/after proof
    check(hits == 1, "before: only the scan's VS stage is there, the PS stage is a live translate");

    // a fresh cache dir with the same scan result, then the pass
    Rig rig2;
    shcache::ShaderDiskCache disk2(rig2.cache);
    auto o = rig2.options(false, false, false, false);
    o.disk = &disk2;
    const auto before = count_files(rig2.cache / "st");
    const auto r = pretranslate::run(o);
    check(r.failed == 0 && !r.cancelled && r.ps_variants == 2 && r.ps_translated == 2,
          "pass: every scanned PS variant translated at cube mask 0");
    check(count_files(rig2.cache / "st") == before + 2, "pass: exactly the 2 PS stage entries were added to st/");
    check(!std::filesystem::exists(rig2.cache / "tr") || count_files(rig2.cache / "tr") == 0,
          "pass: no pair translation (tr/) is produced: it needs the fetch program");
    check(count_files(rig2.cache / "msl") == 0 && r.msl_new == 0, "pass: MSL off produces no MSL");
    check(r.bytes_st > 0 && r.bytes_msl == 0, "pass: cache bytes added are reported");

    // the runtime lookup now hits both stages for the played pair (mask 0): no stage translation
    shcache::ShaderCache cache2(rig2.cache, kStamp);
    int hits2 = -1;
    const auto in = blob(0, 1, rig2.fetch, 0);
    (void)cache2.build(in.input(), shcache::content_key(in.input(), kStamp), &hits2);
    check(hits2 == 2, "runtime: VS0 + PS0 pair assembles from cached stages (0 live translates)");
    const auto in2 = blob(0, 2, rig2.fetch, 0);
    int hits3 = -1;
    (void)cache2.build(in2.input(), shcache::content_key(in2.input(), kStamp), &hits3);
    check(hits3 == 2, "runtime: VS0 + PS1 pair hits too");
    // the stage equals the translator's own output (exact content, not only the key)
    LatteStage have;
    check(disk2.load_stage(shcache::ps_stage_key(in.ps_program, kStamp, in.ps_regs, 0), have) ==
              shcache::ShaderDiskCache::Load::hit,
          "stage stored under the runtime's PS key");
    check(have.spirv == translate_pixel_stage(in.ps_program, in.ps_regs, 0).spirv, "stored PS stage = translator output");

    // state-dependent parts: nothing under another cube mask, nothing for VS1 (no signature)
    check(!disk2.has_stage(shcache::ps_stage_key(in.ps_program, kStamp, in.ps_regs, 1)),
          "no PS entry under a cube mask the dump cannot know");
    const auto vs1 = blob(3, 1, rig2.fetch, 0);
    for (const auto& sig : {rig2.fetch}) {
        const auto inputs = latte_vertex_inputs(sig, vs1.vs_regs);
        check(!disk2.has_stage(shcache::vs_stage_key(vs1.vs_program, vs1.vs_regs, shcache::vertex_signature(inputs), kStamp)),
              "no VS entry for a program without a harvested signature");
    }

    // idempotent: a second pass produces nothing new
    const auto r2 = pretranslate::run(o);
    check(r2.ps_translated == 0 && r2.bytes_st == 0 && count_files(rig2.cache / "st") == before + 2,
          "second pass: everything already there");
    (void)disk;
    (void)st_before;
}

// The MSL lookups the pipeline build performs (msl::convert_cached / convert_cached_optimized
// keys) hit for every state the fragment stage can meet.
void msl_state_variants(bool optimize, bool opt_cache) {
    Rig rig;
    shcache::ShaderDiskCache disk(rig.cache);
    auto o = rig.options(true, true, optimize, opt_cache);
    o.disk = &disk;
    const auto r = pretranslate::run(o);
    check(r.failed == 0 && r.msl_new > 0 && r.bytes_msl > 0, "msl: entries written");
    const auto n_files = count_files(rig.cache / "msl");
    check(n_files == r.msl_new, "msl: one file per distinct key");

    const auto pair = blob(0, 1, rig.fetch, 0);
    shcache::ShaderCache cache(rig.cache, kStamp);
    const auto t = cache.translate(pair.input());  // the runtime's own translation of the pair
    const uint32_t vs_n = static_cast<uint32_t>(t.vs_sampler_slots.size());
    const uint32_t ps_n = static_cast<uint32_t>(t.ps_sampler_slots.size());
    check(msl::load_cached(rig.cache, msl::cache_key(t.vertex_spirv, msl::Stage::vertex, vs_n)).has_value(),
          "msl: the vertex entry is the one the pipeline build looks up");
    size_t fragment_hits = 0;
    for (const bool has_depth : {true, false}) {
        for (const bool alpha_off : {false, true}) {
            const auto folded = msl::fold_alpha_test(t.fragment_spirv, !alpha_off, kLatteAlphaFoldSpecId);
            std::string key;
            if (optimize && opt_cache) {
                key = msl::opt_cache_key(folded, msl::Stage::fragment, ps_n, has_depth);
            } else {
                const auto spv = optimize ? spirvopt::optimize_fragment(folded) : folded;
                key = msl::cache_key(spv, msl::Stage::fragment, ps_n, msl::Backend::metal, has_depth);
            }
            fragment_hits += msl::load_cached(rig.cache, key).has_value() ? 1 : 0;
        }
    }
    check(fragment_hits == 4, "msl: fragment entries for depth target x alpha test on/off all hit");
    // the pass again: everything is cached
    const auto r2 = pretranslate::run(o);
    check(r2.msl_new == 0 && r2.msl_cached > 0 && r2.bytes_msl == 0, "msl: second pass writes nothing");
}

// The cube mask is draw state: only 0 and the masks the list recorded are produced, each under its own key.
void cube_masks() {
    Rig rig;
    shcache::ShaderDiskCache disk(rig.cache);
    auto o = rig.options(false, false, false, false);
    o.disk = &disk;
    o.cube_masks = {1, 1};  // duplicates and 0 are folded
    const auto before = count_files(rig.cache / "st");
    const auto r = pretranslate::run(o);
    check(r.masks == 2 && r.ps_variants == 2 && r.ps_translated == 4 && count_files(rig.cache / "st") == before + 4,
          "masks: 2 variants x {0, recorded mask 1} = 4 PS stages");
    const auto in = blob(0, 1, rig.fetch, 1);
    LatteStage have;
    check(disk.load_stage(shcache::ps_stage_key(in.ps_program, kStamp, in.ps_regs, 1), have) ==
              shcache::ShaderDiskCache::Load::hit,
          "masks: stage under the recorded mask");
    check(have.spirv == translate_pixel_stage(in.ps_program, in.ps_regs, 1).spirv, "masks: content = translator output for that mask");
    check(!disk.has_stage(shcache::ps_stage_key(in.ps_program, kStamp, in.ps_regs, 2)), "masks: an unrecorded mask is not produced");
    shcache::ShaderCache cache(rig.cache, kStamp);
    int hits = -1;
    (void)cache.build(in.input(), shcache::content_key(in.input(), kStamp), &hits);
    check(hits == 2, "masks: the runtime pair lookup under mask 1 finds both stages");
}

LatteStage throwing_pixel(std::span<const uint8_t>, std::span<const uint32_t>, uint32_t) {
    throw std::runtime_error("boom");
}

void failures_and_cancel() {
    Rig rig;
    shcache::ShaderDiskCache disk(rig.cache);
    auto o = rig.options(false, false, false, false);
    o.disk = &disk;
    o.stages.pixel = &throwing_pixel;
    const auto r = pretranslate::run(o);
    check(r.failed == 2 && r.ps_translated == 0, "a failing translation is counted, never stored");
    check(count_files(rig.cache / "st") == 1, "failures leave only the scan's VS stage in st/");

    Rig rig2;
    shcache::ShaderDiskCache disk2(rig2.cache);
    auto o2 = rig2.options(false, false, false, false);
    o2.disk = &disk2;
    std::atomic<bool> cancel{true};
    o2.cancel = &cancel;
    std::atomic<uint64_t> done{0}, total{0};
    o2.progress_done = &done;
    o2.progress_total = &total;
    const auto before = count_files(rig2.cache / "st");
    const auto rc = pretranslate::run(o2);
    check(rc.cancelled && rc.ps_translated == 0 && count_files(rig2.cache / "st") == before, "cancel: nothing produced");
    check(total == 3 && done == total, "progress counts every job up to its total");
}

void marker_and_card() {
    test::TempDir tmp;
    pretranslate::Options a, b;
    a.msl = true;
    b.msl = false;
    check(pretranslate::marker("scan\n", a) != pretranslate::marker("scan\n", b), "marker carries the MSL salt");
    pretranslate::Options c = a;
    c.opt_cache = true;
    check(pretranslate::marker("scan\n", a) != pretranslate::marker("scan\n", c), "marker carries the optimizer-cache salt");
    check(pretranslate::marker("x\n", a) != pretranslate::marker("y\n", a), "marker carries the scan marker");
    const auto want = pretranslate::marker("scan\n", a);
    check(pretranslate::needs_run(tmp.path(), want), "no marker: the pass runs");
    check(pretranslate::write_marker(tmp.path(), want) && !pretranslate::needs_run(tmp.path(), want),
          "marker written: a warm launch skips the pass");
    check(pretranslate::needs_run(tmp.path(), pretranslate::marker("scan\n", b)), "another salt runs again");

    progress::Overlay o;
    progress::Snapshot s;
    s.phase = progress::kPhasePretranslate;
    s.pretr_total = 8;
    s.pretr_done = 4;
    s.scan_total = 8;
    s.scan_done = 8;  // the scan finished before: its bar must not leak into this phase
    auto v = o.step(s, 1000);
    check(v.mode == progress::Mode::Card && v.phase == progress::kPhasePretranslate && v.fraction == 0.5f,
          "card: pretranslate phase shows its own counters");
    s.pretr_done = 8;
    v = o.step(s, 1016);
    check(v.fraction == 1.0f && progress::format_status(v) == "translating shaders 8/8", "card: completes, status text");
}

}  // namespace

int main() {
    exact_stage_keys();
    cube_masks();
    msl_state_variants(false, false);
    if (spirvopt::available()) {
        msl_state_variants(true, true);
        msl_state_variants(true, false);
    }
    failures_and_cancel();
    marker_and_card();
    std::printf("pretranslate_test: %d checks passed\n", g_checks);
    return 0;
}

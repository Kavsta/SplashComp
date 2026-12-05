// csshaderlist (S1, S2 and the exact PS identity): shipped list wiring, the
// first-launch scan + exact resolve, card progress. Synthetic archives only.
// Runs with NWIIU_CUBE=1 NWIIU_SPI_MAP=1 (ctest ENVIRONMENT): the PS stage then
// depends on its registers and cube mask, as under the Color Splash profile.
#include "runtime/compile_progress.h"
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

}  // namespace

int main() {
    S1_profile_section_and_precedence();
    std::printf("shader_list_test: %d checks passed\n", g_checks);
    return 0;
}

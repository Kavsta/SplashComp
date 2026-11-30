// pmharden: environment-gate parsing. Every NWIIU_* gate must treat unset /
// empty / "0" as off (legacy behaviour) and malformed numeric values must fall
// back to the legacy default instead of becoming a surprising setting.
#include "runtime/env_parse.h"
#include "runtime/gpu_stream.h"
#include "runtime/gx2_draw_prep.h"
#include "runtime/gx2_mrt.h"
#include "runtime/gx2_raster_state.h"
#include "runtime/gx2_rt_mip.h"
#include "runtime/gx2_scan_convert.h"
#include "runtime/gx2_state_regs.h"
#include "runtime/pad_script.h"
#include "runtime/scan_async.h"
#include "runtime/target_dump.h"
#include "test_support.h"

#include <limits>
#include <string>

namespace {
using namespace nwii::runtime;

void test_flag_gates_default_off() {
    using Gate = bool (*)(const char*);
    const Gate gates[] = {envparse::flag, mrt_active_enabled, vtx_int_enabled, tex_r16_enabled,
                          rt_mip_enabled, state_regs_enabled, raster_state_enabled,
                          scan_srgb_enabled, scan_async_enabled,
                          drawprep::instance_fetch_enabled, drawprep::instancing_enabled};
    for (Gate g : gates) {
        test::require(!g(nullptr) && !g("") && !g("0") && !g("00") && !g("0x1"),
                      "unset / empty / leading 0 = gate off");
        test::require(g("1") && g("2") && g("yes") && g("on"), "other first characters = gate on");
    }
    test::require(stream::parse_batch_mode(nullptr) == 0 && stream::parse_batch_mode("") == 0 &&
                      stream::parse_batch_mode("0") == 0,
                  "GPU_BATCH off values");
    test::require(stream::parse_batch_mode("1") == 1 && stream::parse_batch_mode("2") == 2 &&
                      stream::parse_batch_mode("3") == 1 && stream::parse_batch_mode("yes") == 1 &&
                      stream::parse_batch_mode("20") == 2,
                  "GPU_BATCH modes");
}

void test_count_at_least_batch_flush() {
    constexpr size_t kLegacy = 2048;
    const auto f = [](const char* t) { return envparse::count_at_least(t, 8, kLegacy); };
    test::require(f(nullptr) == kLegacy && f("") == kLegacy, "unset/empty = legacy");
    test::require(f("128") == 128 && f("8") == 8 && f("4096") == 4096, "valid values");
    test::require(f("7") == kLegacy && f("0") == kLegacy, "below the minimum = legacy");
    test::require(f("-1") == kLegacy && f("-128") == kLegacy && f("+128") == kLegacy,
                  "signed values are rejected (strtoull would wrap -1 to 2^64-1)");
    test::require(f("128abc") == kLegacy && f("12 8") == kLegacy && f(" 128") == kLegacy && f("128 ") == kLegacy,
                  "trailing junk / spaces = legacy");
    test::require(f("abc") == kLegacy && f("0x80") == kLegacy && f("1e3") == kLegacy, "non-decimal = legacy");
    test::require(f("99999999999999999999999") == kLegacy && f("4294967296") == kLegacy,
                  "overflow = legacy");
    test::require(f("4294967295") == 4294967295ull, "UINT32_MAX accepted");
}

void test_hex_mask() {
    using envparse::hex_mask;
    // COMP_REPLICATE: mask 3, off by default
    test::require(hex_mask(nullptr, 3, 0) == 0 && hex_mask("", 3, 0) == 0, "unset = fallback");
    test::require(hex_mask("1", 3, 0) == 1 && hex_mask("3", 3, 0) == 3 && hex_mask("0x3", 3, 0) == 3 &&
                      hex_mask("0X1", 3, 0) == 1,
                  "valid masks");
    test::require(hex_mask("f", 3, 0) == 3 && hex_mask("ff", 3, 0) == 3 && hex_mask("4", 3, 0) == 0,
                  "bits outside the mask are dropped");
    test::require(hex_mask("zz", 3, 0) == 0 && hex_mask("-1", 3, 0) == 0 && hex_mask("1g", 3, 0) == 0 &&
                      hex_mask("0x", 3, 0) == 0 && hex_mask(" 1", 3, 0) == 0,
                  "malformed = fallback");
    test::require(hex_mask("fffffffffffffffffff", 3, 0) == 0, "overflow = fallback");
    // MUL_NONIEEE_OPS: mask 7, default 7 (all op classes)
    test::require(hex_mask(nullptr, 7, 7) == 7 && hex_mask("junk", 7, 7) == 7 && hex_mask("-2", 7, 7) == 7,
                  "malformed op mask keeps all op classes (not silently none)");
    test::require(hex_mask("0", 7, 7) == 0 && hex_mask("5", 7, 7) == 5 && hex_mask("f", 7, 7) == 7,
                  "explicit masks honoured");
}

void test_translation_cap_edges() {
    using drawprep::parse_translation_cap;
    // "-1" used to wrap through strtoull to SIZE_MAX = an unbounded memo
    test::require(parse_translation_cap("-1") == 512 && parse_translation_cap("-8192") == 512, "negative = legacy");
    test::require(parse_translation_cap("99999999999999999999999") == 512, "overflow = legacy");
    test::require(parse_translation_cap("18446744073709551615") == 512, "SIZE_MAX-like value = legacy");
    test::require(parse_translation_cap(" 8192") == 512 && parse_translation_cap("+8192") == 512, "space / sign = legacy");
    test::require(parse_translation_cap("511") == 512 && parse_translation_cap("512") == 512 &&
                      parse_translation_cap("513") == 513 && parse_translation_cap("8192") == 8192,
                  "minimum is the legacy cap");
    test::require(parse_translation_cap("100", 64) == 100 && parse_translation_cap("10", 64) == 64, "custom legacy floor");
}

void test_target_dump_env_garbage() {
    test::require(parse_exit_swap(nullptr) == 0 && parse_exit_swap("") == 0 && parse_exit_swap("x") == 0 &&
                      parse_exit_swap("12x") == 0 && parse_exit_swap("12") == 12,
                  "EXIT_SWAP garbage = off");
    test::require(!parse_target_dump_spec(nullptr) && !parse_target_dump_spec("") && !parse_target_dump_spec("abc"),
                  "TARGET_DUMP garbage rejected");
    test::require(!parse_target_dump_list("600,,700") && !parse_target_dump_list(",") && !parse_target_dump_list("600,x"),
                  "TARGET_DUMP list with an empty/garbage item rejected whole");
    test::require(!parse_probe_points("") && !parse_probe_points("1") && !parse_probe_points("1,") &&
                      !parse_probe_points("1,2;") && !parse_probe_points("1,2,3") && !parse_probe_points("a,b") &&
                      !parse_probe_points("1,2;x"),
                  "TARGET_PROBE garbage rejected");
    const auto ok = parse_probe_points("1,2;30,40");
    test::require(ok && ok->size() == 2 && (*ok)[1] == ProbePoint{30, 40}, "TARGET_PROBE valid list");
}

void test_pad_script_stick_tokens_and_garbage() {
    PadScript p;
    test::require(p.add_line("10 LSU+RSR 5\n"), "stick tokens parse");
    float lx, ly, rx, ry;
    PadScript::sticks(p.mask(12), lx, ly, rx, ry);
    test::require(lx == 0.f && ly == 1.f && rx == 1.f && ry == 0.f, "LSU+RSR");
    test::require(p.buttons(12) == 0, "stick bits never reach the VPAD button word");
    test::require(p.add_line("20 LSU+LSD+RSL+RSR 3\n"), "opposing sticks parse");
    PadScript::sticks(p.mask(21), lx, ly, rx, ry);
    test::require(lx == 0.f && ly == 0.f && rx == 0.f && ry == 0.f, "opposite deflections cancel");
    test::require(p.add_line("30 RSD+RSL 2\n"), "right stick down/left");
    PadScript::sticks(p.mask(30), lx, ly, rx, ry);
    test::require(rx == -1.f && ry == -1.f && lx == 0.f && ly == 0.f, "RSD+RSL");
    PadScript::sticks(p.mask(32), lx, ly, rx, ry);
    test::require(rx == 0.f && ry == 0.f, "released after the frame count");
    PadScript q;
    test::require(!q.add_line("") && !q.add_line("\n") && !q.add_line("# 10 A 3\n") && !q.add_line("garbage\n"),
                  "comments / garbage lines are ignored");
    q.add_line("5 NOPE+A 2\n");  // unknown token is skipped, known ones kept
    test::require(q.buttons(5) == 0x8000, "unknown token ignored, A kept");
    q.add_line("7 lsu 2\n");  // names are case-sensitive
    PadScript::sticks(q.mask(7), lx, ly, rx, ry);
    test::require(ly == 0.f, "lowercase stick token is not recognised");
}
}  // namespace

int main() {
    test_flag_gates_default_off();
    test_count_at_least_batch_flush();
    test_hex_mask();
    test_translation_cap_edges();
    test_target_dump_env_garbage();
    test_pad_script_stick_tokens_and_garbage();
    return 0;
}

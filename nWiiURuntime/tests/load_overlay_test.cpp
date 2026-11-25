#include "runtime/load_overlay.h"
#include "test_support.h"

#include <map>
#include <string>

namespace {
using namespace nwii::runtime::loadscreen;

Config make(bool on = true) {
    Config c;
    c.enabled = on;
    return c;
}

SwapEvidence good(uint64_t t) { return {t, 0, 0, true}; }
SwapEvidence bad_fallback(uint64_t t, uint32_t n = 3) { return {t, n, 0, true}; }

void test_off_never_shows() {
    Detector d(make(false));
    for (uint64_t t = 1000; t < 1100; t += 10) {
        test::require(!d.step(bad_fallback(t)).show, "disabled detector never shows");
    }
    test::require(d.episodes() == 0, "no episodes when disabled");
}

void test_clean_frames_never_show() {
    Detector d(make());
    for (uint64_t t = 1000; t < 3000; t += 16) {
        test::require(!d.step(good(t)).show, "clean swaps stay hidden");
    }
    test::require(d.episodes() == 0, "no episode on clean run");
}

void test_fallback_draws_cover_at_once() {
    Detector d(make());
    d.step(good(1000));
    const auto v = d.step(bad_fallback(1016, 1));
    test::require(v.show && v.alpha == 1.0f && v.reason == Reason::Fallback,
                  "one fallback draw covers the frame at once");
    test::require(d.episodes() == 1, "one episode");
}

void test_skipped_draws_cover() {
    Detector d(make());
    const auto v = d.step({1000, 0, 5, true});
    test::require(v.show && v.reason == Reason::Skipped, "pending shaders cover the frame");
}

void test_unpatched_dl_binds_cover() {
    Detector d(make());
    d.step(good(1000));
    SwapEvidence e{1016, 0, 0, true};
    e.unpatched_binds = 12;
    const auto v = d.step(e);
    test::require(v.show && v.reason == Reason::Unpatched, "unpatched display-list binds cover the frame");
    test::require(std::string(reason_name(v.reason)) == "dl-shaders-unpatched", "reason name");
    Config c = make();
    c.unpatched_binds = 0;
    Detector off(c);
    test::require(!off.step(e).show, "class can be disabled");
    test::require(unpatched_binds().load() == 0, "global counter starts at 0");
}

void test_threshold_zero_ignores_class() {
    Config c = make();
    c.fallback_draws = 0;
    c.skipped_draws = 0;
    c.no_scan_swaps = 0;
    c.unpatched_binds = 0;
    c.stall_ms = 0;
    Detector d(c);
    test::require(!d.step({1000, 9, 9, false}).show, "class thresholds of 0 ignore all evidence");
    test::require(!d.step({9000, 9, 9, false}).show, "also ignores a long gap");
}

void test_no_scan_needs_streak() {
    Detector d(make());
    d.step(good(1000));
    test::require(!d.step({1016, 0, 0, false}).show, "1st swap without TV copy: hidden");
    test::require(!d.step({1032, 0, 0, false}).show, "2nd: hidden");
    const auto v = d.step({1048, 0, 0, false});
    test::require(v.show && v.reason == Reason::NoScan, "3rd in a row covers");
    // a copied swap resets the streak
    Detector e(make());
    e.step({1000, 0, 0, false});
    e.step({1016, 0, 0, false});
    e.step(good(1032));
    test::require(!e.step({1048, 0, 0, false}).show, "streak restarts after a TV copy");
}

void test_stall_arms_card() {
    Detector d(make());
    d.step(good(1000));
    test::require(!d.step(good(1100)).show, "100 ms gap is not a stall");
    const auto v = d.step(good(1100 + 1500));
    test::require(v.show && v.reason == Reason::Stall, "gap >= stall_ms covers the frame after");
}

void test_hold_and_hysteresis() {
    Detector d(make());
    d.step(bad_fallback(1000));
    // clean swaps right away do not leave before hold_ms (500) and exit_good (3)
    test::require(d.step(good(1016)).show, "still shown 16 ms in");
    test::require(d.step(good(1032)).show, "still shown (2 good)");
    test::require(d.step(good(1048)).show, "still shown (3 good but < hold_ms)");
    // after hold_ms a clean swap leaves and the fade starts
    const auto v = d.step(good(1600));
    test::require(v.show && v.alpha > 0.99f && v.alpha <= 1.0f, "first clean swap after hold: fade starts at 1");
    // bad evidence during the stretch resets the clean streak
    Detector e(make());
    e.step(bad_fallback(1000));
    e.step(good(1100));
    e.step(good(1200));
    e.step(bad_fallback(1300));  // streak reset
    test::require(e.step(good(1700)).show, "needs 3 fresh clean swaps after a bad one");
    test::require(e.episodes() == 1, "still one episode");
}

void test_fade_out_then_hidden() {
    Detector d(make());
    d.step(bad_fallback(1000));
    for (uint64_t t = 1016; t < 1700; t += 16) {
        d.step(good(t));
    }
    // card left at some t0; alpha decays to 0 over fade_ms (200)
    Detector e(make());
    e.step(bad_fallback(1000));
    e.step(good(1600));
    e.step(good(1610));
    const auto left = e.step(good(1620));  // exit_good reached, hold passed
    test::require(left.show && left.alpha > 0.9f, "fade starts opaque");
    const auto mid = e.step(good(1720));
    test::require(mid.show && mid.alpha > 0.3f && mid.alpha < 0.7f, "mid fade is half transparent");
    const auto end = e.step(good(1900));
    test::require(!end.show, "hidden once the fade is over");
    // a new bad frame during the fade snaps back to opaque
    Detector f(make());
    f.step(bad_fallback(1000));
    f.step(good(1600));
    f.step(good(1610));
    f.step(good(1620));
    const auto again = f.step(bad_fallback(1650));
    test::require(again.show && again.alpha == 1.0f, "relapse during fade is opaque again");
    test::require(f.episodes() == 2, "relapse after leaving counts as a new episode");
}

void test_shown_ms_and_counts() {
    Detector d(make());
    d.step(bad_fallback(1000));
    const auto v = d.step(bad_fallback(1250));
    test::require(v.shown_ms == 250, "shown_ms counts from the first covered swap");
    test::require(v.swaps_hidden == 2 && d.covered_swaps() == 2, "covered swap counters");
}

void test_env_parse() {
    std::map<std::string, std::string> env;
    auto get = [&](const char* k) -> const char* {
        auto it = env.find(k);
        return it == env.end() ? nullptr : it->second.c_str();
    };
    test::require(!config_from_env(get).enabled, "default off");
    env["NWIIU_LOAD_OVERLAY"] = "1";
    test::require(config_from_env(get).enabled, "=1 on");
    env["NWIIU_LOAD_OVERLAY"] = "0";
    test::require(!config_from_env(get).enabled, "=0 off");
    env["NWIIU_LOAD_OVERLAY"] = "1";
    env["NWIIU_LOAD_OVERLAY_FALLBACK"] = "4";
    env["NWIIU_LOAD_OVERLAY_HOLD_MS"] = "250";
    env["NWIIU_LOAD_OVERLAY_GOOD"] = "5";
    env["NWIIU_LOAD_OVERLAY_STALL_MS"] = "0";
    auto c = config_from_env(get);
    test::require(c.fallback_draws == 4 && c.hold_ms == 250 && c.exit_good == 5 && c.stall_ms == 0,
                  "numeric overrides parse");
    // malformed values keep the defaults
    env["NWIIU_LOAD_OVERLAY_FALLBACK"] = "-1";
    env["NWIIU_LOAD_OVERLAY_HOLD_MS"] = "12abc";
    env["NWIIU_LOAD_OVERLAY_GOOD"] = "0";
    env["NWIIU_LOAD_OVERLAY_SKIPPED"] = "99999999999999999999999";
    c = config_from_env(get);
    test::require(c.fallback_draws == 1, "negative keeps default");
    test::require(c.hold_ms == 500, "trailing junk keeps default");
    test::require(c.exit_good == 1, "GOOD=0 clamps to 1");
    test::require(c.skipped_draws == 1, "overflow keeps default");
}
}  // namespace

int main() {
    test_off_never_shows();
    test_clean_frames_never_show();
    test_fallback_draws_cover_at_once();
    test_skipped_draws_cover();
    test_unpatched_dl_binds_cover();
    test_threshold_zero_ignores_class();
    test_no_scan_needs_streak();
    test_stall_arms_card();
    test_hold_and_hysteresis();
    test_fade_out_then_hidden();
    test_shown_ms_and_counts();
    test_env_parse();
    return 0;
}

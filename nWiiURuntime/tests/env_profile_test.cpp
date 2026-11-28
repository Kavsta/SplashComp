#include "runtime/env_profile.h"
#include "test_support.h"

#include <map>
#include <string>

namespace {
using namespace nwii::runtime::envprofile;

struct Env {
    std::map<std::string, std::string> m;
    const char* get(const char* k) const {
        auto it = m.find(k);
        return it == m.end() ? nullptr : it->second.c_str();
    }
    void set(const char* k, const char* v) { m[k] = v; }
};

bool has(const Vars& v, const char* k, const char* val) {
    for (const auto& [a, b] : v) {
        if (a == k && b == val) {
            return true;
        }
    }
    return false;
}

void test_unknown_and_empty() {
    Env e;
    auto g = [&](const char* k) { return e.get(k); };
    auto s = [&](const char* k, const char* v) { e.set(k, v); };
    test::require(apply(nullptr, g, s) == 0 && e.m.empty(), "null profile does nothing");
    test::require(apply("", g, s) == 0 && e.m.empty(), "empty profile does nothing");
    test::require(apply("zelda", g, s) == 0 && e.m.empty(), "unknown profile does nothing");
    test::require(profile_vars("Color-Splash").empty(), "names are case sensitive");
}

void test_color_splash() {
    const auto v = profile_vars("color-splash");
    test::require(has(v, "NWIIU_DL_PATCH_SHADERS", "1"), "DL_PATCH_SHADERS is in the set (the UI fix)");
    test::require(has(v, "NWIIU_POS_INVARIANT", "2"), "POS_INVARIANT=2");
    test::require(!has(v, "NWIIU_GMEM_FAST", "1"), "no speed gates in the plain profile");
    const auto f = profile_vars("color-splash-fast");
    test::require(f.size() > v.size() && has(f, "NWIIU_GMEM_FAST", "1") &&
                      has(f, "NWIIU_GPU_BATCH", "2") && has(f, "NWIIU_DL_PATCH_SHADERS", "1"),
                  "fast = plain + speed set");
    // no duplicates
    for (size_t i = 0; i < f.size(); ++i) {
        for (size_t j = i + 1; j < f.size(); ++j) {
            test::require(f[i].first != f[j].first, "no duplicate variable");
        }
    }
}

// 30 fps pacing is part of every game profile; an explicit NWIIU_SWAP_PACE=0
// (uncapped benchmarking) still wins because apply() never overrides.
void test_swap_pace() {
    for (const char* name : {"color-splash", "color-splash-fast", "wwhd", "wwhd-fast"}) {
        test::require(has(profile_vars(name), "NWIIU_SWAP_PACE", "1"),
                      "profile enables NWIIU_SWAP_PACE");
    }
    Env e;
    e.set("NWIIU_SWAP_PACE", "0");
    auto g = [&](const char* k) { return e.get(k); };
    auto s = [&](const char* k, const char* v) { e.set(k, v); };
    apply("color-splash-fast", g, s);
    test::require(std::string(e.get("NWIIU_SWAP_PACE")) == "0",
                  "explicit NWIIU_SWAP_PACE=0 is not overridden");
}

// Paced Color Splash blocks the guest thread in GX2WaitForVsync (a host-only
// wait plus yield starved lower-priority loader threads: boot hang on b2).
// WWHD keeps the old behaviour until it is measured there.
void test_pace_vsync_sleep() {
    for (const char* name : {"color-splash", "color-splash-fast"}) {
        test::require(has(profile_vars(name), "NWIIU_PACE_VSYNC_SLEEP", "1"),
                      "color-splash profiles enable NWIIU_PACE_VSYNC_SLEEP");
    }
    for (const char* name : {"wwhd", "wwhd-fast"}) {
        test::require(!has(profile_vars(name), "NWIIU_PACE_VSYNC_SLEEP", "1"),
                      "wwhd profiles leave NWIIU_PACE_VSYNC_SLEEP off");
    }
}

// Color Splash depth pre-pass + LEQUAL alpha-tested colour pass: explicit depth
// for discarding pixel shaders (black characters otherwise). WWHD unmeasured.
void test_discard_fragdepth() {
    for (const char* name : {"color-splash", "color-splash-fast"}) {
        test::require(has(profile_vars(name), "NWIIU_DISCARD_FRAGDEPTH", "1"),
                      "color-splash profiles enable NWIIU_DISCARD_FRAGDEPTH");
        test::require(has(profile_vars(name), "NWIIU_GPU_BACKEND", "metal"),
                      "color-splash profiles select the direct Metal backend");
        test::require(has(profile_vars(name), "NWIIU_DISCARD_FRAGDEPTH_PS", "d0ca8833446d8862"),
                      "color-splash profiles restrict the depth write to the character PS");
    }
    for (const char* name : {"wwhd", "wwhd-fast"}) {
        test::require(!has(profile_vars(name), "NWIIU_DISCARD_FRAGDEPTH", "1"),
                      "wwhd profiles leave NWIIU_DISCARD_FRAGDEPTH off");
        test::require(!has(profile_vars(name), "NWIIU_GPU_BACKEND", "metal"),
                      "wwhd profiles keep the default backend");
        test::require(!has(profile_vars(name), "NWIIU_DISCARD_FRAGDEPTH_PS", "d0ca8833446d8862"),
                      "wwhd profiles have no PS list");
    }
}

void test_wwhd() {
    const auto v = profile_vars("wwhd");
    test::require(has(v, "NWIIU_POS_INVARIANT", "1"), "wwhd: POS_INVARIANT=1 (required)");
    test::require(has(v, "NWIIU_IDLE_SKIP", "1") && has(v, "NWIIU_SWKBD", "1") &&
                      has(v, "NWIIU_GPU_BATCH", "2"),
                  "wwhd: idle skip, swkbd, batch");
    test::require(!has(v, "NWIIU_DL_PATCH_SHADERS", "1"), "wwhd: no Color Splash DL shader gate");
    test::require(!has(v, "NWIIU_GMEM_FAST", "1"), "wwhd: no speed gates in the plain profile");
    const auto f = profile_vars("wwhd-fast");
    test::require(f.size() > v.size() && has(f, "NWIIU_GMEM_FAST", "1") &&
                      has(f, "NWIIU_TRANSLATION_CAP", "8192") &&
                      has(f, "NWIIU_BATCH_FLUSH", "128") && has(f, "NWIIU_POS_INVARIANT", "1"),
                  "wwhd-fast = plain + speed set");
    for (size_t i = 0; i < f.size(); ++i) {
        for (size_t j = i + 1; j < f.size(); ++j) {
            test::require(f[i].first != f[j].first, "wwhd-fast: no duplicate variable");
        }
    }
    test::require(profile_vars("wwhd-slow").empty(), "unknown wwhd variant does nothing");
    const auto cf = profile_vars("color-splash-fast");
    test::require(has(cf, "NWIIU_GMEM_FAST", "1"), "color-splash-fast keeps GMEM_FAST");
}

void test_user_values_win() {
    Env e;
    e.m["NWIIU_DL_PATCH_SHADERS"] = "0";
    e.m["NWIIU_POS_INVARIANT"] = "1";
    auto g = [&](const char* k) { return e.get(k); };
    auto s = [&](const char* k, const char* v) { e.set(k, v); };
    const size_t n = apply("color-splash", g, s);
    test::require(n == profile_vars("color-splash").size() - 2, "two preset vars skipped");
    test::require(e.m["NWIIU_DL_PATCH_SHADERS"] == "0" && e.m["NWIIU_POS_INVARIANT"] == "1",
                  "explicit values are kept");
    test::require(e.m["NWIIU_TEX_SRGB"] == "1", "others set");
    test::require(apply("color-splash", g, s) == 0, "second apply is a no-op");
}
}  // namespace

int main() {
    test_unknown_and_empty();
    test_color_splash();
    test_wwhd();
    test_swap_pace();
    test_pace_vsync_sleep();
    test_discard_fragdepth();
    test_user_values_win();
    return 0;
}

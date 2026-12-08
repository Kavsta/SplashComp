#include "runtime/block_chain_env.h"
#include "runtime/env_profile.h"
#include "runtime/env_parse.h"
#include "runtime/gpu_stream.h"
#include "runtime/latte_shader.h"
#include "runtime/msl_convert.h"
#include "test_support.h"

#include <cstdlib>

#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <unistd.h>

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
    test::require(!has(v, "NWIIU_HLE_LZ11", "1"), "no LZ11 hook in the plain profile");
    const auto f = profile_vars("color-splash-fast");
    test::require(f.size() > v.size() && has(f, "NWIIU_GMEM_FAST", "1") &&
                      has(f, "NWIIU_GPU_BATCH", "2") && has(f, "NWIIU_DL_PATCH_SHADERS", "1"),
                  "fast = plain + speed set");
    test::require(has(f, "NWIIU_HLE_LZ11", "1"),
                  "fast installs the profile's native LZ11 loop hook");
    for (const char* name : {"wwhd", "wwhd-fast"}) {
        test::require(!has(profile_vars(name), "NWIIU_HLE_LZ11", "1"),
                      "WWHD profiles do not set the LZ11 gate");
    }
    test::require(has(f, "NWIIU_MSL_STATIC_VS_REGS", "1") &&
                      !has(v, "NWIIU_MSL_STATIC_VS_REGS", "1"),
                  "only fast Color Splash enables the validated vertex specialization (it runs before the scalar rewrite)");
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
        test::require(has(profile_vars(name), "NWIIU_INSTANCE_FETCH", "1"),
                      "color-splash profiles read instance-rate inputs per instance");
        test::require(has(profile_vars(name), "NWIIU_GPU_BACKEND", "metal"),
                      "color-splash profiles select the direct Metal backend");
        test::require(has(profile_vars(name), "NWIIU_DISCARD_FRAGDEPTH_PS", "d0ca8833446d8862"),
                      "color-splash profiles restrict the depth write to the character PS");
    }
    for (const char* name : {"wwhd", "wwhd-fast"}) {
        test::require(!has(profile_vars(name), "NWIIU_DISCARD_FRAGDEPTH", "1"),
                      "wwhd profiles leave NWIIU_DISCARD_FRAGDEPTH off");
        test::require(!has(profile_vars(name), "NWIIU_INSTANCE_FETCH", "1"),
                      "wwhd profiles leave NWIIU_INSTANCE_FETCH off (unmeasured)");
        test::require(!has(profile_vars(name), "NWIIU_GPU_BACKEND", "metal"),
                      "wwhd profiles keep the default backend");
        test::require(!has(profile_vars(name), "NWIIU_DISCARD_FRAGDEPTH_PS", "d0ca8833446d8862"),
                      "wwhd profiles have no PS list");
    }
}

// NWIIU_ALPHA_FOLD=1 in the color-splash profiles (USER 2026-11-28); the value
// the profile exports must switch the latte gate on, and wwhd stays off.
void test_alpha_fold() {
    for (const char* name : {"color-splash", "color-splash-fast"}) {
        test::require(has(profile_vars(name), "NWIIU_ALPHA_FOLD", "1"),
                      "color-splash profiles enable NWIIU_ALPHA_FOLD");
    }
    for (const char* name : {"wwhd", "wwhd-fast"}) {
        for (const auto& [k, val] : profile_vars(name)) {
            test::require(k != "NWIIU_ALPHA_FOLD", "wwhd profiles leave NWIIU_ALPHA_FOLD unset");
        }
    }
    // Real process env: apply the profile, then the gate reads it (first read
    // of the cached getenv happens here, after the setenv).
    ::unsetenv("NWIIU_ALPHA_FOLD");
    apply("color-splash-fast", [](const char* k) { return std::getenv(k); },
          [](const char* k, const char* v) { ::setenv(k, v, 1); });
    test::require(nwii::runtime::latte_alpha_fold_enabled(),
                  "profile value of NWIIU_ALPHA_FOLD turns the latte gate on");
}

// pm-mfx: MetalFX 2x is the color-splash default present; wwhd unchanged.
void test_metalfx_default() {
    for (const char* name : {"color-splash", "color-splash-fast"}) {
        test::require(has(profile_vars(name), "NWIIU_UPSCALE", "metalfx") &&
                          has(profile_vars(name), "NWIIU_UPSCALE_SCALE", "2"),
                      "color-splash profiles default to MetalFX 2x");
        test::require(has(profile_vars(name), "NWIIU_UPSCALE_ZEROCOPY", "1") &&
                          has(profile_vars(name), "NWIIU_UPSCALE_SHARPEN", "0.3"),
                      "color-splash profiles: zero-copy present + sharpen 0.3");
        Env z;
        z.set("NWIIU_UPSCALE_ZEROCOPY", "0");
        z.set("NWIIU_UPSCALE_SHARPEN", "0");
        apply(name, [&](const char* k) { return z.get(k); },
              [&](const char* k, const char* v) { z.set(k, v); });
        test::require(std::string(z.get("NWIIU_UPSCALE_ZEROCOPY")) == "0" &&
                          std::string(z.get("NWIIU_UPSCALE_SHARPEN")) == "0",
                      "user can turn zero-copy / sharpen off");
        for (const auto& [k, val] : profile_vars(name)) {
            test::require(k != "NWIIU_RES_SCALE", "native RES_SCALE stays opt-in");
        }
        Env e;
        e.set("NWIIU_UPSCALE", "off");
        apply(name, [&](const char* k) { return e.get(k); },
              [&](const char* k, const char* v) { e.set(k, v); });
        test::require(std::string(e.get("NWIIU_UPSCALE")) == "off", "user can switch MetalFX off");
    }
    for (const char* name : {"wwhd", "wwhd-fast"}) {
        for (const auto& [k, val] : profile_vars(name)) {
            test::require(k.rfind("NWIIU_UPSCALE", 0) != 0, "wwhd profiles: no upscale default yet");
        }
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

// pmspike: scene-load spike gates in color-splash-fast only.
void test_spike_gates() {
    // pmspike2: NWIIU_MEMCPY_FAST was neutral in the A/B and stays opt-in.
    for (const char* name : {"color-splash", "color-splash-fast", "wwhd", "wwhd-fast"}) {
        for (const auto& [key, val] : profile_vars(name)) {
            test::require(key != "NWIIU_MEMCPY_FAST", "no profile sets NWIIU_MEMCPY_FAST");
        }
    }
    for (const char* k : {"NWIIU_TEX_FAST_DECODE", "NWIIU_SHADER_CONTENT_MEMO", "NWIIU_PREP_DRAW",
                          "NWIIU_H264_PREWARM", "NWIIU_TEX_COMP_FAST",
                          "NWIIU_RESIDENT_GEOMETRY"}) {
        test::require(has(profile_vars("color-splash-fast"), k, "1"),
                      "color-splash-fast enables the pmspike gates");
        for (const char* name : {"color-splash", "wwhd", "wwhd-fast"}) {
            for (const auto& [key, val] : profile_vars(name)) {
                test::require(key != k, "other profiles leave the pmspike gates unset");
            }
        }
    }
}

// csperf 12-03: USER-approved present-path rows, color-splash-fast only, env-overridable.
void test_csperf_present_rows() {
    test::require(has(profile_vars("color-splash-fast"), "NWIIU_UPSCALE_DEFER", "1"),
                  "color-splash-fast sets NWIIU_UPSCALE_DEFER=1");
    test::require(has(profile_vars("color-splash-fast"), "NWIIU_VSYNC_GRACE_US", "4000"),
                  "color-splash-fast sets NWIIU_VSYNC_GRACE_US=4000");
    for (const char* name : {"color-splash", "wwhd", "wwhd-fast"}) {
        for (const auto& [key, val] : profile_vars(name)) {
            test::require(key != "NWIIU_UPSCALE_DEFER" && key != "NWIIU_VSYNC_GRACE_US",
                          "other profiles leave the present rows unset");
        }
    }
    Env e;
    e.set("NWIIU_UPSCALE_DEFER", "0");
    apply("color-splash-fast", [&](const char* k) { return e.get(k); },
          [&](const char* k, const char* v) { e.set(k, v); });
    test::require(std::string(e.get("NWIIU_UPSCALE_DEFER")) == "0",
                  "explicit env value overrides the DEFER row");
    test::require(std::string(e.get("NWIIU_VSYNC_GRACE_US")) == "4000",
                  "grace row applied when unset");
}

// cspresent 12-04, USER-approved 12-05: staged texture upload batch, fast only.
void test_tex_upload_batch_row() {
    test::require(has(profile_vars("color-splash-fast"), "NWIIU_TEX_UPLOAD_BATCH", "1"),
                  "color-splash-fast sets NWIIU_TEX_UPLOAD_BATCH=1");
    for (const char* name : {"color-splash", "wwhd", "wwhd-fast"}) {
        for (const auto& [key, val] : profile_vars(name)) {
            test::require(key != "NWIIU_TEX_UPLOAD_BATCH",
                          "other profiles leave TEX_UPLOAD_BATCH unset");
        }
    }
    Env e;
    e.set("NWIIU_TEX_UPLOAD_BATCH", "0");
    apply("color-splash-fast", [&](const char* k) { return e.get(k); },
          [&](const char* k, const char* v) { e.set(k, v); });
    test::require(std::string(e.get("NWIIU_TEX_UPLOAD_BATCH")) == "0",
                  "explicit env value overrides the batch row");
}

// cscombo / cscombo3 12-05 (USER go 12-05): combined main-thread stack, fast only.
void test_combo_rows() {
    const std::pair<const char*, const char*> rows[] = {
        {"NWIIU_RENDER_THREAD", "1"},        {"NWIIU_RENDER_THREAD_RING", "2048"},
        {"NWIIU_RENDER_THREAD_SURF_ASYNC", "2"}, {"NWIIU_RENDER_THREAD_SNAP", "2"},
        {"NWIIU_NATIVE_CHAIN", "2"},         {"NWIIU_BLOCK_CHAIN", "1"},
        {"NWIIU_GX2_LEAN", "1"}};
    for (const auto& [k, val] : rows) {
        test::require(has(profile_vars("color-splash-fast"), k, val),
                      "color-splash-fast sets the combo row");
    }
    for (const char* name : {"color-splash", "wwhd", "wwhd-fast"}) {
        for (const auto& [key, val] : profile_vars(name)) {
            for (const auto& [k, v] : rows) {
                test::require(key != k, "other profiles leave the combo rows unset");
            }
        }
    }
    // csc3pair: GPU_INPUT / SCAN_COPY_FAST are fast-profile rows, and only there.
    test::require(has(profile_vars("color-splash-fast"), "NWIIU_UPSCALE_GPU_INPUT", "1") &&
                      has(profile_vars("color-splash-fast"), "NWIIU_SCAN_COPY_FAST", "1"),
                  "color-splash-fast sets GPU_INPUT / SCAN_COPY_FAST");
    for (const char* name : {"color-splash", "wwhd", "wwhd-fast"}) {
        for (const auto& [key, val] : profile_vars(name)) {
            test::require(key != "NWIIU_UPSCALE_GPU_INPUT" && key != "NWIIU_SCAN_COPY_FAST",
                          "other profiles leave GPU_INPUT / SCAN_COPY_FAST unset");
        }
    }
    // csshaderlist: the shipped shader list rows are fast-profile rows, and only there.
    test::require(has(profile_vars("color-splash-fast"), "NWIIU_SHADER_LIST", "1") &&
                      has(profile_vars("color-splash-fast"), "NWIIU_SHADER_OPT_CACHE", "1"),
                  "color-splash-fast sets SHADER_LIST / SHADER_OPT_CACHE");
    test::require(has(profile_vars("color-splash-fast"), "NWIIU_SHADER_PREWARM_THREADS", "auto"),
                  "color-splash-fast prewarms with every core (auto)");
    test::require(has(profile_vars("color-splash-fast"), "NWIIU_SHADER_PREWARM_PRIORITY", "auto"),
                  "color-splash-fast builds the resume room first (tiered prewarm auto)");
    for (const char* name : {"color-splash", "wwhd", "wwhd-fast"}) {
        for (const auto& [key, val] : profile_vars(name)) {
            test::require(key != "NWIIU_SHADER_PREWARM_PRIORITY",
                          "other profiles keep the ordinary full card");
        }
    }
    for (const char* name : {"color-splash", "wwhd", "wwhd-fast"}) {
        for (const auto& [key, val] : profile_vars(name)) {
            test::require(key != "NWIIU_SHADER_PREWARM_THREADS",
                          "other profiles keep the default prewarm thread count");
        }
    }
    for (const char* name : {"color-splash", "wwhd", "wwhd-fast"}) {
        for (const auto& [key, val] : profile_vars(name)) {
            test::require(key != "NWIIU_SHADER_LIST" && key != "NWIIU_SHADER_OPT_CACHE",
                          "other profiles leave SHADER_LIST / SHADER_OPT_CACHE unset");
        }
    }
    // regall: the scalar-register rewrite is a fast-profile row only.
    test::require(has(profile_vars("color-splash-fast"), "NWIIU_MSL_SCALAR_REGS", "1"),
                  "color-splash-fast sets MSL_SCALAR_REGS");
    for (const char* name : {"color-splash", "wwhd", "wwhd-fast"}) {
        for (const auto& [key, val] : profile_vars(name)) {
            test::require(key != "NWIIU_MSL_SCALAR_REGS",
                          "other profiles keep the MSL_SCALAR_REGS code default");
        }
    }
    {
        Env off;
        off.set("NWIIU_MSL_SCALAR_REGS", "0");
        apply("color-splash-fast", [&](const char* k) { return off.get(k); },
              [&](const char* k, const char* v) { off.set(k, v); });
        test::require(std::string(off.get("NWIIU_MSL_SCALAR_REGS")) == "0",
                      "explicit NWIIU_MSL_SCALAR_REGS=0 wins over the profile");
    }
    Env e;
    e.set("NWIIU_RENDER_THREAD", "0");
    e.set("NWIIU_BLOCK_CHAIN", "0");
    apply("color-splash-fast", [&](const char* k) { return e.get(k); },
          [&](const char* k, const char* v) { e.set(k, v); });
    test::require(std::string(e.get("NWIIU_RENDER_THREAD")) == "0" &&
                      std::string(e.get("NWIIU_BLOCK_CHAIN")) == "0",
                  "explicit env values override the combo rows");
    test::require(std::string(e.get("NWIIU_NATIVE_CHAIN")) == "2",
                  "the other combo rows still apply");
}

// gbuf, USER decision 12-06: pass-aligned batches + copy dedupe in the fast
// profile only; the store policy (NWIIU_RT_LOADSTORE) is in no profile.
void test_gbuf_rows() {
    test::require(has(profile_vars("color-splash-fast"), "NWIIU_BATCH_PASS_ALIGN", "1") &&
                      has(profile_vars("color-splash-fast"), "NWIIU_COPY_DEDUP", "1"),
                  "color-splash-fast sets BATCH_PASS_ALIGN / COPY_DEDUP");
    for (const char* name : {"color-splash", "color-splash-fast", "wwhd", "wwhd-fast"}) {
        for (const auto& [key, val] : profile_vars(name)) {
            test::require(key != "NWIIU_RT_LOADSTORE", "no profile sets NWIIU_RT_LOADSTORE");
            if (std::string_view(name) != "color-splash-fast") {
                test::require(key != "NWIIU_BATCH_PASS_ALIGN" && key != "NWIIU_COPY_DEDUP",
                              "other profiles leave the gbuf rows unset");
            }
        }
    }
    Env e;
    e.set("NWIIU_BATCH_PASS_ALIGN", "0");
    apply("color-splash-fast", [&](const char* k) { return e.get(k); },
          [&](const char* k, const char* v) { e.set(k, v); });
    test::require(std::string(e.get("NWIIU_BATCH_PASS_ALIGN")) == "0",
                  "explicit env value overrides the pass-align row");
    test::require(std::string(e.get("NWIIU_COPY_DEDUP")) == "1", "dedupe row applied when unset");
    test::require(e.get("NWIIU_RT_LOADSTORE") == nullptr, "store policy stays unset");
}

// hitches 2026-12-06: bulk file-read copies in the fast profile only.
void test_fs_read_bulk_row() {
    test::require(has(profile_vars("color-splash-fast"), "NWIIU_FS_READ_BULK", "1"),
                  "color-splash-fast sets NWIIU_FS_READ_BULK=1");
    for (const char* name : {"color-splash", "wwhd", "wwhd-fast"}) {
        for (const auto& [key, val] : profile_vars(name)) {
            test::require(key != "NWIIU_FS_READ_BULK", "other profiles leave FS_READ_BULK unset");
        }
    }
    Env e;
    e.set("NWIIU_FS_READ_BULK", "0");
    apply("color-splash-fast", [&](const char* k) { return e.get(k); },
          [&](const char* k, const char* v) { e.set(k, v); });
    test::require(std::string(e.get("NWIIU_FS_READ_BULK")) == "0", "explicit =0 wins over the row");
}

// texpre 2026-12-06: texture preload on in the fast profile only; page-in stays off.
void test_tex_preload_rows() {
    const auto cf = profile_vars("color-splash-fast");
    test::require(has(cf, "NWIIU_TEX_PRELOAD", "1"), "color-splash-fast sets NWIIU_TEX_PRELOAD=1");
    test::require(has(cf, "NWIIU_TEX_PRELOAD_MB", "8"), "color-splash-fast sets NWIIU_TEX_PRELOAD_MB=8");
    for (const auto& [key, val] : cf) {
        test::require(key != "NWIIU_SHADER_CACHE_PAGEIN", "page-in stays off in the fast profile");
    }
    for (const char* name : {"color-splash", "wwhd", "wwhd-fast"}) {
        for (const auto& [key, val] : profile_vars(name)) {
            test::require(key != "NWIIU_TEX_PRELOAD" && key != "NWIIU_TEX_PRELOAD_MB",
                          "other profiles leave the texture preload unset");
        }
    }
    Env e;
    e.set("NWIIU_TEX_PRELOAD", "0");
    apply("color-splash-fast", [&](const char* k) { return e.get(k); },
          [&](const char* k, const char* v) { e.set(k, v); });
    test::require(std::string(e.get("NWIIU_TEX_PRELOAD")) == "0", "explicit =0 turns the preload off");
    test::require(std::string(e.get("NWIIU_TEX_PRELOAD_MB")) == "8", "MB row still applied");
}

// hitches 2026-12-06: chunked expanded-heap HLE in the fast profile only.
void test_heap_fast_row() {
    test::require(has(profile_vars("color-splash-fast"), "NWIIU_HEAP_FAST", "1"),
                  "color-splash-fast sets NWIIU_HEAP_FAST=1");
    for (const char* name : {"color-splash", "wwhd", "wwhd-fast"}) {
        for (const auto& [key, val] : profile_vars(name)) {
            test::require(key != "NWIIU_HEAP_FAST", "other profiles leave HEAP_FAST unset");
        }
    }
    Env e;
    e.set("NWIIU_HEAP_FAST", "0");
    apply("color-splash-fast", [&](const char* k) { return e.get(k); },
          [&](const char* k, const char* v) { e.set(k, v); });
    test::require(std::string(e.get("NWIIU_HEAP_FAST")) == "0", "explicit =0 wins over the row");
}

// pm19: lean import dispatch on in the fast profile only, env-overridable.
void test_lean_import_row() {
    test::require(has(profile_vars("color-splash-fast"), "NWIIU_LEAN_IMPORT", "1"),
                  "color-splash-fast sets NWIIU_LEAN_IMPORT=1");
    for (const char* name : {"color-splash", "wwhd", "wwhd-fast"}) {
        for (const auto& [key, val] : profile_vars(name)) {
            test::require(key != "NWIIU_LEAN_IMPORT", "other profiles leave LEAN_IMPORT unset");
        }
    }
    Env e;
    e.set("NWIIU_LEAN_IMPORT", "0");
    apply("color-splash-fast", [&](const char* k) { return e.get(k); },
          [&](const char* k, const char* v) { e.set(k, v); });
    test::require(std::string(e.get("NWIIU_LEAN_IMPORT")) == "0", "explicit =0 wins over the row");
}

// pm28: deferred free-block headers on in the fast profile only, env-overridable.
void test_heap_defer_row() {
    test::require(has(profile_vars("color-splash-fast"), "NWIIU_HEAP_MIRROR_DEFER", "1"),
                  "color-splash-fast sets NWIIU_HEAP_MIRROR_DEFER=1");
    for (const char* name : {"color-splash", "wwhd", "wwhd-fast"}) {
        for (const auto& [key, val] : profile_vars(name)) {
            test::require(key != "NWIIU_HEAP_MIRROR_DEFER", "other profiles leave HEAP_MIRROR_DEFER unset");
        }
    }
    Env e;
    e.set("NWIIU_HEAP_MIRROR_DEFER", "0");
    apply("color-splash-fast", [&](const char* k) { return e.get(k); },
          [&](const char* k, const char* v) { e.set(k, v); });
    test::require(std::string(e.get("NWIIU_HEAP_MIRROR_DEFER")) == "0", "explicit =0 wins over the row");
}

// pm31 (pm30 6156ad9): resident vertex slabs on in the fast profile only, env-overridable.
void test_resident_slab_row() {
    const auto f = profile_vars("color-splash-fast");
    test::require(has(f, "NWIIU_RESIDENT_SLAB", "1"), "color-splash-fast sets NWIIU_RESIDENT_SLAB=1");
    test::require(has(f, "NWIIU_RESIDENT_GEOMETRY", "1") && has(f, "NWIIU_GPU_BATCH", "2"),
                  "the slab row's prerequisites are in the same profile");
    for (const char* name : {"color-splash", "wwhd", "wwhd-fast"}) {
        for (const auto& [key, val] : profile_vars(name)) {
            test::require(key != "NWIIU_RESIDENT_SLAB", "other profiles leave RESIDENT_SLAB unset");
        }
    }
    Env e;
    e.set("NWIIU_RESIDENT_SLAB", "0");
    apply("color-splash-fast", [&](const char* k) { return e.get(k); },
          [&](const char* k, const char* v) { e.set(k, v); });
    test::require(std::string(e.get("NWIIU_RESIDENT_SLAB")) == "0", "explicit =0 wins over the row");
}

// pm31: Cafe EABI stack arguments (NWIIU_EABI_STACK_ARGS=1) in both Color Splash
// profiles (correctness set), not in the WWHD profiles, env-overridable.
void test_eabi_stack_args_row() {
    for (const char* name : {"color-splash", "color-splash-fast"}) {
        test::require(has(profile_vars(name), "NWIIU_EABI_STACK_ARGS", "1"),
                      "Color Splash profiles set NWIIU_EABI_STACK_ARGS=1");
    }
    for (const char* name : {"wwhd", "wwhd-fast", "zelda", ""}) {
        for (const auto& [key, val] : profile_vars(name)) {
            test::require(key != "NWIIU_EABI_STACK_ARGS", "other profiles leave EABI_STACK_ARGS unset");
        }
    }
    for (const char* name : {"color-splash", "color-splash-fast"}) {
        Env e;
        e.set("NWIIU_EABI_STACK_ARGS", "0");
        apply(name, [&](const char* k) { return e.get(k); },
              [&](const char* k, const char* v) { e.set(k, v); });
        test::require(std::string(e.get("NWIIU_EABI_STACK_ARGS")) == "0", "explicit =0 wins over the row");
    }
}

// hitch2 2026-12-06: display-list arena fast path on in the fast profile only;
// the heap-free diagnostic path stays off.
void test_dl_arena_fast_row() {
    const auto cf = profile_vars("color-splash-fast");
    test::require(has(cf, "NWIIU_DL_ARENA_FAST", "1"), "color-splash-fast sets NWIIU_DL_ARENA_FAST=1");
    for (const auto& [key, val] : cf) {
        test::require(key != "NWIIU_HEAP_FREE_FAST", "HEAP_FREE_FAST stays off in the fast profile");
    }
    for (const char* name : {"color-splash", "wwhd", "wwhd-fast"}) {
        for (const auto& [key, val] : profile_vars(name)) {
            test::require(key != "NWIIU_DL_ARENA_FAST", "other profiles leave DL_ARENA_FAST unset");
        }
    }
    Env e;
    e.set("NWIIU_DL_ARENA_FAST", "0");
    apply("color-splash-fast", [&](const char* k) { return e.get(k); },
          [&](const char* k, const char* v) { e.set(k, v); });
    test::require(std::string(e.get("NWIIU_DL_ARENA_FAST")) == "0", "explicit =0 turns it off");
}

// gbuf review round 2: the startup warning on the environment after the
// profile is applied, wired as SplashGpu's constructor does (stream mode ?
// parse_pass_align(BATCH_PASS_ALIGN, BATCH_FLUSH) : 0; scalar regs on only
// for exactly "1", as msl::scalar_regs_enabled reads it).
const char* fast_profile_warning(Env e) {
    apply("color-splash-fast", [&](const char* k) { return e.get(k); },
          [&](const char* k, const char* v) { e.set(k, v); });
    const size_t soft = nwii::runtime::envparse::count_at_least(e.get("NWIIU_BATCH_FLUSH"), 8, 2048);
    const size_t cap = nwii::runtime::stream::parse_batch_mode(e.get("NWIIU_GPU_BATCH")) == 2
                           ? nwii::runtime::stream::parse_pass_align(e.get("NWIIU_BATCH_PASS_ALIGN"), soft)
                           : 0;
    const char* regs = e.get("NWIIU_MSL_SCALAR_REGS");
    const bool scalar = regs != nullptr && regs[0] == '1' && regs[1] == '\0';
    const bool metal = nwii::runtime::msl::parse_backend(e.get("NWIIU_GPU_BACKEND")) ==
                       nwii::runtime::msl::Backend::metal;
    return nwii::runtime::stream::pass_align_regs_warning(cap, metal, scalar);
}

void test_gbuf_warning_wiring() {
    // The fast profile sets both NWIIU_BATCH_PASS_ALIGN=1 and NWIIU_MSL_SCALAR_REGS=1.
    test::require(fast_profile_warning(Env{}) == nullptr, "default fast profile: quiet");
    Env zero;
    zero.set("NWIIU_MSL_SCALAR_REGS", "0");
    test::require(fast_profile_warning(zero) != nullptr, "user scalar regs 0: warns");
    Env one;
    one.set("NWIIU_MSL_SCALAR_REGS", "1");
    test::require(fast_profile_warning(one) == nullptr, "user scalar regs 1: quiet");
    Env both_off;
    both_off.set("NWIIU_MSL_SCALAR_REGS", "0");
    both_off.set("NWIIU_BATCH_PASS_ALIGN", "0");
    test::require(fast_profile_warning(both_off) == nullptr,
                  "user BATCH_PASS_ALIGN=0 (with scalar regs 0): quiet");
    Env vk;
    vk.set("NWIIU_MSL_SCALAR_REGS", "0");
    vk.set("NWIIU_GPU_BACKEND", "vulkan");
    test::require(fast_profile_warning(vk) == nullptr, "Vulkan backend: quiet");
    Env legacy;
    legacy.set("NWIIU_MSL_SCALAR_REGS", "0");
    legacy.set("NWIIU_GPU_BATCH", "1");
    test::require(fast_profile_warning(legacy) == nullptr, "not stream mode: quiet");
}

// pmsblock: Latte SIN/COS in turns, in both color-splash profiles only.
void test_trig_turns() {
    for (const char* name : {"color-splash", "color-splash-fast"}) {
        test::require(has(profile_vars(name), "NWIIU_LATTE_TRIG_TURNS", "1"),
                      "color-splash profiles enable NWIIU_LATTE_TRIG_TURNS");
    }
    for (const char* name : {"wwhd", "wwhd-fast"}) {
        for (const auto& [k, val] : profile_vars(name)) {
            test::require(k != "NWIIU_LATTE_TRIG_TURNS", "wwhd profiles leave it unset");
        }
    }
}

// review-runtime 2026-12-06: g_block_chain is set during static
// initialisation, which can run before the NWIIU_PROFILE constructor in
// gx2_runtime.cpp (link order decides). The gate therefore resolves the
// profile row itself: a profile-only environment must turn chaining on.
void test_block_chain_resolves_profile_row() {
    using nwii::runtime::block_chain_wanted;
    test::require(block_chain_wanted(nullptr, "color-splash-fast"),
                  "profile-only env: block chaining on (profile row)");
    test::require(!block_chain_wanted("0", "color-splash-fast"),
                  "explicit NWIIU_BLOCK_CHAIN=0 wins over the profile row");
    test::require(block_chain_wanted("1", nullptr) && block_chain_wanted("1", "color-splash"),
                  "explicit NWIIU_BLOCK_CHAIN=1 without the fast profile");
    test::require(!block_chain_wanted(nullptr, nullptr) &&
                      !block_chain_wanted(nullptr, "color-splash") &&
                      !block_chain_wanted(nullptr, "wwhd-fast") &&
                      !block_chain_wanted("", "color-splash-fast"),
                  "no row, no variable (or an empty one): off");
}

// wiiusplit 2026-12-08: title profiles are data in the title config.
std::string write_temp(const std::string& name, const std::string& text) {
    const auto dir = std::filesystem::temp_directory_path() /
                     ("env_profile_test_" + std::to_string(::getpid()));
    std::filesystem::create_directories(dir);
    const auto path = dir / name;
    std::ofstream(path, std::ios::binary) << text;
    return path.string();
}

void test_title_profile_parser() {
    const std::string toml =
        "project_name = \"x\"   # not ours\n"
        "[target]\ntitle_id = \"0\"\n"
        "[env_profile.a]\n"
        "NWIIU_ONE = \"1\"  # comment\n"
        "NWIIU_HASH = \"a#b\"\n"
        "\n"
        "[env_profile.a-fast]\n"
        "base = \"a\"\n"
        "NWIIU_ONE = \"2\"\n"
        "NWIIU_TWO = \"8192\"\n"
        "[shader_list]\nlist = \"x\"\n"
        "[env_profile.on-pm]\nbase = \"color-splash\"\nNWIIU_EXTRA = \"1\"\n";
    auto a = parse_title_profile(toml, "a");
    test::require(a.found && a.error.empty() && a.vars.size() == 2 && has(a.vars, "NWIIU_ONE", "1") &&
                      has(a.vars, "NWIIU_HASH", "a#b"),
                  "rows, comments, '#' inside a quoted value");
    auto f = parse_title_profile(toml, "a-fast");
    test::require(f.found && f.error.empty() && f.vars.size() == 3 && f.vars[0].first == "NWIIU_ONE" &&
                      f.vars[0].second == "2" && f.vars[1].first == "NWIIU_HASH" &&
                      f.vars[2].first == "NWIIU_TWO",
                  "base rows first, a section row replaces the base row in place");
    auto p = parse_title_profile(toml, "on-pm");
    test::require(p.found && p.error.empty() &&
                      p.vars.size() == builtin_profile_vars("color-splash").size() + 1 &&
                      has(p.vars, "NWIIU_DL_PATCH_SHADERS", "1") && has(p.vars, "NWIIU_EXTRA", "1"),
                  "base may name a built-in profile");
    auto none = parse_title_profile(toml, "b");
    test::require(!none.found && none.error.empty() && none.vars.empty(), "absent section: not found, no error");
    auto bi = parse_title_profile(toml, "color-splash");
    test::require(bi.found && bi.vars == builtin_profile_vars("color-splash"), "built-in names resolve built in");
    struct Bad {
        const char* text;
        const char* why;
    };
    for (const Bad& b : std::initializer_list<Bad>{
             {"[env_profile.x]\nNWIIU_A = 1\n", "unquoted value"},
             {"[env_profile.x]\nNWIIU_A = \"1\" \"2\"\n", "two strings"},
             {"[env_profile.x]\nNWIIU_A = \"a\\\\b\"\n", "escape"},
             {"[env_profile.x]\nNWIIU_A\n", "no ="},
             {"[env_profile.x]\nnwiiu_a = \"1\"\n", "not an env name"},
             {"[env_profile.x]\nNWIIU_A = \"1\"\nNWIIU_A = \"2\"\n", "duplicate variable"},
             {"[env_profile.x]\n[env_profile.x]\n", "duplicate section"},
             {"[env_profile.x]\nbase = \"y\"\n", "unknown base"},
             {"[env_profile.x]\nbase = \"x\"\n", "base cycle"},
             {"[env_profile.x]\nbase = \"y\"\n[env_profile.y]\nbase = \"x\"\n", "two-step cycle"},
             {"[env_profile.x]\nbase = \"a\"\nbase = \"a\"\n[env_profile.a]\n", "base twice"},
             {"[env_profile.color-splash]\nNWIIU_A = \"1\"\n", "shadows a built-in"},
             {"[env_profile.x y]\n", "bad name"},
             {"[env_profile.x\n", "malformed header"},
         }) {
        const auto r = parse_title_profile(b.text, "x");
        test::require(!r.error.empty() && r.vars.empty(), std::string("fails closed: ") + b.why);
    }
}

void test_title_profile_env() {
    const auto path = write_temp("t.toml", "[env_profile.t]\nNWIIU_T_ONE = \"1\"\nNWIIU_T_SET = \"x\"\n");
    const char* saved = std::getenv("NWIIU_TITLE_CONFIG");
    const std::string keep = saved ? saved : "";
    unsetenv("NWIIU_TITLE_CONFIG");
    test::require(profile_vars("t").empty(), "no title config: a title profile exports nothing");
    test::require(describe("t").rfind("none (not built in", 0) == 0, "describe says the config is unset");
    test::require(describe("color-splash") == "builtin", "describe: built in");
    setenv("NWIIU_TITLE_CONFIG", path.c_str(), 1);
    Env e;
    e.set("NWIIU_T_SET", "0");
    auto g = [&](const char* k) { return e.get(k); };
    auto s = [&](const char* k, const char* v) { e.set(k, v); };
    test::require(apply("t", g, s) == 1 && e.m["NWIIU_T_ONE"] == "1" && e.m["NWIIU_T_SET"] == "0",
                  "title profile applied, an explicit variable wins");
    test::require(describe("t") == "config:" + path, "describe names the file");
    test::require(describe("u").rfind("none (no [env_profile.u]", 0) == 0, "describe: no section");
    test::require(profile_vars("color-splash-fast") == builtin_profile_vars("color-splash-fast"),
                  "a title config never changes a built-in profile");
    const auto bad = write_temp("bad.toml", "[env_profile.t]\nNWIIU_T_ONE = 1\n");
    setenv("NWIIU_TITLE_CONFIG", bad.c_str(), 1);
    test::require(profile_vars("t").empty() && describe("t").rfind("error (", 0) == 0,
                  "malformed section: nothing exported, describe says error");
    setenv("NWIIU_TITLE_CONFIG", (path + ".missing").c_str(), 1);
    test::require(profile_vars("t").empty() && describe("t").rfind("error (cannot read", 0) == 0,
                  "missing file: nothing exported");
    if (keep.empty()) unsetenv("NWIIU_TITLE_CONFIG");
    else setenv("NWIIU_TITLE_CONFIG", keep.c_str(), 1);
}

// The Wind Waker HD rows moved from the built-in table to configs/wwhd-eu-v0.toml
// unchanged (names, values, order).
void test_wwhd_rows_moved_unchanged() {
    const std::string toml = std::string(NWIIU_CONFIGS_DIR) + "/wwhd-eu-v0.toml";
    Vars plain;
    for (const char* k : {"NWIIU_IDLE_SKIP", "NWIIU_SWAP_PACE", "NWIIU_SWKBD", "NWIIU_POS_INVARIANT",
                          "NWIIU_TEX_SRGB", "NWIIU_SCAN_SRGB", "NWIIU_RT_MIP", "NWIIU_SHADER_MASK",
                          "NWIIU_CUBE", "NWIIU_FETCH4", "NWIIU_COMP_REPLICATE"}) {
        plain.emplace_back(k, "1");
    }
    plain.emplace_back("NWIIU_GPU_BATCH", "2");
    Vars fast = plain;
    for (const char* k : {"NWIIU_SHADER_MEMO", "NWIIU_SCAN_SKIP_DRC", "NWIIU_SCAN_ASYNC",
                          "NWIIU_VTX_RANGE", "NWIIU_VTX_CACHE", "NWIIU_SYNTH_FAST",
                          "NWIIU_SCAN_COPY_TABLE", "NWIIU_SCAN_RGB10_TABLE",
                          "NWIIU_SCAN_SKIP_DRC_GUEST", "NWIIU_GMEM_FAST", "NWIIU_SCAN_GUEST_LAZY",
                          "NWIIU_VTX_VIEW"}) {
        fast.emplace_back(k, "1");
    }
    fast.emplace_back("NWIIU_TRANSLATION_CAP", "8192");
    fast.emplace_back("NWIIU_BATCH_FLUSH", "128");
    const auto w = title_profile_vars("wwhd", toml.c_str());
    const auto wf = title_profile_vars("wwhd-fast", toml.c_str());
    test::require(w.error.empty() && w.vars == plain, "wwhd rows = the former built-in rows");
    test::require(wf.error.empty() && wf.vars == fast, "wwhd-fast rows = the former built-in rows");
}

// Every checked-in title config parses (a game branch's config is covered by the
// same test), and no section shadows a built-in profile.
void test_checked_in_title_profiles_parse() {
    size_t files = 0, sections = 0;
    for (const auto& entry : std::filesystem::directory_iterator(NWIIU_CONFIGS_DIR)) {
        if (entry.path().extension() != ".toml") continue;
        ++files;
        std::ifstream in(entry.path(), std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::string error;
        const auto secs = detail::parse_sections(text, error);
        test::require(error.empty(), "title config parses: " + entry.path().filename().string() + " " + error);
        for (const auto& sec : secs) {
            ++sections;
            const auto r = parse_title_profile(text, sec.name);
            test::require(r.found && r.error.empty() && !r.vars.empty(),
                          "profile resolves: " + sec.name + " " + r.error);
        }
    }
    test::require(files >= 2 && sections >= 2, "the configs directory holds the checked-in titles");
}

// The shared base guards Paper Mario: gates that came with the other bring-ups
// (all default off) stay out of both built-in profiles.
void test_pm_keeps_title_gates_off() {
    for (const char* name : {"color-splash", "color-splash-fast"}) {
        const auto v = profile_vars(name);
        for (const char* k :
             {"NWIIU_SI_MODEL", "NWIIU_FS_EARLY_INIT", "NWIIU_ALARM_FIRE", "NWIIU_STUB_MISSING_HLE",
              "NWIIU_RT_SNAPSHOT_GPU", "NWIIU_APERTURE_FAST", "NWIIU_PRIM_LINES", "NWIIU_ROP_BLEND",
              "NWIIU_DEPTH_ARRAY", "NWIIU_DEPTH_ONLY_PASS", "NWIIU_DL_DEPTH_VIEW", "NWIIU_TEX_ARRAY",
              "NWIIU_EXEC_STACK_FIT", "NWIIU_STARVE_GUARD_MS", "NWIIU_TV_SCAN_MODE",
              "NWIIU_SHADER_ASYNC_DISK_HIT", "NWIIU_PS_DEBUG_IN", "NWIIU_SURFACE_COPY_TABLE",
              "NWIIU_EXEC_PROFILE", "NWIIU_RT_COMP_MAP", "NWIIU_POLY_OFFSET"}) {
            for (const auto& [a, b] : v) {
                test::require(a != k, std::string(name) + " leaves " + k + " unset");
            }
        }
    }
}

int main() {
    // wiiusplit: the WWHD profiles are rows of configs/wwhd-eu-v0.toml now; every
    // profile_vars("wwhd*") below reads them through the title config.
    setenv("NWIIU_TITLE_CONFIG", NWIIU_CONFIGS_DIR "/wwhd-eu-v0.toml", 1);
    test_title_profile_parser();
    test_title_profile_env();
    test_wwhd_rows_moved_unchanged();
    test_checked_in_title_profiles_parse();
    test_pm_keeps_title_gates_off();
    test_block_chain_resolves_profile_row();
    test_trig_turns();
    test_spike_gates();
    test_csperf_present_rows();
    test_tex_upload_batch_row();
    test_combo_rows();
    test_gbuf_rows();
    test_gbuf_warning_wiring();
    test_fs_read_bulk_row();
    test_tex_preload_rows();
    test_heap_fast_row();
    test_lean_import_row();
    test_heap_defer_row();
    test_eabi_stack_args_row();
    test_resident_slab_row();
    test_dl_arena_fast_row();
    test_unknown_and_empty();
    test_color_splash();
    test_wwhd();
    test_swap_pace();
    test_pace_vsync_sleep();
    test_discard_fragdepth();
    test_alpha_fold();
    test_metalfx_default();
    test_user_values_win();
    return 0;
}

#pragma once

// pmload NWIIU_PROFILE=<name>: one switch that exports a game's recommended
// gate set (the "Runtime environment" comment block of configs/<game>.toml),
// for users who start the native binary without a launcher script. Without it
// Color Splash draws its UI through PM4 display-list shaders that stay
// untranslated (NWIIU_DL_PATCH_SHADERS unset) and every UI draw falls to the
// 2D software path: a full-screen glyph atlas / GamePad icon (pmload doc).
// Variables the user already set are never overridden (an explicit
// NWIIU_X=0 wins). Default: no profile, nothing happens.
//
//   NWIIU_PROFILE=color-splash        correctness set (built in)
//   NWIIU_PROFILE=color-splash-fast   + speed set (GMEM_FAST, async scan, ...) (built in)
//
// Title profiles (wiiusplit 2026-12-08): every other profile is data in its
// title config, read from NWIIU_TITLE_CONFIG=<configs/<title>.toml> (the
// launcher / run script sets it), so a game's rows live with the game:
//
//   [env_profile.wwhd-fast]
//   base = "wwhd"                  # optional: that profile's rows first
//   NWIIU_GMEM_FAST = "1"          # one quoted value per variable
//
// `base` names a profile in the same file or a built-in one; a row of the
// section replaces the base row of the same variable. Built-in names are never
// read from a file. A malformed section exports nothing (fail closed) and
// `describe()` says why. Wind Waker HD's `wwhd` / `wwhd-fast` are in
// configs/wwhd-eu-v0.toml; Twilight Princess HD's `tphd` is on its game branch.

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nwii::runtime::envprofile {

using Vars = std::vector<std::pair<std::string, std::string>>;

inline bool is_builtin(std::string_view name) {
    return name == "color-splash" || name == "color-splash-fast";
}

// The built-in (Color Splash) rows; empty for any other name.
inline Vars builtin_profile_vars(std::string_view name) {
    Vars v;
    const bool fast = name == "color-splash-fast";
    if (name != "color-splash" && !fast) {
        return v;
    }
    for (const char* k :
         {"NWIIU_DL_PATCH_SHADERS", "NWIIU_IDLE_SKIP", "NWIIU_SWAP_PACE", "NWIIU_RT_DIRECT_SAMPLE",
          "NWIIU_SURFACE_CACHE", "NWIIU_GPU_COPY", "NWIIU_RT_FORMATS", "NWIIU_SAMPLER_STATE",
          "NWIIU_TEX_SNORM", "NWIIU_RASTER_STATE", "NWIIU_STATE_REGS", "NWIIU_MRT_ACTIVE",
          "NWIIU_DEPTH_SAMPLE_FIX", "NWIIU_EXPORT_BURST", "NWIIU_DEPTH_COPY",
          "NWIIU_ALPHA_TEST", "NWIIU_VTX_INT", "NWIIU_SPI_MAP", "NWIIU_SHADER_MASK",
          "NWIIU_CUBE", "NWIIU_FETCH4", "NWIIU_TEX_SRGB", "NWIIU_TEX_MIPS",
          "NWIIU_SCAN_SRGB", "NWIIU_COMP_REPLICATE", "NWIIU_MRT_BLEND",
          "NWIIU_MUL_NONIEEE", "NWIIU_PACE_VSYNC_SLEEP",
          "NWIIU_DISCARD_FRAGDEPTH", "NWIIU_INSTANCE_FETCH", "NWIIU_LATTE_TRIG_TURNS"}) {
        v.emplace_back(k, "1");
    }
    v.emplace_back("NWIIU_POS_INVARIANT", "2");
    // pm31 2026-12-07 (tphd-gx2 finding): GX2 import arguments 9+ from r1+8, where
    // the Cafe EABI caller stores them (all 66 GX2SetDepthStencilControl and 13
    // GX2SetPolygonControl call sites of Color Splash), instead of r1+40 (caller
    // locals): the front stencil fail op and the back-face stencil ops are the
    // game's. Stencil draws get new raster keys: the shipped pipeline list holds
    // both forms. Correctness set (both Color Splash profiles); env-overridable (=0).
    v.emplace_back("NWIIU_EABI_STACK_ARGS", "1");
    // pm-silhouette: only the paper-character G-buffer PS gets the explicit depth
    // write (all discarding PS: 30 -> 20 fps on Metal, GPU bound). Hash list from
    // the harbour + Plaza; extend with NWIIU_FRAGDEPTH_LOG=1 PS-HASH lines.
    v.emplace_back("NWIIU_DISCARD_FRAGDEPTH_PS", "d0ca8833446d8862");
    // direct SDL_GPU Metal device (MSL via SPIRV-Cross); NWIIU_GPU_BACKEND=vulkan
    // opts back into MoltenVK (pm-silhouette 2026-11-28)
    v.emplace_back("NWIIU_GPU_BACKEND", "metal");
    // pm-silhouette part 3: alpha-test discard folded out of pipelines whose draw
    // has the test off (GPU 61-62 % -> 50 % at 30 fps; frames at noise level).
    v.emplace_back("NWIIU_ALPHA_FOLD", "1");
    // pm-mfx (USER 2026-11-28): MetalFX spatial 2x present by default (30.0 fps,
    // GPU 50 % vs native RES_SCALE=2 23.9 fps at 100 %, b2). RES_SCALE=2 stays opt-in
    // and wins over this; NWIIU_UPSCALE=off restores the 1x present.
    v.emplace_back("NWIIU_UPSCALE", "metalfx");
    v.emplace_back("NWIIU_UPSCALE_SCALE", "2");
    // pm-mfx: zero-copy present (IOSurface ring, falls back to the copy path)
    // + our sharpen 0.3. b2 harbour: idle 14.3 -> 16.9 ms/flip at 30.0 fps,
    // MetalFX 2.69 -> 1.40 ms with sharpen; frames = copy path (noise level).
    v.emplace_back("NWIIU_UPSCALE_ZEROCOPY", "1");
    v.emplace_back("NWIIU_UPSCALE_SHARPEN", "0.3");
    if (fast) {
        for (const char* k :
             {"NWIIU_SHADER_MEMO", "NWIIU_SCAN_SKIP_DRC", "NWIIU_SCAN_ASYNC",
              "NWIIU_VTX_RANGE", "NWIIU_VTX_CACHE", "NWIIU_SYNTH_FAST",
              "NWIIU_SCAN_COPY_TABLE", "NWIIU_HEAP_MIRROR_DELTA", "NWIIU_VTX_CACHE_FAST",
              "NWIIU_GMEM_FAST"}) {
            v.emplace_back(k, "1");
        }
        v.emplace_back("NWIIU_GPU_BATCH", "2");
        v.emplace_back("NWIIU_TRANSLATION_CAP", "8192");
        v.emplace_back("NWIIU_BATCH_FLUSH", "128");
        v.emplace_back("NWIIU_MSL_STATIC_VS_REGS", "1");
        // pmspike 2026-11-30 (b2 cut.sh, 2 runs/arm): scene-load spikes.
        // TEX_FAST_DECODE: texdec -30 % at the worst spikes, verify 0 bytes diff.
        // SHADER_CONTENT_MEMO: same shader bytes at new addresses reuse the
        // translation; swap ~614 91-98 -> 78-79 ms, ~2714 106-112 -> 81-84 ms,
        // >100 ms frames 2 -> 1 (boot only).
        v.emplace_back("NWIIU_TEX_FAST_DECODE", "1");
        v.emplace_back("NWIIU_SHADER_CONTENT_MEMO", "1");
        // pm-prepdraw stage 1 (b2): fountain dip 98-99 % of draws reused,
        // verify 0 mismatches over ~240k compares (fountain + cut route),
        // dip fps 25.7/25.8 -> 26.3/27.1; cut.sh frame dumps match off-runs.
        v.emplace_back("NWIIU_PREP_DRAW", "1");
#if defined(__APPLE__) && defined(__aarch64__)
        v.emplace_back("NWIIU_PREP_INDEX_HASH", "1");
#endif
        // hookcov 2026-11-30 (b2 cut.sh, 2 runs/arm, per-block patch test
        // codegen): native LZ11 loop hook. Boot frame c1 501-507 vs 508 ms off,
        // headroom 18.66 vs 18.53 ms/flip, second scene load ~29 swaps earlier,
        // 256 calls / 173.6 MB native, 0 declines (verify 0 mismatches).
        v.emplace_back("NWIIU_HLE_LZ11", "1");
        // pmspike 2026-11-30 (b2 cut.sh, 2 runs/arm): the swap-1000 spike was
        // the first VideoToolbox session, created inside the movie's first
        // H264DECExecute (~34 ms). Prewarm: cluster 250/256 -> 198/199 ms,
        // c2 84 -> 42 ms, gt50 11 -> 10; boot and headroom neutral.
        v.emplace_back("NWIIU_H264_PREWARM", "1");
        // pmspike2 2026-11-30 (b2 cut.sh, 2 runs/arm, sp2Off1/2 vs sp2On1/2):
        // texture component map fast path. texdec at the swap ~587 load
        // 26/26 -> 10/11 ms (frame 85/79 -> 63/70 ms), at ~2713 36/37 -> 12/12 ms
        // (frame 86/81 -> 59/56 ms); headroom neutral; byte-identical (unit test),
        // frame dumps within off/off run noise.
        v.emplace_back("NWIIU_TEX_COMP_FAST", "1");
        // csperf 2026-12-03 (b2 Port Prisma pad6 fountain, 2 runs/arm, FT
        // per-frame): resident vertex buffers (Kavsta ed6b645 experiment, own
        // gate without stage timing). Fountain mean 38.5 -> 35.5/35.6 ms, share
        // of frames > 34 ms 65 % -> 41/43 %; walk/canal unchanged at 30.0;
        // GPU-RESIDENT 0 misses, ~52 MB; frame dumps within run noise.
        v.emplace_back("NWIIU_RESIDENT_GEOMETRY", "1");
        // csperf 2026-12-03, USER-approved (accepts +1 frame of present latency):
        // MetalFX scaler is committed and the previous slot presented, so the
        // main thread no longer waits on the upscale every frame. Fountain mean
        // 35.7 -> 34.2-34.4 ms, frames > 34 ms 42 % -> 24-27 %, approach p99
        // 60 -> 48-51 ms. Env-overridable (NWIIU_UPSCALE_DEFER=0).
        v.emplace_back("NWIIU_UPSCALE_DEFER", "1");
        // csperf R3, USER-approved: a vsync wait arriving within 4 ms after a
        // vblank counts that vblank (no extra whole-vblank wait). Fountain mean
        // 35.7 -> 34.2-34.5 ms, p95 47 -> 36-37 ms. Env-overridable.
        v.emplace_back("NWIIU_VSYNC_GRACE_US", "4000");
        // cspresent 2026-12-04 (b2 prisma-pad6), USER-approved 2026-12-05: staged
        // texture uploads submitted as one batch. Plaza max 76 vs 83-87 ms,
        // fountain neutral, frames correct. Env-overridable (=0).
        v.emplace_back("NWIIU_TEX_UPLOAD_BATCH", "1");
        // cscombo / cscombo3 2026-12-05 (USER go 2026-12-05): combined main-
        // thread stack. Live-read render thread (2d: ring 2048, async surface
        // requests level 2, snapshot of only what the shader pair reads), lean
        // native re-dispatch with direct block entry (F1), guarded block tail
        // calls (F2) and cheaper GX2 / import entry. Main guest thread
        // b2 22.6 -> 12.2 ms/frame, box 3 30.1 -> 13.8 ms/frame; box 3
        // fountain 23.6 -> 29.8 fps; plaza max b2 83-88 -> 70 ms, box 3
        // 97-103 -> 78 ms; VERIFY read_check 0 bad; frames within run noise.
        // NATIVE_CHAIN=2 / BLOCK_CHAIN=1 need a runner generated with
        // --chain-blocks (configs/color-splash.toml [generator]); without it
        // they fall back to =1 / do nothing. Each row env-overridable (=0).
        v.emplace_back("NWIIU_RENDER_THREAD", "1");
        v.emplace_back("NWIIU_RENDER_THREAD_RING", "2048");
        v.emplace_back("NWIIU_RENDER_THREAD_SURF_ASYNC", "2");
        v.emplace_back("NWIIU_RENDER_THREAD_SNAP", "2");
        v.emplace_back("NWIIU_NATIVE_CHAIN", "2");
        v.emplace_back("NWIIU_BLOCK_CHAIN", "1");
        v.emplace_back("NWIIU_GX2_LEAN", "1");
        // csc3pair 2026-12-05 (b2, quiet box, A-B-A + B-A-B, 3 runs/arm):
        // MetalFX input prepared on the GPU without a main-thread wait and the
        // in-place banded scan copy. Main guest thread 12.25 -> 11.10 ms/frame,
        // render thread 11.3 -> 10.4 ms, fountain >34 ms 3.7 -> 0.7 %, GPU busy
        // unchanged (13.5 ms); frames within A-A noise. Env-overridable (=0).
        v.emplace_back("NWIIU_UPSCALE_GPU_INPUT", "1");
        v.emplace_back("NWIIU_SCAN_COPY_FAST", "1");
        // csshaderlist round 3 (b2, prisma route to swap 5450, empty cache dir +
        // NWIIU_METAL_COLD_SALT): the shipped pipeline list + the first-launch
        // scan of the player's own dump. Cold first launch live compiles
        // 82 translates / 190 pipelines -> 0 / 0 (stalls 149 = 11.8 s -> 0),
        // plaza max 378 -> 71 ms, shader card ~6.9 s cold (Metal cache missed) /
        // ~0.07 s warm; both release gates PASS with an empty allowlist. Areas no
        // harvested session played can still compile once. Needs
        // NWIIU_TITLE_CONFIG (the launcher sets it); `=0` opts out.
        v.emplace_back("NWIIU_SHADER_LIST", "1");
        v.emplace_back("NWIIU_SHADER_OPT_CACHE", "1");
        // Prewarm worker threads = every core (max 16): the pipeline build is
        // Metal-compiler bound, the cold 1297-record card went 16.4 s (4 threads)
        // -> ~10 s on a 12-core machine. Env-overridable (a number, e.g. =4).
        v.emplace_back("NWIIU_SHADER_PREWARM_THREADS", "auto");
        // Tiered prewarm, USER decision 2026-12-07: the pipelines of the room the save resumes
        // in are built first, the card closes when they are (cold 2.6-5.3 s instead of ~10 s),
        // the rest of the list finishes behind the game. `auto` = the resume room of the save
        // under --save-root (the runner exports NWIIU_SAVE_ROOT); no save, an unknown room or no
        // sidecar (<list>.nwpr) = the ordinary full card. Env-overridable (=0).
        v.emplace_back("NWIIU_SHADER_PREWARM_PRIORITY", "auto");
        // regall 2026-12-06: translated shaders keep the guest's register file as
        // plain scalars (every index is constant: 134/134 shaders qualify) instead
        // of float4 R[128], which Metal cannot keep in registers. Fountain GPU busy
        // 22.4 -> 9.7 ms/frame, frames > 34 ms 24.6 -> 7.6 %. Framediff on the
        // extra routes: see work notes cs-shaders-gpu section 11. Env-overridable
        // (=0); other profiles keep the code default (off).
        v.emplace_back("NWIIU_MSL_SCALAR_REGS", "1");
        // gbuf 2026-12-06 (b2 route, 2 runs/arm), USER decision 12-06: batches
        // flush at render-pass boundaries (GPU 7.30 -> 6.51 ms/frame, guest
        // render -0.9 ms with NWIIU_MSL_SCALAR_REGS=1; without the register
        // rewrite pacing got worse, see the startup warning) and exact
        // repeated-copy dedupe (-0.1 ms). Frames and shader gates within run
        // noise. NWIIU_RT_LOADSTORE stays off (no gain). Env-overridable (=0).
        v.emplace_back("NWIIU_BATCH_PASS_ALIGN", "1");
        v.emplace_back("NWIIU_COPY_DEDUP", "1");
        // hitches 2026-12-06 (b2 prisma route, 3 runs per arm): file reads
        // copied into guest memory in bulk instead of a checked write per
        // byte. The post-load resource-read frame (FSReadFile 14-18 ms on the
        // loader thread) drops under 34 ms in every run (33.4 vs 33.9-34.9),
        // the load frame's FSReadFile 14.3 -> 5.1 ms. Same bytes
        // (fs_read_bulk_test). Env-overridable (=0).
        v.emplace_back("NWIIU_FS_READ_BULK", "1");
        // texpre 2026-12-06, USER-approved ("looks good enable as the default"):
        // texture preload from the use-list journal (textures.nwtl next to the
        // pipeline journal). The first play records and preloads nothing; a
        // missing or old-version journal is a no-op. b2 prisma route, 3 runs/arm:
        // frames > 40 ms 6.3 -> 3.7, first-use texture 117 -> 16 ms, plaza entry
        // 42 -> 34 ms, +45 MB, framediff clean. Prefilter and the 400 us per-swap
        // budget are code defaults. Env-overridable (=0). SHADER_CACHE_PAGEIN stays off.
        v.emplace_back("NWIIU_TEX_PRELOAD", "1");
        v.emplace_back("NWIIU_TEX_PRELOAD_MB", "8");
        // hitches 2026-12-06: expanded-heap HLE on chunked lists (heapscan
        // 12-05). Replay of the whole b2 prisma route's 382,528 heap ops:
        // every result and the MEM2 guest image identical to the reference;
        // alloc 546 -> 271 ns, free 408 -> 285 ns. Hitch frames: the 43.6k-free
        // frame 21.9 -> 13.9 ms of heap work, the 10k-alloc frame 50.3 -> 49.1
        // ms, the plaza guest frame 44.8 -> 43.6 ms (3 runs per arm). Env-
        // overridable (=0).
        v.emplace_back("NWIIU_HEAP_FAST", "1");
        // pm19 2026-12-07, USER-approved: hot HLE import calls are handled
        // inside the lean dispatcher (runtime only, needs NWIIU_NATIVE_CHAIN).
        // b2 prisma route, 3 runs per arm: route main thread 8.31 -> 7.82 ms,
        // fountain -0.80 ms, frames > 40 ms 3.3 -> 1.0, speed 1.000, 0 live
        // compiles; lean_import_test covers every slice boundary. Falls back
        // to the full path under any per-dispatch diagnostic. Env-overridable (=0).
        v.emplace_back("NWIIU_LEAN_IMPORT", "1");
        // pm25 2026-12-07 (cbbf191): free-block headers of a run of
        // MEMFreeToExpHeap calls written once per run (needs HEAP_FAST and
        // HEAP_MIRROR_DELTA, both in this profile). b2 PGO exe, 3 runs per arm:
        // frame 1321 present 51.6 -> 34.6 ms, frames > 34 ms -2.7, > 40 ms -1.0,
        // route +0.00, fountain -0.16 ms, speed 1.000, 0 live compiles,
        // framediff on == off. Env-overridable (=0).
        v.emplace_back("NWIIU_HEAP_MIRROR_DEFER", "1");
        // hitch2 2026-12-06, USER-approved: display-list replay arena merges
        // free blocks when returned, so the arena-exhaustion GC (5-23 ms inside
        // one GX2CallDisplayList, once per ~100 swaps at the fountain) is gone.
        // b2 A-B-A-B-A-B x3: frames > 34 ms 35.7 -> 15.7, fountain > 34 ms
        // 23.7 -> 4.7, fountain max 48 -> 37 ms, 0 live compiles. Only places
        // replay payload bytes in a scratch window: no new guest-visible
        // state, framediff within phase noise. Env-overridable (=0). HEAP_FREE_FAST is not set (~1 ms).
        v.emplace_back("NWIIU_DL_ARENA_FAST", "1");
        // pm30 2026-12-07 (6156ad9), main 12-07 (pre-release batch): resident vertex
        // vectors sub-allocated from 4 MB slab buffers, so SDL's Metal backend no
        // longer scans thousands of per-vector buffers per bind. b2 quiet A/B x3:
        // render-thread busy route 7.95 -> 7.30 ms, fountain 11.89 -> 10.64 ms,
        // frames > 34 ms 18.3 -> 15.7, > 40 ms 2.0 -> 0.7, GPU memory -30 MB, main
        // thread unchanged, speed 1.000, 0 live compiles. Needs RESIDENT_GEOMETRY
        // + GPU_BATCH=2 (both in this profile). Env-overridable (=0).
        v.emplace_back("NWIIU_RESIDENT_SLAB", "1");
    }
    return v;
}

struct TitleProfile {
    Vars vars;
    bool found = false;  // the file has [env_profile.<name>] (or the name is built in)
    std::string error;   // malformed section / bad base: vars stays empty
};

namespace detail {

inline std::string trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) --b;
    return std::string(s.substr(a, b - a));
}

inline bool bare_key(std::string_view k) {
    if (k.empty()) return false;
    for (const char c : k) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

inline bool env_name(std::string_view k) {
    if (k.empty() || !(k[0] >= 'A' && k[0] <= 'Z')) return false;
    for (const char c : k) {
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
    }
    return true;
}

struct Section {
    std::string name, base;
    Vars rows;
};

// All [env_profile.*] sections of a title config, in file order.
inline std::vector<Section> parse_sections(std::string_view text, std::string& error) {
    std::vector<Section> out;
    Section* cur = nullptr;
    std::istringstream input{std::string(text)};
    std::string line;
    size_t number = 0;
    auto fail = [&](const std::string& why) {
        error = "line " + std::to_string(number) + ": " + why;
        out.clear();
        return out;
    };
    while (std::getline(input, line)) {
        ++number;
        bool quoted = false;
        for (size_t i = 0; i < line.size(); ++i) {
            if (line[i] == '"') quoted = !quoted;
            else if (line[i] == '#' && !quoted) { line.erase(i); break; }
        }
        const std::string t = trim(line);
        if (t.empty()) continue;
        if (t.front() == '[') {
            cur = nullptr;
            if (t.back() != ']') return fail("malformed table header");
            const std::string table = trim(std::string_view(t).substr(1, t.size() - 2));
            static constexpr std::string_view kPrefix = "env_profile.";
            if (table.rfind(kPrefix, 0) != 0) continue;  // another table: not ours
            const std::string name = table.substr(kPrefix.size());
            if (!bare_key(name)) return fail("bad profile name '" + name + "'");
            if (is_builtin(name)) return fail("[env_profile." + name + "] shadows a built-in profile");
            for (const auto& s : out) {
                if (s.name == name) return fail("[env_profile." + name + "] appears twice");
            }
            out.push_back(Section{name, {}, {}});
            cur = &out.back();
            continue;
        }
        if (cur == nullptr) continue;
        const auto eq = t.find('=');
        if (eq == std::string::npos) return fail("expected KEY = \"value\"");
        const std::string key = trim(std::string_view(t).substr(0, eq));
        const std::string val = trim(std::string_view(t).substr(eq + 1));
        if (val.size() < 2 || val.front() != '"' || val.back() != '"' ||
            val.find('"', 1) != val.size() - 1 || val.find('\\') != std::string::npos) {
            return fail(key + ": the value must be one plain quoted string");
        }
        const std::string v = val.substr(1, val.size() - 2);
        if (key == "base") {
            if (!cur->base.empty()) return fail("base set twice");
            if (!bare_key(v)) return fail("bad base '" + v + "'");
            cur->base = v;
            continue;
        }
        if (!env_name(key)) return fail("'" + key + "' is not an environment variable name");
        for (const auto& [k, x] : cur->rows) {
            if (k == key) return fail(key + " set twice in [env_profile." + cur->name + "]");
        }
        cur->rows.emplace_back(key, v);
    }
    return out;
}

inline TitleProfile resolve(const std::vector<Section>& sections, std::string_view name, int depth) {
    TitleProfile r;
    if (is_builtin(name)) {
        r.vars = builtin_profile_vars(name);
        r.found = true;
        return r;
    }
    const Section* sec = nullptr;
    for (const auto& s : sections) {
        if (s.name == name) sec = &s;
    }
    if (sec == nullptr) return r;
    r.found = true;
    if (depth > 8) {
        r.error = "base chain deeper than 8 (a cycle?) at '" + std::string(name) + "'";
        return r;
    }
    if (!sec->base.empty()) {
        TitleProfile b = resolve(sections, sec->base, depth + 1);
        if (!b.error.empty()) { r.error = b.error; return r; }
        if (!b.found) { r.error = "base '" + sec->base + "' of '" + sec->name + "' not found"; return r; }
        r.vars = std::move(b.vars);
    }
    for (const auto& [k, v] : sec->rows) {
        bool replaced = false;
        for (auto& [bk, bv] : r.vars) {
            if (bk == k) { bv = v; replaced = true; }
        }
        if (!replaced) r.vars.emplace_back(k, v);
    }
    return r;
}

}  // namespace detail

// Pure: the rows of [env_profile.<name>] in `toml_text` (base chain resolved).
inline TitleProfile parse_title_profile(std::string_view toml_text, std::string_view name) {
    std::string error;
    const auto sections = detail::parse_sections(toml_text, error);
    TitleProfile r;
    if (!error.empty()) {
        r.error = error;
        return r;
    }
    return detail::resolve(sections, name, 0);
}

// Reads `toml_path` (a title config) for profile `name`; a missing file is an error.
inline TitleProfile title_profile_vars(std::string_view name, const char* toml_path) {
    TitleProfile r;
    if (toml_path == nullptr || toml_path[0] == '\0') {
        return r;
    }
    std::ifstream in(toml_path, std::ios::binary);
    if (!in) {
        r.error = std::string("cannot read ") + toml_path;
        return r;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return parse_title_profile(ss.str(), name);
}

// Built-in rows, else the title config's section (NWIIU_TITLE_CONFIG).
inline Vars profile_vars(std::string_view name) {
    if (is_builtin(name)) {
        return builtin_profile_vars(name);
    }
    auto r = title_profile_vars(name, std::getenv("NWIIU_TITLE_CONFIG"));
    return r.error.empty() ? std::move(r.vars) : Vars{};
}

// One word + detail for the startup log: builtin | config:<file> | none (<why>) | error (<why>).
inline std::string describe(const char* profile) {
    if (profile == nullptr || profile[0] == '\0') return "none (NWIIU_PROFILE unset)";
    if (is_builtin(profile)) return "builtin";
    const char* toml = std::getenv("NWIIU_TITLE_CONFIG");
    if (toml == nullptr || toml[0] == '\0') return "none (not built in; NWIIU_TITLE_CONFIG unset)";
    const auto r = title_profile_vars(profile, toml);
    if (!r.error.empty()) return "error (" + r.error + ")";
    if (!r.found) return std::string("none (no [env_profile.") + profile + "] in " + toml + ")";
    return std::string("config:") + toml;
}

// Returns how many variables were set. `get` = getenv-like, `set` = setenv-like.
template <class Get, class Set>
inline size_t apply(const char* profile, Get&& get, Set&& set) {
    if (profile == nullptr || profile[0] == '\0') {
        return 0;
    }
    size_t n = 0;
    for (const auto& [k, val] : profile_vars(profile)) {
        if (get(k.c_str()) == nullptr) {
            set(k.c_str(), val.c_str());
            ++n;
        }
    }
    return n;
}

}  // namespace nwii::runtime::envprofile

# Changelog

## Unreleased

- Skip window presentation while macOS reports the window as covered, hidden,
  or minimized. The game, audio, and any visible GamePad window keep running.
- Prevented inherited rendering diagnostics from freezing the title screen
  during normal macOS launches. The launcher accepts `--debug-env` for
  intentional diagnostic sessions.
- Rebranded repository-facing documentation as SplashComp while preserving
  the existing runner target, launcher name and `nWiiURecomp` save/cache paths.
- Fixed missing unpainted spots by honoring GX2 color-write disables and
  reading the correct Cafe stack arguments for depth and stencil state.
- Fixed incorrect battle card colors by sizing the shader execution-mask
  stack for the translated program.
- Updated the bundled prewarm metadata to 1,337 pipelines captured from New
  Game and early-story saves. The first launch prepares the full list. (This
  line ships them merged with the earlier harvests: 1,729 pipelines and 355
  vertex signatures.)
- Preserved 16:9 fullscreen presentation and moved mute to the macOS
  **Audio** menu.
- Added **GamePad** and **Upscaler** to the macOS menu bar. The shared
  runner accepts SDL controller mappings and Cemu-compatible RWUG input while
  preserving mouse touch. MetalFX can present Color Splash at up to 3840×2160
  under the same 30 FPS cap.
- Updated the macOS build guide and recorded the results and licensing status
  in the [release notes](docs/release.md).

## 2026-12-08

- Merged the verified fast-profile batch, including localized lettering,
  GamePad and battle fixes, the Ruddy Road depth fix, prewarm priority, and
  opt-in profile-guided optimization and ThinLTO.
- Added the LZMA 9.20 decoder used by guest resource loading. The pipeline list
  now contains 1,540 records after the last ten shader-sweep room landings,
  castle and flashback coverage, and Ruddy Road battle variants.
- Completed cold and warm Port Prisma routes and a cold Ruddy Road battle
  retry with zero live shader compiles. See [current verification](docs/release.md).

## 2026-12-06 (display-list arena fast path on by default)

- `NWIIU_DL_ARENA_FAST=1` joined `NWIIU_PROFILE=color-splash-fast` (USER-approved; `NWIIU_DL_ARENA_FAST=0`
  opts out). The display-list replay arena merges free blocks when they are returned, so the
  arena-exhaustion GC that cost 5-23 ms inside one display-list call every ~100 swaps at the
  fountain is gone. b2 prisma route, 3 runs/arm: frames over 34 ms 35.7 -> 15.7, fountain frames over
  34 ms 23.7 -> 4.7, fountain max frame 48 -> 37 ms, no live compiles. Only the staging addresses of
  payload copies change (no new guest-visible state; framediff within phase noise). The bulk
  retirement path is inactive with the render thread on: the win is the coalescing on free and
  the range-gated binding scan. `NWIIU_HEAP_FREE_FAST` stays off (about 1 ms).

## 2026-12-06 (texture preload on by default)

- `NWIIU_TEX_PRELOAD=1` and `NWIIU_TEX_PRELOAD_MB=8` joined `NWIIU_PROFILE=color-splash-fast`
  (USER-approved; `NWIIU_TEX_PRELOAD=0` opts out). Textures the previous plays drew are decoded
  before their first draw. The use list (`textures.nwtl`, next to the pipeline journal) is recorded
  on a first play, which records each first use and can already preload keys recorded earlier in the
  same session; a missing or old journal preloads nothing and is harmless. b2 prisma route,
  3 runs/arm: frames over 40 ms 6.3 -> 3.7, first-use texture time 117 -> 16 ms per route, plaza
  entry 42 -> 34 ms, +45 MB, framediff within phase noise. `NWIIU_SHADER_CACHE_PAGEIN` stays off.

## 2026-12-06 (GPU batch flush and copy dedupe)

- `NWIIU_BATCH_PASS_ALIGN=1` and `NWIIU_COPY_DEDUP=1` joined `NWIIU_PROFILE=color-splash-fast`
  (`=0` opts out; `NWIIU_RT_LOADSTORE` stays off). Batches are submitted at render-pass
  boundaries instead of in the middle of the long G-buffer pass, and a repeated identical
  texture copy in the same batch is skipped. M5 Pro fountain with the register fix
  (`NWIIU_MSL_SCALAR_REGS=1`): GPU busy 7.30 -> 6.51 ms/frame, guest render work -0.9 ms,
  pacing unchanged; frames and shader gates within run noise. Without the register fix the
  pass-aligned flush made pacing worse, so a startup line warns about that combination; for an
  A/B of `NWIIU_MSL_SCALAR_REGS=0` also set `NWIIU_BATCH_PASS_ALIGN=0`.

## 2026-12-06 (register rewrite for all shaders, profile row)

- `NWIIU_PROFILE=color-splash-fast` sets `NWIIU_MSL_SCALAR_REGS=1` (`=0` opts out; other profiles keep the
  code default, off). Frame diff of off vs on on 4 more idle warp rooms (noise pair + on runs): two rooms are
  noise-only, two render WRONG with the register array (black audience in the arena room, black band under the
  port railing) and right with the rewrite; no room was found where the rewrite is wrong. Culprit shaders for
  those two are not pinned. `bmpcmp` gained `mean`, `bmean`, `sys4`.

## 2026-12-06 (register fix bisect)

- Visual bug in the default path fixed for one shader: the plaza arch columns' bands rendered
  near-black. Cause: the Metal compiler miscompiles the translated shader's 128-entry register
  array (the result changes with the array layout; the scalar rewrite, the SPIR-V optimizer and
  the Vulkan path with the optimizer all give the brick texture). That shader now always gets the
  scalar-register rewrite (`msl::kScalarRegsRequired`, by converted-text hash); every other shader
  is unchanged and `NWIIU_MSL_SCALAR_REGS` stays default off. New default-off diagnostics:
  `NWIIU_MSL_SCALAR_REGS_ONLY/_SKIP/_SLICE/_LOG` (per-shader allow/deny, hashes only) and
  `NWIIU_MSL_OVERRIDE_DIR`.

## 2026-12-05

- `NWIIU_SHADER_LIST=1` and `NWIIU_SHADER_OPT_CACHE=1` joined `NWIIU_PROFILE=color-splash-fast`
  (`=0` opts out). The shipped pipeline list (442 records, `configs/color-splash/`) is built
  behind the loading card; the first launch also scans the player's own dump for the shader
  programs. Cold first launch on the measured route (Port Prisma pad route, empty cache dir,
  Metal compiler cache missed): live compiles 82 translates / 190 pipelines -> 0 / 0, 149
  stalls (11.8 s) -> 0, plaza-entry max 378 -> 71 ms; the card takes ~6.9 s cold and
  ~0.07 s warm. Limit: areas no harvested session played may still compile once.
  How it works for an evaluator: [docs/handoffs/2026-12-05-evaluate-fast-profile.md](docs/handoffs/2026-12-05-evaluate-fast-profile.md).
- `NWIIU_PROFILE=color-splash-fast` now enables the combined main-thread stack:
  `NWIIU_RENDER_THREAD=1`, `NWIIU_RENDER_THREAD_RING=2048`,
  `NWIIU_RENDER_THREAD_SURF_ASYNC=2`, `NWIIU_RENDER_THREAD_SNAP=2`,
  `NWIIU_NATIVE_CHAIN=2`, `NWIIU_BLOCK_CHAIN=1`, `NWIIU_GX2_LEAN=1`. Main guest
  thread 22.6 -> 12.2 ms/frame (M6) and 30.1 -> 13.8 ms/frame (M5 Pro, fountain
  23.6 -> 29.8 fps); plaza-entry max 83-88 -> 70 ms (M6). Each row opts out with `=0`.
  How to evaluate: [docs/handoffs/2026-12-05-evaluate-fast-profile.md](docs/handoffs/2026-12-05-evaluate-fast-profile.md).
- Game configs can carry a `[generator]` table (`chain_blocks`, `batch_accounting`)
  that sets the defaults of `nwiiu-recompile --chain-blocks / --batch-accounting`;
  `--no-chain-blocks` / `--no-batch-accounting` force them off. `configs/color-splash.toml`
  enables both, so the standard generate command builds the chained runner.
  Regenerate existing exports. A plain runner still works with every profile.
- New, default off: `NWIIU_UPSCALE_GPU_INPUT` now honours `NWIIU_UPSCALE_DEFER`,
  `NWIIU_SCAN_COPY_FAST` (in-place guest scan copy + banded encode), diagnostics
  `NWIIU_GPU_TIME=1|2` (Metal GPU time per frame) and `NWIIU_HLE_CENSUS`.
- `NWIIU_UPSCALE_GPU_INPUT=1` and `NWIIU_SCAN_COPY_FAST=1` joined
  `NWIIU_PROFILE=color-splash-fast` after a clean pair on the M6 (quiet machine,
  3 runs per arm): main guest thread 12.25 -> 11.10 ms/frame, render thread
  11.3 -> 10.4 ms, fountain frames over 34 ms 3.7 -> 0.7 %, GPU busy unchanged.
  Each opts out with `=0`.
- The vertex-stream cache evicts in O(1) (touch-order list) instead of scanning
  all entries on every insert once full. Same victims as before (randomized
  test against the old scan). Plaza-entry frame 92 -> 56 ms on the M5 Pro
  (3 runs per arm, render-thread verify clean); no change elsewhere. On by
  default; `NWIIU_STREAM_LRU=0` restores the old scan for A/B.
- New, default off, pending a look before any profile row:
  `NWIIU_MSL_SCALAR_REGS=1` (translated shaders keep their register array in
  separate variables instead of memory; M5 Pro GPU busy 21 -> 10 ms/frame,
  fountain frames over 34 ms 23 -> 7 %), `NWIIU_TEX_PRELOAD` +
  `NWIIU_TEX_PRELOAD_LIST` (decode a scene's textures before first use),
  `NWIIU_SHADER_CACHE_PAGEIN` (boot page-in of the translation cache) and
  `NWIIU_HEAP_FAST` (chunked expanded-heap allocator, same results). Together
  on the M5 Pro: plaza-entry frame 52.8 -> 36.7 ms.
- New diagnostics, default off: `NWIIU_GPU_ENC` (GPU time per render pass),
  `NWIIU_FRAME_TRACE=lo-hi` (per-frame thread times), `NWIIU_HEAP_OPLOG`, and an
  `xdisk` frame-cost bucket.

- `NWIIU_TEX_UPLOAD_BATCH=1` (staged texture uploads submitted as one batch) is now
  part of `NWIIU_PROFILE=color-splash-fast` (USER-approved). Plaza max 76 vs 83-87 ms,
  fountain neutral, frames correct. `NWIIU_TEX_UPLOAD_BATCH=0` opts out.

## 2026-12-02 (safety integration and performance handoff)

Full scope, provenance,
validation and remaining work: [integration-to-publication handoff](docs/handoffs/2026-12-02-publication.md).

- Based on friend `wiiu/main` revision `eef5231`: 38 commits / 58 changed files
  since review base `6a4d9c1`; 42 commits after the earlier public snapshot
  `5db9363`. History is preserved. These are verified local revision counts.
- Protect live replay descriptors and nested lists during arena reclamation;
  scope LZ11 workers/jobs to their machine and join them at teardown; correct
  custom divisors in optional CPU instancing; replace unsafe live-PC sampling
  with owned snapshots and a joined sampler worker.
- Add bounded synchronous staging/GPU residency and direct/function-region
  experiments with correctness coverage. Reduced traffic and region coverage
  did not establish gameplay FPS gains; none changes performance defaults.
- Add optional validated fragment SPIR-V optimization with original-shader
  fallback when tooling/optimization is unavailable. Matched full rendering
  improved about 14.7 to 17.1 FPS; later canonical route/profile runs held about
  20 FPS at the confirmed left fountain entrance. Different runs are not a new
  A/B percentage. Shader startup and broader acceptance remain outstanding.
- Capture the optimized CPU/GPU critical path and implement a first opt-in
  typed command replay proof. Differential and related checks pass, but five
  matched windows remain about 19.99 FPS. Keep prepared replay disabled.
- Record route/next-area success, remaining introduction/audio/visual issues,
  measurement exclusions and substantial next targets. Stable 30 FPS, first
  battle, painting and full-game compatibility remain unverified.

## 2026-11-30 (renderer handoff and documentation organization)

- Added an opt-in GPU-batch cache for repeated immutable vertex staging and
  bounded batch/pass diagnostics. Focused runtime tests pass; a live gameplay
  A/B comparison has not established an FPS gain, so reuse remains off by default.
- At the fountain, a baseline upload sample counted about 6.02 MB/frame of
  repeated immutable vertex data within 38.04 MB/frame of total staging. Baseline
  mode saved no bytes. A Metal trace found heavy GPU activity, but its channel
  intervals overlap and the expensive passes are not mapped to game shader IDs.
- Earlier opening-scene observations are now explicit in the handoff: initial
  dialogue about 22–25 FPS, Mario/Peach introductions about 17–18 FPS (with
  lower windows in logs), and a black, misshapen silhouette-like Plaza artifact. The
  first intro sample showed no shader compilation; the exact causes remain open.
- Stable 30 FPS and long-run transition stability remain unverified. Current
  measurements and next steps are in docs/handoffs/current.md.
- Added a documentation index and archive index, moved setup and investigation
  guides under docs/, and recorded archived snapshots using YYYY-MM-DD filenames.

## 2026-11-28 (Color Splash gameplay follow-up)

- Snapshot capture now merges requested 256-byte block ranges before expanding
  the union and copies adjacent captured blocks in bounded runs. Tests compare
  the exact captured indices and bytes, including partial mappings and the 32-bit
  address limit. Microbenchmarks improve; the current matched Plaza idle run
  remains near 16.6 FPS, so a 30 FPS gameplay improvement is not established.
- Async render commands initialize their copied GX2 state directly. Bounded,
  default-off capture and display-list timing reports record the costs of state
  preparation, texture signatures, snapshot finalization, and replay commands.
- `NWIIU_DEPTH_COPY_VIEW=1` can borrow a complete contiguous depth source while
  keeping destination staging and falling back for fragmented memory. It stays
  off by default.
- `NWIIU_PAD_SCRIPT_ONLY=1` isolates automated VPAD runs from live keyboard
  events. Active and idle script tests pass; normal keyboard input is unchanged
  when the option is unset.
- `NWIIU_SNAPSHOT_LOOKUP_CACHE=1` adds an experimental, 16-entry cache for
  interleaved captured-block reads. Its lifetime, collision and fallback tests
  pass. Synthetic repeated-read cases improve, but the matched Plaza run shows
  no FPS gain; it stays off by default.
- The latest confirmed idle Plaza capture stays at about 16.6 FPS with guest
  time at 1.000x. The user reports that many previous low samples came while
  switching away from the game; the new sample logs frontmost-app status, though
  the baseline focus record covers only part of its window. Stable 30 FPS remains
  the goal. Movie work and visual correctness remain deferred.

## 2026-11-26 (macOS movie and post-movie investigation)

- VideoToolbox now receives the guest presentation timestamp for H.264 access
  units, and each queued movie callback gets its own argument storage.
- Color Splash filesystem paths now resolve relative to each client's current
  directory; startup, input, audio, H.264, and callback diagnostics were added
  for local investigation.
- Added a macOS launch helper for the generated native runner.
- The controlled native run decoded 2,500 1280x720 movie frames through
  83.416 seconds; H264DECEnd and H264DECClose succeeded. The guest then stopped
  in coreinit.OSLockMutex with address 0 before a post-movie scene appeared.
  See docs/handoffs/current.md.
- This handoff did not run a fresh build or CTest. The current app was the
  existing native build; git diff --check passed.

Changes on the fork's working line (`wiiu/main`). Everything below is dated
2026-11-25 unless noted. Gates are default off unless stated; every change that
landed here ships with synthetic-data unit tests. Numbers are from Apple M5-class
test machines (+-20 % noise on the shared base M5).

## 2026-11-25 (documentation)

- README, `docs/env.md` (every `NWIIU_*` gate the profiles set, plus optional and
  diagnostic gates), this changelog and `WORKING-LINE.md` brought up to date.

## 2026-11-25 (fork created; integrated line)

The fork `computerguy526/Paper-Mario-Color-Splash-Recomp` was created and its
`wiiu/main` branch integrates, with history kept (merges, no rebase):
`pm/hardening`, `pm/gmem`, `wwhd/bringup`,
`pm/flickfix`, and upstream `main` (551aa70).

### Correctness

- Color Splash: `NWIIU_SCAN_SRGB` (sRGB scan-out; title matches the reference
  renderer to about 3/255 mean difference), `NWIIU_COMP_REPLICATE` (fixes the red
  harbour water), and the renderer correctness gates listed in `docs/env.md`.
- Color Splash: `NWIIU_POS_INVARIANT=2` (vertex-stage invariant math) fixes z-fight
  hatching on Mario/Peach/Toad at full speed; mode 1 (all stages, needed for Wind
  Waker HD) costs about 10 % swap rate.
- Wind Waker HD: `NWIIU_POS_INVARIANT=1` fixes black z-prepass tiles on characters
  and the dock; `NWIIU_RT_MIP` fixes the bloom block; `NWIIU_SWKBD` HLE for name
  entry; pipeline journal records carry MRT masks/blend so prewarm covers MRT pipelines.
- Garbled Color Splash title (glyph atlas / GamePad icon over the scene) diagnosed:
  `NWIIU_DL_PATCH_SHADERS` was unset. The runtime now prints a stderr hint when
  display-list shaders are bound with the gate off.
- Fix: `NWIIU_PROFILE=...` exports the gate set so the user cannot miss it.
- Hardening: strict env parsers (`NWIIU_TRANSLATION_CAP`, `NWIIU_BATCH_FLUSH`
  no longer wrap on negative values or accept junk), `assert()` kept live in Release
  tests (several tests previously checked nothing), `Machine::add_thread` fix.
- Scaled render-target sample snapshots fixed (the first 2x run drew a black scene).

### Speed

- Color Splash speed set (frame-identical): harbour about 20 -> 31 swaps/s
  (`GPU_BATCH`, `SHADER_MEMO`, `TRANSLATION_CAP`, `SCAN_SKIP_DRC`, `BATCH_FLUSH`,
  `SCAN_ASYNC`, `VTX_RANGE`, `VTX_CACHE`, `SYNTH_FAST`, `SCAN_COPY_TABLE`), then about
  34.8 (`HEAP_MIRROR_DELTA`, `VTX_CACHE_FAST`).
- Guest memory fast path `NWIIU_GMEM_FAST` (4 GiB arena, inline checked loads/stores):
  Color Splash harbour 35.0 -> 39.0 swaps/s; with `SCAN_GUEST_LAZY` + `VTX_VIEW`
  40.8. Frames byte-identical.
- Wind Waker HD speed set: Outset cutscene 13.8 -> about 21 fps
  (`SCAN_RGB10_TABLE`, `SCAN_SKIP_DRC_GUEST` plus the shared set); with `GMEM_FAST`
  median 20.6 -> 32.4 fps over 150 s.
- 30 fps pacing: `NWIIU_SWAP_PACE` wall-clock vblank grid (59.94 Hz) with the guest
  clock tied to wall time. Paced runs hold 29.95-29.99 flips/s with guest-time ratio
  1.000 (unpaced: Color Splash 36-39 flips/s, ratio about 4; Wind Waker HD 25-35
  flips/s, ratio 5-6, so game speed was host-dependent before). Queued swap (depth 1)
  keeps the pacer from stacking waits. Included in all game profiles.

### Features

- `NWIIU_PROFILE=color-splash | color-splash-fast | wwhd | wwhd-fast`.
- `NWIIU_LOAD_OVERLAY=1` loading card (own art) for unusable frames and shader builds.
- `NWIIU_RES_SCALE=2` native 2x scene targets; `NWIIU_UPSCALE=metalfx` MetalFX spatial
  upscale (see `docs/env.md` for measured cost).
- Color Splash reaches controllable Mario in Port Prisma; Wind Waker HD reaches the
  Outset cutscene and HUD.

### Tools

- Scripted pad input: stick axes (`LSU/LSD/LSL/LSR`, `RS*`, `LS:<x>:<y>`),
  `NWIIU_PAD_SCRIPT`, sample WWHD scripts under `tools/`.
- Frame dump window and crop (`NWIIU_FRAME_DUMP_FROM/_TO/_CROP`),
  `NWIIU_PRESENT_DUMP` (composited window frame), `NWIIU_SWAP_PACE_STATS`.
- Diagnostics: `NWIIU_VTX_CACHE_VERIFY`, `NWIIU_GLSL_DUMP_PS`, `NWIIU_MSL_SAFE_MATH`,
  `NWIIU_DEPTH_RELAX`, `NWIIU_GPU_SYNC`, `NWIIU_GPU_BATCH_LIMIT`.
- New unit tests: env parsing, memory bulk/fast path (differential fuzz), scan async
  ring, scan lazy, pacer (fake clock), loading overlay, res scale, MetalFX scaler,
  env profile. Known failing tests: `gx2_runtime_test`, `cafe_coreinit_test`.

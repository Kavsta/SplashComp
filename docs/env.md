# Environment gates (`NWIIU_*`)

The runtime is configured with environment variables. Almost every gate is
**default off** in code. `NWIIU_PROFILE=<name>` exports a game's recommended set
before any gate is read (`nWiiURuntime/include/runtime/env_profile.h`); variables
you set yourself are never overridden, so an explicit `NWIIU_X=0` wins. With no
profile, nothing is set. The per-game rationale and measured numbers are in the
comment blocks of `configs/color-splash.toml` and `configs/wwhd-eu-v0.toml`.

## Profiles

| `NWIIU_PROFILE` | Exports |
| --- | --- |
| `color-splash` | Color Splash correctness set (incl. `NWIIU_DL_PATCH_SHADERS=1`, `NWIIU_POS_INVARIANT=2`, `NWIIU_SWAP_PACE=1`). |
| `color-splash-fast` | `color-splash` + the speed set (incl. `NWIIU_GMEM_FAST=1`, and since 2026-12-05 the render thread + block chaining stack; generate the runner with `configs/color-splash.toml` so it has `--chain-blocks --batch-accounting`). |
| `wwhd` | Wind Waker HD rendering gates (`NWIIU_POS_INVARIANT=1` is required). |
| `wwhd-fast` | `wwhd` + the speed set (incl. `NWIIU_GMEM_FAST=1`). |

Unknown profile names export nothing.

## Gates set by the profiles

Value is what the profile sets. Generated from `env_profile.h`.

| Gate | Value | Profiles | What it does |
| --- | --- | --- | --- |
| `NWIIU_DL_PATCH_SHADERS` | `1` | `color-splash`, `color-splash-fast` | Decode the game's PM4 display-list shaders. Required for Color Splash to render UI; off = garbled title. |
| `NWIIU_IDLE_SKIP` | `1` | `color-splash`, `color-splash-fast`, `wwhd`, `wwhd-fast` | Skip idle sleeps in virtual (guest) time. |
| `NWIIU_SWAP_PACE` | `1` | `color-splash`, `color-splash-fast`, `wwhd`, `wwhd-fast` | Wall-clock vblank pacing (59.94 Hz grid; GX2SetSwapInterval(n) flips every n-th vblank) and guest clock tied to wall time. `0` = uncapped benchmarking. |
| `NWIIU_RT_DIRECT_SAMPLE` | `1` | `color-splash`, `color-splash-fast` | Sample a live GPU render target without leaving the GPU (the target itself, or a GPU copy when it is also this draw's colour output); the legacy CPU snapshot is the fallback. |
| `NWIIU_SURFACE_CACHE` | `1` | `color-splash`, `color-splash-fast` | Surface state machine (gx2_surface_cache.h) decides which GPU surface backs a sample. |
| `NWIIU_GPU_COPY` | `1` | `color-splash`, `color-splash-fast` | GX2CopySurface / clears of GPU-resident surfaces stay on the GPU. |
| `NWIIU_RT_FORMATS` | `1` | `color-splash`, `color-splash-fast` | Real colour-target host formats plus multiple render targets (RGBA8 otherwise). |
| `NWIIU_SAMPLER_STATE` | `1` | `color-splash`, `color-splash-fast` | GX2 sampler words applied per slot. |
| `NWIIU_TEX_SNORM` | `1` | `color-splash`, `color-splash-fast` | BC5 with the GX2 snorm number format (normal maps). |
| `NWIIU_RASTER_STATE` | `1` | `color-splash`, `color-splash-fast` | Depth attachment, depth/stencil/cull/colour-mask pipeline state, viewport and scissor from guest state. |
| `NWIIU_STATE_REGS` | `1` | `color-splash`, `color-splash-fast` | Decodes the register-struct variants of the GX2 state setters. |
| `NWIIU_MRT_ACTIVE` | `1` | `color-splash`, `color-splash-fast` | Active colour set of the multiple-render-target outputs. |
| `NWIIU_DEPTH_SAMPLE_FIX` | `1` | `color-splash`, `color-splash-fast` | Depth-as-texture decided from this draw's own depth attachment. |
| `NWIIU_EXPORT_BURST` | `1` | `color-splash`, `color-splash-fast` | A CF export with BURST_COUNT n exports n+1 consecutive registers (Color Splash G-buffer shaders export colours 2..4 as one burst). |
| `NWIIU_TEX_FAST_DECODE` | `1` | `color-splash-fast` | Texture decode from one bulk guest read, BCn split into threaded bands (`NWIIU_TEX_FAST_DECODE_VERIFY=1` re-decodes on the slow path and counts differing bytes). b2 2026-11-30: texture-decode time at the worst scene-load spikes down about 30 %, verify 0 bytes. `=0` opts out. |
| `NWIIU_TEX_COMP_FAST` | `1` | `color-splash-fast` | pmspike2: texture component map. The identity map returns at once and other maps remap whole texel words, byte-identical to the per-texel reference (gx2_bcn_test). b2 2026-11-30 (cut.sh, 2 runs/arm): texdec at the swap ~587 load 26 -> 10-11 ms (frame 79-85 -> 63-70 ms), at ~2713 36-37 -> 12 ms (frame 81-86 -> 56-59 ms); headroom neutral. `=0` opts out. |
| `NWIIU_SHADER_CONTENT_MEMO` | `1` | `color-splash-fast` | Second translation memo keyed by shader content only, so shader objects reloaded at new addresses reuse their translation (`NWIIU_SHADER_CONTENT_MEMO_VERIFY=1` re-translates every hit and compares). b2 2026-11-30: swap ~614 91-98 -> 78-81 ms, ~2714 106-112 -> 81-84 ms. `=0` opts out. |
| `NWIIU_PREP_DRAW` | `1` | `color-splash-fast` | Prepared draws: a draw whose content key (shader, index bytes, attribute buffers, texture descriptors) repeats and whose source spans are unchanged reuses its decoded streams and triangle list. `=verify` runs the legacy path and compares, `=profile` only counts. Needs VTX_RANGE + VTX_CACHE + VTX_CACHE_FAST + SHADER_MEMO; off under async render, traces, dumps and INSTANCING. Budget `NWIIU_PREP_DRAW_MB` (64). b2 2026-11-30: 98-99 % reuse, verify 0 mismatches, fountain dip about +1 fps. |
| `NWIIU_PREP_INDEX_HASH` | `1` on Apple silicon | `color-splash-fast` | Hash the index bytes in prepared draw keys with XXH3-128. Set `0` to use the previous hash for comparison. |
| `NWIIU_HLE_LZ11` | `1` | `color-splash-fast` | Installs the profile's `Lz11Loop(...)` hook (Color Splash: the resource loader's inlined LZ11 loop) as a native decoder. Large decodes (`NWIIU_HLE_LZ11_ASYNC_MIN`, 256 KB) run on a host worker while the guest thread yields; output is written `NWIIU_HLE_LZ11_CHUNK` (2 MB) per dispatch. In-place streams are exact unless the writer would overtake the reader (then the guest loop runs). `=verify` runs the guest loop too and compares bytes, registers and a guard band at the exit. Needs a module generated with the profile (per-block patch tests; the runtime refuses an uncovered hook). b2 2026-11-30 (hookcov, 2 runs/arm): verify 173.6 MB / 0 mismatches; on vs off boot frame c1 501-507 vs 508 ms, headroom 18.66 vs 18.53 ms/flip, second scene load ~29 swaps (~1 s) earlier, gt50 11-12 vs 12. `=0` opts out. |
| `NWIIU_H264_PREWARM` | `1` | `color-splash-fast` | At boot a host thread creates and drops one VideoToolbox decompression session from a built-in 1280x720 parameter set (~43 ms off the guest threads). The first session of a process costs ~34 ms, later ones ~5 ms, and the game's first one was created inside its first `H264DECExecute`, the movie-start spike at swap ~1000. Decode output unchanged; `H264-PREWARM status=0` in the log. b2 2026-11-30 (cut.sh, 2 runs/arm): swap-1000 cluster 250/256 -> 198/199 ms (4 -> 3 spikes, c2 84 -> 42 ms), gt50 11 -> 10, boot c1 and headroom neutral. `=0` opts out. |
| `NWIIU_DEPTH_COPY` | `1` | `color-splash`, `color-splash-fast` | GX2ConvertDepthBufferToTextureSurface / GX2CopySurface of a GPU-resident depth source copies depth on the GPU (needs `RASTER_STATE`). |
| `NWIIU_LATTE_TRIG_TURNS` | `1` | `color-splash`, `color-splash-fast` | Latte SIN/COS take the angle in turns, as in Cemu (`sin(x / 0.1591549367)`); the GX2 compiler range-reduces and multiplies by 1/(2 pi) before SIN/COS. Off = the old radians form. Salts the shader cache. b2 2026-11-30, canal swap 2481: the only frame change is the rainbow block (draw 523, PS 60024F80); its G-buffer c0 drops from (0.29, 5.9, 20) to (0.09, 1.9, 6.1). The block's missing "S" is not fixed by this. |
| `NWIIU_ALPHA_TEST` | `1` | `color-splash`, `color-splash-fast` | Pixel shaders get an alpha-test uniform and discard on a failed test of colour 0. |
| `NWIIU_VTX_INT` | `1` | `color-splash`, `color-splash-fast` | Integer reinterpretation of vertex attributes (Toad bone indices). |
| `NWIIU_SPI_MAP` | `1` | `color-splash`, `color-splash-fast` | VS output location = SPI_VS_OUT_ID semantic; PS input i reads its SPI_PS_INPUT_CNTL semantic (plus front-face / position inputs). |
| `NWIIU_SHADER_MASK` | `1` | `color-splash`, `color-splash-fast`, `wwhd`, `wwhd-fast` | Colour export k goes to the k-th enabled CB_SHADER_MASK slot. |
| `NWIIU_CUBE` | `1` | `color-splash`, `color-splash-fast`, `wwhd`, `wwhd-fast` | Cube maps as 6-layer arrays (water / environment lighting). |
| `NWIIU_FETCH4` | `1` | `color-splash`, `color-splash-fast`, `wwhd`, `wwhd-fast` | TEX opcode 0x0F as textureGather (shadow lookups). |
| `NWIIU_TEX_SRGB` | `1` | `color-splash`, `color-splash-fast`, `wwhd`, `wwhd-fast` | sRGB-typed textures are linearised on sampling (Color Splash: needs `RT_FORMATS`). |
| `NWIIU_TEX_MIPS` | `1` | `color-splash`, `color-splash-fast` | GPU mip chain for textures the guest gave mips. |
| `NWIIU_SCAN_SRGB` | `1` | `color-splash`, `color-splash-fast`, `wwhd`, `wwhd-fast` | GX2SetTVBuffer sRGB-typed format: the colour-buffer to scan-buffer copy encodes linear to sRGB (fixes the uniformly dark title/harbour). |
| `NWIIU_COMP_REPLICATE` | `1` | `color-splash`, `color-splash-fast`, `wwhd`, `wwhd-fast` | R8 / BC4 textures replicate their channel on selectors G,B,A (Latte semantics; fixes the red harbour water). Bit 2 (`=3`) must not be used. |
| `NWIIU_MRT_BLEND` | `1` | `color-splash`, `color-splash-fast` | Per-target blend. Diagnosed on Color Splash, no visible effect; included by the profile. |
| `NWIIU_MUL_NONIEEE` | `1` | `color-splash`, `color-splash-fast` | Latte legacy MUL (0*x = 0). Diagnosed on Color Splash, no visible effect; included by the profile. |
| `NWIIU_POS_INVARIANT` | `2 (Color Splash), 1 (WWHD)` | `color-splash`, `color-splash-fast`, `wwhd`, `wwhd-fast` | Invariant position math so the depth pre-pass and colour/G-buffer pass match bit for bit. `1` = all stages (WWHD, required); `2` = vertex stage only (Color Splash, required; about 10 % faster than 1). |
| `NWIIU_SHADER_MEMO` | `1` | `color-splash-fast`, `wwhd-fast` | Per-draw shader content-hash memo (speed). |
| `NWIIU_SCAN_SKIP_DRC` | `1` | `color-splash-fast`, `wwhd-fast` | Skip the GamePad scan readback unless presented or dumped. |
| `NWIIU_SCAN_ASYNC` | `1` | `color-splash-fast`, `wwhd-fast` | Fenced async TV scan readback (frame presented one swap late). `=0` = synchronous readback; before 2026-12-06 it crashed at the first frame on stock SDL with MetalFX (the float-target encode read the presented 2x size from a 1x readback). |
| `NWIIU_VTX_RANGE` | `1` | `color-splash-fast`, `wwhd-fast` | Range-based vertex/index decode (bulk guest reads). |
| `NWIIU_VTX_CACHE` | `1` | `color-splash-fast`, `wwhd-fast` | Cache decoded vertex streams across draws and swaps. |
| `NWIIU_SYNTH_FAST` | `1` | `color-splash-fast`, `wwhd-fast` | Front cache for the PM4 display-list shader synthesis. |
| `NWIIU_SCAN_COPY_TABLE` | `1` | `color-splash-fast`, `wwhd-fast` | Per-surface tiled offset table for the guest scan copy. |
| `NWIIU_HEAP_MIRROR_DELTA` | `1` | `color-splash-fast` | Expanded-heap mirror rewrites only the touched block headers. |
| `NWIIU_VTX_CACHE_FAST` | `1` | `color-splash-fast` | Vertex-stream signature = zero-copy hash of the interleaved span, shared per swap. |
| `NWIIU_GMEM_FAST` | `1` | `color-splash-fast`, `wwhd-fast` | 4 GiB guest arena + per-page attribute table with inline loads/stores; partial, untouched, permission and watched pages keep the slow path. About +10 % (Color Splash) to +50 % (WWHD) swaps, frames identical. |
| `NWIIU_GPU_BATCH` | `2` | `color-splash-fast`, `wwhd`, `wwhd-fast` | Batches draws into a staging arena and submits them together (`2` = pass-run planner). |
| `NWIIU_TRANSLATION_CAP` | `8192` | `color-splash-fast`, `wwhd-fast` | In-memory translation memo size (default 512 = legacy). |
| `NWIIU_BATCH_FLUSH` | `128` | `color-splash-fast`, `wwhd-fast` | With `GPU_BATCH=2`: submit the recorded stream every N entries so the GPU renders while the CPU keeps recording (legacy default 2048). |
| `NWIIU_RESIDENT_GEOMETRY` | `1` | `color-splash-fast` | Resident immutable vertex buffers (csperf 2026-12-03). See the optional-gate row below. |
| `NWIIU_UPSCALE_DEFER` | `1` | `color-splash-fast` | Present the previous MetalFX image; +1 frame of present latency (USER-approved 2026-12-03). |
| `NWIIU_VSYNC_GRACE_US` | `4000` | `color-splash-fast` | A vsync wait within 4 ms after a vblank counts that vblank (csperf R3). |
| `NWIIU_SHADER_LIST` | `1` | `color-splash-fast` | Shipped pipeline list + first-launch scan of the player's dump (csshaderlist round 3): cold first launch 82 / 190 live translates / pipelines -> 0 / 0 on the measured route; card ~6.9 s cold, ~0.07 s warm. Needs `NWIIU_TITLE_CONFIG`. Details in the optional-gate row below. |
| `NWIIU_SHADER_OPT_CACHE` | `1` | `color-splash-fast` | Optimizer result cached on the pre-optimizer SPIR-V (warm prewarm skips the optimizer). |
| `NWIIU_MSL_SCALAR_REGS` | `1` | `color-splash-fast` | Register file as plain scalars in every translated shader (see the `NWIIU_MSL_SCALAR_REGS=1` row below). Fountain GPU busy 22.4 -> 9.7 ms/frame; also fixes shaders the Metal compiler miscompiles with the array (audience silhouettes, port railing band). `=0` opts out. |
| `NWIIU_TEX_UPLOAD_BATCH` | `1` | `color-splash-fast` | Staged texture uploads submitted as one batch (cspresent, 2026-12-05). |
| `NWIIU_RENDER_THREAD` | `1` | `color-splash-fast` | Live-read render thread (cscombo 2026-12-05). Needs `NWIIU_HOST_THREADS` unset/0 and `NWIIU_ASYNC_RENDER` off (both default). |
| `NWIIU_RENDER_THREAD_RING` | `2048` | `color-splash-fast` | Render-thread command ring slots. |
| `NWIIU_RENDER_THREAD_SURF_ASYNC` | `2` | `color-splash-fast` | Clears, GX2CopySurface and depth converts queued without the surface fence (correct together with `SNAP`, read check 0). |
| `NWIIU_RENDER_THREAD_SNAP` | `2` | `color-splash-fast` | Each queued draw carries a by-value copy of only the bytes its shaders read. |
| `NWIIU_NATIVE_CHAIN` | `2` | `color-splash-fast` | Lean native re-dispatch, direct block entry (cschain F1). `2` needs a runner generated with `--chain-blocks`; otherwise it acts as `1`. |
| `NWIIU_BLOCK_CHAIN` | `1` | `color-splash-fast` | Guarded block-to-block tail calls (cschain F2). Only in a runner generated with `--chain-blocks` (the default of `configs/color-splash.toml`); otherwise no effect. |
| `NWIIU_GX2_LEAN` | `1` | `color-splash-fast` | Cheaper GX2 / import handler entry on the guest thread (gx2lean). |
| `NWIIU_BATCH_PASS_ALIGN` | `1` | `color-splash-fast` | Batches flush at render-pass boundaries, not inside the long G-buffer pass (gbuf 2026-12-06, USER decision 12-06). Measured with `NWIIU_MSL_SCALAR_REGS=1`; when testing `NWIIU_MSL_SCALAR_REGS=0`, also set `NWIIU_BATCH_PASS_ALIGN=0`. See the gbuf row below. |
| `NWIIU_COPY_DEDUP` | `1` | `color-splash-fast` | A repeated identical texture copy in the same batch is skipped (gbuf 2026-12-06). |
| `NWIIU_FS_READ_BULK` | `1` | `color-splash-fast` | File reads copied into guest memory in bulk, not one checked write per byte (hitches 2026-12-06). |
| `NWIIU_HEAP_FAST` | `1` | `color-splash-fast` | Expanded-heap HLE on chunked lists; byte-identical heap behaviour (heapscan 2026-12-05, profile row hitches 2026-12-06). |
| `NWIIU_DL_ARENA_FAST` | `1` | `color-splash-fast` | Display-list replay arena merges free blocks when returned; removes the 5-23 ms arena-exhaustion stall at the fountain (hitch2 2026-12-06; frames > 34 ms 35.7 -> 15.7). No new guest-visible state (only staging addresses of replay payload copies); framediff within phase noise. |
| `NWIIU_TEX_PRELOAD` | `1` | `color-splash-fast` | Textures that earlier plays drew are decoded before their first draw, from the use-list journal `textures.nwtl` (texpre 2026-12-06, USER-approved; `=0` opts out). |
| `NWIIU_TEX_PRELOAD_MB` | `8` | `color-splash-fast` | Decoded bytes the preload adopts per swap (code default 32). Also sizes the memory caps: raw snapshots queued plus decoded results waiting stay under max(4x this, 192 MB), adopted-but-unsampled textures under max(8x, 384 MB); past a cap a texture keeps the normal first-use decode. Queued jobs are admitted at max(raw bytes, width*height*4). Adopted textures not drawn for more than `NWIIU_TEX_PRELOAD_AGE` swaps (default 3600, 0 = never; checked every 64 swaps, so a texture lives AGE+1 to AGE+64 swaps) are released like the stale path (`aged=` in the `TEX-PRELOAD` line), so the unused count cannot stay capped for a whole session. |
| `NWIIU_SWKBD` | `1` | `wwhd`, `wwhd-fast` | System keyboard HLE (WWHD New Game name entry). Companions: `NWIIU_SWKBD_TEXT=<name>`, `NWIIU_SWKBD_TRACE=1`. |
| `NWIIU_RT_MIP` | `1` | `wwhd`, `wwhd-fast` | Render-to-mip-level targets with LOD-pinned sampling (fixes the WWHD bloom block). |
| `NWIIU_SCAN_RGB10_TABLE` | `1` | `wwhd-fast` | RGB10A2 sRGB scan encode via tables. |
| `NWIIU_SCAN_SKIP_DRC_GUEST` | `1` | `wwhd-fast` | Skip the GamePad (DRC) guest scan copy. |
| `NWIIU_SCAN_GUEST_LAZY` | `1` | `wwhd-fast` | Defer the guest scan-buffer write until GX2GetLastFrame / SetTV/DRCBuffer / readback. Does not detect guest CPU reads of the scan buffer; needs `SCAN_COPY_TABLE`. |
| `NWIIU_VTX_VIEW` | `1` | `wwhd-fast` | Shared vertex-cache views instead of per-draw copies. |

## Optional gates (not set by any profile; default off)

| Gate | What it does |
| --- | --- |
| `NWIIU_SHADER_OPTIMIZE=1` | Optional SPIRV-Tools fragment optimization after existing depth/alpha specialization; vertex shaders unchanged. Requires optional optimizer libraries found at configure time (`NWIIU_ENABLE_SHADER_OPTIMIZER=OFF` disables discovery); otherwise the original shader is retained. Fixed per GPU instance for prewarm safety. Stationary Metal fountain comparison improved ~14.7 to ~17.1 FPS, with variation between repeats. Movement, transitions, startup cost and broader correctness are unverified; no profile enables it. See the [investigation](investigations/2026-12-01-major-bottlenecks.md). |
| `NWIIU_SHADER_OPT_CACHE=1` | csshaderlist S3 (default off): with `NWIIU_SHADER_OPTIMIZE=1` on Metal, the fragment MSL cache entry is keyed on the pre-optimizer SPIR-V plus `msl::kOptimizerVersion`, so the optimizer runs only on an MSL miss (a warm prewarm no longer re-optimizes every pipeline). `SHADER-PREWARM ... opt_runs= opt_cache=` shows it. |
| `NWIIU_SHADER_LIST=1` | csshaderlist S1/S2 (default off): use the title profile's shipped pipeline list. Needs `NWIIU_TITLE_CONFIG=<configs/<title>.toml>` (the Color Splash launcher sets it). Exports `NWIIU_PREWARM_LIST` / `NWIIU_PREWARM_SIGS` from `[shader_list]` unless `NWIIU_PREWARM_LIST` is set (`=0` opts out); `SHADER-LIST-CONFIG` says which. With a writable shader cache the first launch scans the player's dump in-process (`[shader_scan]`, card phase "SCANNING SHADERS"), then prewarms the list ("COMPILING SHADERS"); list records whose PS depends on registers/cube mask resolve only through their exact `ps_full` id. The scan marker (`<cache>/scan/inproc.nwsk`) is written only after that prewarm completed (`SHADER-PREPARE-SCAN-MARKER committed`); a launch whose prewarm was cut (`NWIIU_SHADER_PREWARM_MAX_S` deadline, a quit during the card, which now cancels the prewarm instead of waiting for the whole list) scans again next time. Logs `SHADER-PREPARE-SCAN`, `SHADER-PREWARM-LIST ... ps_exact= unresolved_*= ... deadline_skipped= cancelled=`, `SHADER-PREPARE scan_ms= prewarm_ms= total_ms=`. |
| `NWIIU_SHADER_PREWARM_THREADS=<n\|auto>` | Prewarm worker threads (default `min(4, cores-2)`; 1..32; `auto` = every core, max 16). The pipeline build is Metal-compiler bound: on a 12-core M6 the cold 1297-record card went 16.4 s (4) -> 10.9 s (8) -> 10.0 s (12), CPU-limited beyond that. Code default unchanged; `NWIIU_PROFILE=color-splash-fast` sets `auto` (env-overridable, e.g. `=4`). |
| `NWIIU_SHADER_PREWARM_TRACE=1` | Default off. One `SHADER-PREWARM-TRACE threads= records= wall_ms= busy_ms= util= load_ms_p50/p90/max build_ms_p50/p90/p99/max t50_ms t90_ms t99_ms` line after the prewarm: worker utilisation, per-record load / pipeline-build ms, and when 50/90/99 % of the records had finished (the tail). |
| `NWIIU_SHADER_PREWARM_PRIORITY=<tag>\|save:<file>:<key>` | Default off. Tiered prewarm: the records the tag's harvest journal used (sidecar `<list>.nwpr` or `NWIIU_PREWARM_PRIORITY_FILE`, made by `nwiiu_pipeline_merge tiers`) are built first; the card closes when they are built, the rest of the list finishes behind the game (small badge "compiling shaders (background) n/N"; a draw that needs a not-yet-built pipeline takes the normal on-demand path). `save:<file>:<key>` takes the tag from `key=value` in a plain-text save (the resume room). Unknown tag, missing file or no match = ordinary full card. Logs `SHADER-PREWARM-PRIORITY-SETUP`, `SHADER-PREWARM-PRIORITY tier1=.. done at .. ms`, and `SHADER-PREPARE ... priority=<tag> tier1=<n>`; the `SHADER-PREWARM entries=` line is printed when the whole list is built. |
| `NWIIU_SHADER_SCAN=0` | csshaderlist S2: skip the first-launch scan even when `<cache>/scan/inproc.nwsk` (stamp + list + signatures + gate salt) is stale. `NWIIU_SHADER_SCAN_THREADS=n` sets its workers (default min(4, cores-2)). |
| `NWIIU_SHADER_PRETRANSLATE=1` | NWIIU_SHADER_PRETRANSLATE (default off, needs `NWIIU_SHADER_LIST=1`): after the first-launch scan and the list prewarm, translate every scanned PS program (display-list registers, cube mask 0) the list did not cover, and write the MSL entries the pipeline build looks up (vertex of every scan-built VS stage; fragment per depth target x alpha test on/off x injected-depth keep/strip), multi-threaded behind the card ("TRANSLATING SHADERS"). Nothing is produced for state-dependent parts (pair `tr/`, VS without a harvested signature, other cube masks). Own marker `scan/pretranslate.nwsk`: a warm launch skips it. `NWIIU_SHADER_PRETRANSLATE_MSL=0` = stages only; `NWIIU_SHADER_PRETRANSLATE_THREADS=n`. Logs `SHADER-PRETRANSLATE ps_variants= ps_translated= vs_stages= msl_new= ms= bytes_st= bytes_msl=` and `SHADER-PREPARE ... pretranslate_ms=`. |
| `NWIIU_JOURNAL_REWRITE=0\|1` | csshaderlist S5 (default = the `NWIIU_SHADER_LIST` value): after the prewarm, journal records that were re-keyed (written under other gates) or lacked `ps_full` are written back once into `pipelines2.nwj` (atomic rewrite, deduplicated; the legacy `pipelines.nwj` is left for older builds), so `SHADER-PREWARM-REKEY` no longer repeats every launch. Logs `SHADER-JOURNAL-REWRITE records=`. The replay now reads the extended journal before the legacy one. |
| `NWIIU_METAL_COLD_SALT=<text>` | csshaderlist R diagnostic (default off): appends `// nwiiu-metal-cold <text>` to every MSL text handed to Metal, so the per-user Metal compiler cache (shared by every build and agent on the machine) misses for every shader. Use a new text per run to measure a true first-install card without deleting anyone's Metal cache. The msl/ disk cache is unchanged. The comment is the last text pass (after `NWIIU_MSL_OVERRIDE_DIR`, the register rewrite and its hash filters, and the static vertex specialization), so a salted run compiles the same code as an unsalted one. |
| `NWIIU_SHADER_LIVE_ALL=1` | csshaderlist R diagnostic (default off): every live translate/pipeline compile prints a `SHADER-LIVE` line, not only the stalls over 16 ms, so a rehearsal names each record the shipped list missed. |
| `NWIIU_MSL_STATIC_VS_REGS=1` | Enabled by `color-splash-fast` on Metal. Specializes the three verified fountain vertex shader identities when the converted MSL matches the tested inputs. The rewrite initializes only referenced registers and preserves arithmetic and bindings. Runs BEFORE the generic `NWIIU_MSL_SCALAR_REGS` rewrite (which, now on in the same profile, only handles vertex shaders the specialization did not fire for; the rewrite would otherwise change the text and the fingerprint would no longer match); `NWIIU_MSL_SCALAR_REGS_ONLY/_SKIP/_SLICE` filter by shader hash on both paths. Set `0` to restore the original shader path. |
| `NWIIU_MSL_SCALAR_REGS=1` | csgpu (default off, Metal): the same register rewrite as `MSL_STATIC_VS_REGS` for every converted vertex and fragment MSL, without a fingerprint: the translator's `R[128]` array plus its zeroing loop becomes one zeroed `float4` per referenced register. Only when every use of the identifier `R` is a constant index (a dynamic index, a whole-array use, a second register file or an `R` before the declaration keeps the source). Not cached (string pass at pipeline creation). Unit test in msl_convert_test. Independent of the switch, shaders in `msl::kScalarRegsRequired` (converted text hashes whose `R[128]` array form renders wrong on Apple GPUs: black bands on the plaza arches, shader 3fee200a68d2f678) always get the rewrite; `_SKIP` turns one off for an A/B. |
| `NWIIU_MSL_SCALAR_REGS_ONLY=h,..` / `_SKIP=h,..` / `_SLICE=n/k` / `_LOG=1` | csgpu bisect aid for the register rewrite (default off, env only, hashes only). A shader is its FNV-1a 64 of the converted MSL text before the rewrite (16 hex digits, printed by `_LOG=1` as `[SCALAR-REGS] vs\|ps <hash> rewritten\|kept\|filtered`). `_ONLY` rewrites just those, `_SKIP` everything but those, `_SLICE=n/k` those with hash % k == n (halving); filters combine with and. Unit tests in msl_convert_test. These filters also gate the `NWIIU_MSL_STATIC_VS_REGS` specialization of the validated vertex shaders (a shader the filter denies keeps the array form on both paths). |
| `NWIIU_MSL_OVERRIDE_DIR=<dir>` | csgpu diag (default off): a converted MSL whose hash is `<hash16>.msl` in `<dir>` is replaced by that file (hand-edited MSL experiments), before the register rewrite. |
| `NWIIU_LOAD_OVERLAY=1` | Loading card instead of a frame the game could not draw (software-fallback draws, unpatched display-list shader binds, shaders still building, no TV scan-out for 3+ swaps, a swap stall of 1500 ms+). Tunable: `NWIIU_LOAD_OVERLAY_{FALLBACK,SKIPPED,NOSCAN,STALL_MS,HOLD_MS,GOOD,FADE_MS}` (0 disables a class); `NWIIU_LOAD_TITLE="..."` sets the heading. Own art, no game content. |
| `NWIIU_RES_SCALE=2` | Native 2x scene targets (colour, G-buffer, depth); viewport/scissor scaled, guest readbacks reduced to 1x. `NWIIU_RES_SCALE_TARGETS` lists the guest sizes scaled (default `1280x720`); the GamePad target, shadow maps and half-res effect targets stay 1x. Heavy: use on Pro/Max-class chips. |
| `NWIIU_UPSCALE=metalfx`, `NWIIU_UPSCALE_SCALE=2` | MetalFX spatial upscale of the presented TV frame (about 9 ms CPU round trip). Mutually exclusive with `NWIIU_RES_SCALE` (RES_SCALE wins). |
| `NWIIU_SWAP_PACE=0` | Uncapped (benchmarking). Default in code is also off; the game profiles turn pacing on. |
| `NWIIU_FPS_CAP=<n>` | Extra hard cap on wall-clock flip spacing, on top of pacing. |
| `NWIIU_SWAP_PACE_STATS=1` | Once per second: flips/s, vsync waits/s, swap interval, guest-time ratio, flip-interval histogram. |
| `NWIIU_SWAP_PACE_CLOCK=0` | Debug: pace without the guest-clock tie. |
| `NWIIU_PACE_VSYNC_SLEEP=1` | Paced + clock tie: `GX2WaitForVsync` and a `GX2SwapScanBuffers` that must wait for the previous flip block only the calling guest thread (the swap re-executes when due; residual waits < 1 ms still host-sleep) instead of sleeping the host thread, which with one host thread froze every guest core. Fixes the Color Splash boot stall (loader stops after `data_btl_map`, 2-3 draws/swap). `PACE-STATS ... swap_blocks=` counts guest-blocked swaps. In the `color-splash*` profiles. |
| `NWIIU_RESIDENT_GEOMETRY=1` | Keep immutable decoded vertex buffers resident across batches/frames in synchronous `GPU_BATCH=2`. Enabled in `color-splash-fast`; `0` opts out. Bounded to 64 MiB / 8,192 entries, with ordinary staging on admission failure. A present `NWIIU_CAPTURE_EXPERIMENT_FILE` takes precedence: only `resident-geometry` enables residency, so `baseline` disables the profile default. |
| `NWIIU_UPSCALE_DEFER=1` | Present the previous completed zero-copy MetalFX image, allowing the current upscale to finish asynchronously. Enabled in `color-splash-fast`; adds one frame of presentation latency. Set `0` to restore immediate upscale/presentation. |
| `NWIIU_VSYNC_GRACE_US=<us>` | Accept a frame that finishes this many microseconds after its scheduled vsync without losing another interval. `color-splash-fast` uses `4000`; `0` restores strict deadlines. Guest clock rate remains unchanged. |
| `NWIIU_FRAME_TIMES=1\|2` | Frame diagnostics: `1` reports spikes/aggregates; `2` also emits every swap interval as `FT swap=... ms=...`. Measurement only; these intervals do not establish physical display scanout or input latency. |
| `NWIIU_SKIP_UNPACED=1` | Test tooling with `NWIIU_GPU_SKIP_TO_SWAP=<n>`: swaps before n run unpaced (reach n in seconds, not n/30 s); pacing and the clock tie start at swap n. |
| `NWIIU_ASYNC_RENDER=1` | Async GX2 renderer. |
| `NWIIU_RENDER_THREAD=1` | csrender: live-read render thread (default off). The guest thread queues GX2 events without page snapshots; the SDL main thread reads guest memory when it executes them. Ordering by ticket fences: GX2DrawDone and GX2SwapScanBuffers drain, surface copies / clears / depth converts run as ordered synchronous requests, re-recorded display lists and reused replay blocks wait for the draws queued before them. Needs `NWIIU_HOST_THREADS=0`; ignored with `NWIIU_ASYNC_RENDER=1`. Prints `RT-STATS` every 300 swaps. |
| `NWIIU_RENDER_THREAD=serial` | Same thread split, but every event is waited for (ordering proof / stress: frames must equal the synchronous renderer). |
| `NWIIU_RENDER_THREAD_VERIFY=1` | With the render thread: hash each draw's by-reference guest ranges at record and at execute, count differences per class in `RT-STATS` (upper bound: unused stale bindings count too). |
| `NWIIU_RENDER_THREAD_FRAMES=1` | With the render thread: the frame fence (GX2DrawDone, or the swap of a frame without one) waits for the previous frame only, so rendering overlaps the next guest frame. Default 0 = drain at GX2DrawDone (console order). Only correct for a title that does not rewrite draw inputs before they are executed; check with `NWIIU_RENDER_THREAD_VERIFY=1` (bad counts must stay 0). |
| `NWIIU_RENDER_THREAD_RING=<n>` | With the render thread: command ring slots, default 256, clamped 64..4096, rounded up to a power of two (~12.5 KB per slot). Bounds how many commands the render thread may lag; `FRAMES=1` needs a whole frame (Color Splash fountain: about 1500). |
| `NWIIU_RENDER_THREAD_SURF_ASYNC=1\|2` | With the render thread (not serial). 1 = clears only, 2 = clears, GX2CopySurface and depth converts. Level 2 alone (stage 2b) was not correct for Color Splash (the title rewrites uniform blocks after a copy returns, relying on the copy's drain as in Cemu; VERIFY reads mismatches); with `NWIIU_RENDER_THREAD_SNAP=1|2` (stage 2c+) draws carry their inputs by value and level 2 is correct (read check 0 bad / 0 cover misses), which is the `color-splash-fast` setting. Level 1 is correct on its own but gains little; level 2 without `SNAP` runs as level 1 (logged once). A request of an enabled kind whose last answer for the same request (content hash of kind, arguments and descriptor bytes) was "handled on the GPU" is queued without the surface fence; its descriptors travel by value. If the render thread then does not handle it (misprediction) it runs the guest-RAM fallback itself in queue order, logs `RT-SURF mispredict`, the guest drains once and that request is synchronous again. `RT-STATS` shows `surf_async` per frame and `mispredict_total`. Default off. |
| `NWIIU_RENDER_THREAD_SNAP=1` | With the render thread: each queued draw carries a by-value copy of the guest ranges it reads (bound uniform blocks up to 64 KB, indices up to 1 MB, vertex buffers up to `NWIIU_RENDER_THREAD_SNAP_VTX_KB`, texture and sampler descriptors), taken when the draw is queued, i.e. the bytes the synchronous renderer reads. The render thread serves reads that lie inside a copied range from the copy, everything else live. Makes queued draws immune to guest writes that overtake them (GX2CopySurface / depth convert with `SURF_ASYNC=2`, a large `RING`, `FRAMES=1`). Copies live in one circular arena (`NWIIU_RENDER_THREAD_SNAP_MB`, default 64, 4..1024); a full arena waits for the oldest commands (fence `snap` in `RT-STATS`), a range that cannot fit is read live (`overflow_total`). `RT-STATS` adds `snap_kb` per frame and class, `copy_ms` (guest-thread copy time per frame) and `vtx_live` (vertex buffers over the size cap). With `NWIIU_RENDER_THREAD_VERIFY=1` the execute-time hash covers the copies, so it counts what the renderer actually reads. Default off. |
| `NWIIU_RENDER_THREAD_SNAP=2` | csrender stage 2d: as `SNAP=1`, but a draw copies only the bytes its shaders read. Once a (vertex, pixel, fetch) shader pair is translated, the render thread publishes what it reads (`runtime/snap_plan.h`): sampled texture slots (descriptor + sampler; word 0 of the other bound pixel slots for the cube-mask key), the referenced uniform-block vectors (clusters) and fetch-block prefixes, and per attribute buffer the stride span of the drawn index range (the span the vertex decode and its signature read). The guest plans its copies from that; a pair not yet published, or one whose draw fell to the software path, copies the `SNAP=1` set. `RT-STATS` adds `planned=` (share of draws planned), `unplanned=` per frame, `use_stale_total` (draws whose plan came from another shader content key: their unplanned bytes were read live) and `ranges=` per frame. With `NWIIU_RENDER_THREAD_VERIFY=1` it also takes a record-time copy of the `SNAP=1` set (256 MB shadow arena) and compares every renderer read with it: `read_check ... bad:` = draws per class where a read returned bytes the synchronous renderer would not have read (must be 0), `cover_miss:` = draws where a read of a bound range was not served by the copies (0 = the plan covers every read). The whole-range hash after `\|` is then an upper bound. Default off. |
| `NWIIU_RENDER_THREAD_SNAP_VTX_KB=<n>` | With `SNAP=1\|2`: largest vertex range copied per draw, KB (default 1024); larger ranges are read live and counted in `vtx_live`. |
| `NWIIU_RENDER_THREAD_SNAP_DESC=1` | csrender stage 2e, with `SNAP=1\|2`: texture, sampler, colour and depth descriptors (<= 0xB0 bytes) come from shared slots (`rthread::DescCache`, 16384 slots after the arena) instead of one copy per command. A use shares a slot only if its bytes equal the live bytes when the command is queued (memcmp); a guest rewrite gets a new slot and the old one stays with the queued commands until its last ticket completes. Addresses unused in a frame are unmapped at the swap. RT-STATS `desc(hit/fill/rewrite/miss per frame)`, `desc_mapped`; with SNAP=2 also `vtx_draws(range/whole/off)` (narrowed draws by vertex read mode). Default off. b2 12-05: VERIFY clean but slower than plain copies (copy 1.6 -> 2.0 ms/frame at the fountain), not promoted (design doc 9.9). |
| `NWIIU_SHADER_ASYNC=1` | Asynchronous shader builds (draws are skipped while pending; pairs with the loading card). |
| `NWIIU_NATIVE_MOVIE=1\|2` | Native movie path: 1 builds movie textures from the host decoded frame; 2 also presents the decoded frame directly. `NWIIU_NATIVE_MOVIE_MATRIX=bt601_full\|bt601\|bt709`, `NWIIU_NATIVE_MOVIE_GAMMA=<g>` (Color Splash measured: `bt601_full`, 2.2 unless `SCAN_SRGB` is on, in which case the movie skips its own power). |
| `NWIIU_TEX_BC_NATIVE=1\|2` | cscemu 2026-12-04 (Cemu-style, default off): sampled BC1/BC3/BC4/BC5 textures are uploaded as native GPU BC blocks (detile only, no CPU decode to RGBA8) when the RGBA8 path's component map is a no-op for the format, the size is whole blocks, the number format is unorm (sRGB BC1/BC3 as the RGBA8 path decides) and the GPU supports the format; anything else keeps the CPU decode. `1`: mipped textures get the guest's own BC mip levels (as Cemu and the console) instead of a GPU-generated chain; `2`: single-level textures only. `TEX-BC-NATIVE textures=` log lines count uses. |
| `NWIIU_TEX_SIG_FAST=1` | Texture signature reads sampled words in place (about neutral on paged memory). |
| `NWIIU_SWKBD_TEXT`, `NWIIU_SWKBD_TRACE` | WWHD name entry text / trace (with `NWIIU_SWKBD=1`). |
| `NWIIU_MSL_SAFE_MATH`, `NWIIU_DEPTH_RELAX`, `NWIIU_GPU_SYNC`, `NWIIU_GPU_BATCH_LIMIT`, `NWIIU_GLSL_DUMP_PS` | WWHD diagnostics added with the z-prepass investigation; leave off. |
| `NWIIU_MEMCPY_FAST=1` | pmspike2: the `memcpy` / `memmove` / `OSBlockMove` imports copy guest to guest in place (`GuestMemory::move_bytes`) instead of through a zero-filled 4 KiB bounce buffer (or byte by byte for OSBlockMove). The bytes are the same (memmove semantics) and so are the faults. It needs the arena memory (`NWIIU_GMEM_FAST`); with a memory trace env set it falls back to the old path. A/B 2026-11-30 NEUTRAL (swap-1000 cluster 199 -> 196 ms in the no-dump pair), so it is not in a profile. |
| `NWIIU_NATIVE_CHAIN=1\|2` | cschain F1 (2026-12-05, default off, runtime only): after a native dispatch returns, `Executor::run_slice` re-dispatches the next recompiled pc in a lean loop that makes the same tests in the same order (running, budget, registered native, pending patch bypass, block fits) without the diagnostic preamble; anything else goes back to the full loop. `2` also enters the block function itself instead of its shard dispatcher (needs a project generated with `--chain-blocks`; otherwise it behaves as `1`). Instruction counts at every block boundary and slice end are unchanged. Off while `NWIIU_DISPATCH_RING`, `NWIIU_WATCH_RANGE`, `NWIIU_OPEN_TRACE`, `NWIIU_OPEN_PROFILE` or `NWIIU_PC_SAMPLE` is set. |
| `NWIIU_BLOCK_CHAIN=1` | cschain F2 (2026-12-05, default off): in a project generated with `nwiiu-recompile --chain-blocks`, each block ends in guarded tail calls (`musttail`) into its static successors (branch/call target, fall-through) instead of returning to the dispatcher. Guard = executor present, the whole target block fits the remaining budget, no runtime patch on the target (`block_chain.h`). Imports and hookable addresses are never targets. Same diagnostic envs keep it off. Without `--chain-blocks` the generated output is unchanged. |
| `nwiiu-recompile --lean-guard` (profile `[generator] lean_guard = true`) | pm19 (2026-12-07, default off, generator flag, needs `--chain-blocks`): the chained tails of every block read one 16-byte global (`g_chain_gate`: gate flag + effective patch bracket) and call `chain_ok_lean` instead of loading `g_block_chain` and six patch globals through the GOT. Same decision as `chain_ok` for every budget / executor / patch set / `NWIIU_DISABLE_*` range (`chain_gate_test`, `chain_lean_test` = the whole chain parity suite over the lean fixture): 45 -> ~20 host instructions per block edge, static text of a 128-block shard -11.8 %. Runtime switches (`NWIIU_BLOCK_CHAIN`, `NWIIU_NATIVE_CHAIN`) are unchanged; a runner generated without the flag behaves as before. |
| (generator) `nwiiu-recompile --batch-accounting` | cschain F3 (2026-12-05, default off in the generator, on in `configs/color-splash.toml` `[generator]`; `--no-batch-accounting` / `--no-chain-blocks` generate the plain output, no env): blocks stop updating `cpu.pc` / `cpu.instruction_count` per guest instruction. The pc is a literal per instruction (stores nothing observes fold away), the count is added once at the block end (before the F2 tails test the budget), and an exception thrown inside a block (GuestFault, unaligned branch target, tw, ...) goes through a per-block handler that adds the instructions up to and including the faulting one and rethrows, so faults, HLE calls, slice ends and budgets see exactly the unbatched pc/count (`batch_accounting.h`). Generation-time only: there is no runtime gate (a gate would need both bodies). Combines with `--chain-blocks`. |

## Tools and diagnostics (default off)

| Gate | What it does |
| --- | --- |
| `NWIIU_PAD_SCRIPT=<file>` | Scripted input, lines `<swap> <buttons> <frames>` (`A`, `PLUS`, ...; left stick `LSU/LSD/LSL/LSR`, right stick `RS*`, or `LS:<x>:<y>`). Samples: `tools/wwhd-pad-*.txt`. |
| `NWIIU_PAD_SCRIPT_ONLY=1` | Opt-in VPAD automation isolation: ignore live host buttons/sticks and use only the pad script, with neutral input outside its intervals. Unset for normal keyboard play. |
| `NWIIU_HLE_TIME_PROFILE=1` | Bounded per-worker import timing: acquisition wait, handler wall duration and measured HLE-gate ownership. Excludes intervals released through host sleeps. Diagnostic overhead affects FPS; do not use timing-enabled runs as performance baselines. |
| `NWIIU_HLE_TIME_START_MS=<ms>` | Delay collection after each worker's first profiled import; default 0. At most 32 reports per worker, top 12 imports every two seconds. The thread field identifies the last reporting guest thread, not a grouping key. |
| `NWIIU_TEX_SAMPLE_CACHE=1` | Opt-in async texture validation: compare the existing signature samples exactly before reusing their hash. Keeps current sample coverage and invalidation behavior; split-page textures retain hashing. Bounded to 128 textures and at most 8 MiB of sample storage. |
| `NWIIU_SHARED_SHADER_CAPTURE=1` | Opt-in immutable shader program/descriptor captures reused after exact content comparison. Up to 128 cache entries and 16 MiB retained by the cache. Queued draws keep their own references. Snapshot byte statistics exclude reused storage and validation reads. |
| `NWIIU_CAPTURE_VTX_RANGE=1` | Opt-in async vertex capture using used vertex ranges and interleaved signature spans. Requires VTX_RANGE. Unsupported layouts, extreme ranges and vertex trace diagnostics retain full capture. Software-compatible first-buffer layouts remain fully captured. |
| `NWIIU_SNAPSHOT_LOOKUP_CACHE=1` | Opt-in 16-entry captured-block lookup cache for interleaved renderer reads. Cleared at each command bind; captured contents and live fallback remain unchanged. |
| `NWIIU_FRAME_DUMP=<dir>` | Dump the game scan target. `NWIIU_FRAME_DUMP_FROM` / `_TO` = swap window, `NWIIU_FRAME_DUMP_CROP=x,y,w,h` = sub-rectangle (guest pixels). Always use a window and crop; unwindowed dumps fill the disk. |
| `NWIIU_PRESENT_DUMP=<dir>` | Dump the composited window frame (shows the loading card). |
| `NWIIU_TARGET_DUMP`, `NWIIU_DRAW_INPUT_DUMP`, `NWIIU_EXIT_SWAP`, `NWIIU_SWAP_LOG` | Render-target dumps, draw input dumps, exit after a swap count, per-swap log. |
| `NWIIU_VTX_CACHE_VERIFY` | Verify every vertex-cache use (diagnostic). |
| `NWIIU_DL_TIME_PROFILE=1` | Bounded display-list replay wall-time report: top eight commands by self time every two seconds, from swap 6,000, up to 64 reports per worker. Inclusive time also contains nested list calls. |
| `NWIIU_PREPARED_DL=1` | Opt-in typed replay for ten builtin shader/uniform/texture/attribute bindings. Uses the same checked state helpers as HLE; keeps payload writes, draw handling and all other commands on their existing paths. Off by default; not a claimed FPS gain. |
| `NWIIU_PREPARED_DL_STATS=1` | Count typed and generic replay commands; report every 100 swaps. Tracing these counters does not enable typed replay. |
| `NWIIU_PREPARED_DL_CONTROL_FILE=<path>` | Local comparison controller, read at most once per swap when a list replays. Exact tokens `baseline` / `prepared`; missing, empty or invalid content retains the previous mode. Both modes render complete frames. Optional uniform/render/shader/alpha tracing forces generic handlers to preserve diagnostic behavior. |
| `NWIIU_CAPTURE_TIME_PROFILE=1` | Bounded draw-capture stage timings from swap 6,000: preparation, range/texture collection, nested signature checks, snapshot finalization and enqueue. Up to 64 two-second reports. |
| `NWIIU_DEPTH_COPY_VIEW=1` | Experimental contiguous source view for CPU depth-to-texture copies; avoids source staging, retains destination staging and falls back for fragmented/callback memory. Default off. |
| `NWIIU_TEX_GUEST_MIPS=1` | With `NWIIU_TEX_MIPS`: static 2D textures upload the guest's own (authored) mip levels 1..n instead of a GPU-generated chain (per-level 2D -> 1D tile-mode degrade from the addrlib layout). Any level that cannot be laid out or decoded keeps the generated chain (`TEX-GUEST-MIPS fallback` line). Default off. |
| `NWIIU_TEX_MIPS_LOG=1` | One `TEX-MIPS` line per created static texture: guest mip count, host levels, guest levels uploaded. |
| `NWIIU_TILE_LEGACY=1` | A/B only: the pre-2026-11-30 micro-tile orders (renderer: 32 bpp order for 8/16 bpp texels; GX2CopySurface/scan: 32 bpp order for 8/64/128 bpp and a 32 bpp macro tile). |
| `NWIIU_VISUAL_TRACE_FMT=<hex>` | Diagnostic: with `NWIIU_VISUAL_TRACE`, only print draws whose colour output 0 has this GX2 format (e.g. `1` = R8 paint masks), so long swap windows stay small. |
| `NWIIU_TEX_DUMP_DIR=<dir>` | Diagnostic: write every decoded static texture (level 0, RGBA8) as `<dir>/tex_<image>_<w>x<h>_<fmt>.pam`. Game-derived output; keep it on the run box. |
| `NWIIU_INSTANCE_FETCH=1` | Instance-rate vertex inputs (fetch shader FETCH_TYPE instance) read instance 0's element for every vertex instead of element[vertex]. The renderer still draws one instance. Fixes screen-wide "beam" streaks from Color Splash effect quads. On in the color-splash profiles. |
| `NWIIU_INSTANCING=1` | Opt-in, with `NWIIU_INSTANCE_FETCH` and `NWIIU_VTX_RANGE`: draws with more than one instance are expanded on the CPU. Per-vertex streams repeat, instance element k fills instance k's vertices, and indices are copied with a vertex-count offset. Capped at 1024 instances and 1M vertices. Shaders still see instance ID 0. |
| `NWIIU_FRAME_COST=2` | cscemu diagnostic: as `NWIIU_FRAME_COST=1` (with `NWIIU_FRAME_TIMES`), plus one `FRAME-COST-WIN swap= frames=30` line per 30 frames with every bucket and every guest thread's slice time averaged in ms per frame (`thr=ADDR:ms,...`, top 12), a steady-state per-guest-thread time census. |
| `NWIIU_GUEST_CENSUS=1` | cshotspot diagnostic, with `NWIIU_FRAME_COST=2`: appends ` gc=THREAD:ins/disp/fb/hle/interp/slices/gx2ms/hlems,...` to each `FRAME-COST-WIN` line: per guest thread and per frame, guest instructions, native dispatches from `Executor::run_slice` into generated dispatchers, native fallbacks, HLE import calls, interpreter steps, scheduler slices, and wall ms inside gx2 / other import handlers (two clock reads per import call while on). Flushed once per slice. Default off. |
| `NWIIU_HOSTPC_SAMPLE=<from>-<to>` + `NWIIU_HOSTPC_SAMPLE_FILE=<path>` | cshotspot diagnostic (macOS): flat profile of host program counters between two swap numbers, by an `ITIMER_PROF` signal every `NWIIU_HOSTPC_SAMPLE_US` microseconds of process CPU time (default 200). Writes `<unslid pc> <main thread 0/1> <count>` rows at `<to>`; map them with `atos -i` (`tools/experiments/hotspot/hspc.py`). Leaf pcs only. Never in a speed measurement. Default off. |
| `NWIIU_HLE_CENSUS=1` | gx2lean diagnostic, with `NWIIU_FRAME_COST=2` (+ `NWIIU_FRAME_TIMES`): wall time per import handler (guest thread + import address) and the `draw` bucket time inside it, so wall minus draw = the handler's non-draw cost. Appends ` hcw=NAME@THR:calls/wall/draw,...` (ms per frame, top 16 by non-draw) and ` hcwsum=wall/draw` to each `FRAME-COST-WIN` line, and ` hc=...` (that frame, top 8) to each `FRAME-SPIKE` line. Two clock reads and a locked map update per import call: never in a speed measurement. Default off. |
| `NWIIU_SCAN_COPY_FAST=1` | heapscan 2026-12-05 (default off; set by `color-splash-fast` since csc3pair 2026-12-05, `=0` opts out): GX2CopyColorBufferToScanBuffer CPU work, byte-identical. The guest scan-buffer write (with `NWIIU_SCAN_COPY_TABLE`) de-tiles straight from the guest colour image into the guest scan buffer through `checked_span` (no read copy, no zeroed scratch, no write copy; pitch padding zeroed per row) in 4 row bands on the libdispatch pool; it steps aside when the two ranges overlap, the memory has no `NWIIU_GMEM_FAST` arena, or a memory write trace is on. The renderer's async readback sRGB encode writes into the reused scan pixel buffer (no per-frame allocation + zero fill) in 4 bands. `scan_copy_fast_test`. |
| `NWIIU_GPU_TIME=1\|2` | cscombo3 diagnostic (default off): GPU execution time per frame (Metal). Every committed `MTLCommandBuffer` (SDL_GPU, MetalFX, ...) gets a completed handler (one swizzle of `commit`, installed only with the env set; startup line `GPU-TIME hook=`), tagged with the frame of the next swap (FT numbering) and reported 6 swaps later. `1`: one `GPU-TIME-WIN swap= frames=30 gpu_ms= gpu_p95= busy_ms= busy_p95= cbs= late=` line per 30 frames (`gpu_ms` = sum of `GPUEndTime - GPUStartTime`, `busy_ms` = union of the intervals). `2`: also `GT swap=<n> gpu_ms= busy_ms= cbs=` per frame, to score in the FRAME-COST-WIN windows. `runtime/gpu_time.h`, test gpu_time_test. |
| `NWIIU_GPU_ENC=1` | csgpu diagnostic (default off, needs `NWIIU_GPU_TIME=1\|2`): GPU time per Metal encoder. Timestamp counter sample buffers (stage boundary) on every render / compute / blit encoder of the process; draws counted per pipeline (`vs/ps` tag set while the renderer creates the Metal pipeline; MetalFX encoders tagged `mfx` / `mfx-k`). Per 30 frames: `GPU-ENC-WIN swap= frames= enc= span= vtx= frag= top=<kind:sig>:<ms/f>:<vtx/frag ms/f>:<n/f>,...` (sig = size, colour/depth pixel formats, load/store actions per attachment) and `GPU-PIPE-WIN ... top=<vs/ps>:<est ms/f>:<draws/f>:<solo ms/f>` (est = each pass's fragment time split by draw count; solo = passes drawn with that pipeline only). `NWIIU_GPU_ENC_DETAIL=<lo>-<hi>`: one `GE swap=` line per frame with every encoder. `runtime/gpu_enc.h`, test gpu_enc_test. |
| `NWIIU_PASS_TRACE=<lo>-<hi>[,<lo>-<hi>..]` | gbuf diagnostic (default off): per stream batch (one command buffer) in the swap range, `PT swap= b= why=<flush trigger> ent= draws= bytes= res=` then one line per step: `PT  P <colour ids>\|d<depth id> <w>x<h> ls=<load+store per attachment> n=<draws> samp=<sampled ids> end=<why the pass ended>`, `PT  K <src>-><dst> <w>x<h> why=rtsnap\|dsnap\|gx2copy\|dcopy` (one blit encoder each), `PT  X/Z <id>` (standalone clears); `PB swap= <kind> id= bytes=` for blits outside the stream (texture uploads, mips, downloads, the upload batch). Also prints `GPU-FLUSH-WHY` (flushes by trigger per 30 frames). Stream triggers: `full` (`BATCH_FLUSH` count), `limit` (`NWIIU_GPU_BATCH_LIMIT`), `bytes` (24 MB staged), `cap` / `align` / `frame` (`BATCH_PASS_ALIGN` hard cap / due batch at a pass break / due batch at frame end), `download`, `upload` / `release` / `ref` (a pending entry uses the texture), `idle`, `ext` (any other caller, e.g. the MetalFX GPU-input present). Ids are per-process handle numbers. `runtime/gpu_pass_trace.h`, test gpu_pass_trace_test; summary tool `tools/experiments/gbuf/gbtrace.py`. |
| `NWIIU_BATCH_PASS_ALIGN=1\|<n>` | gbuf switch (`GPU_BATCH=2`; default off, ON in `NWIIU_PROFILE=color-splash-fast` since 2026-12-06, `=0` opts out): when the `NWIIU_BATCH_FLUSH` limit is reached the batch is flushed before the next draw that starts a new render pass (or before the next clear / copy), never in the middle of a pass, so a long pass (720p MRT G-buffer, 5 colour targets + D32S8) is no longer split into several encoders that each load and store every attachment. A due batch is also flushed at frame end (after the swap), so it never carries into the next frame. Hard cap `<n>` entries (`1` = 2048, clamped to `BATCH_FLUSH`..8192) and 24 MB of staged data still flush at once. Exact (same draws, same order). Test gpu_loadstore_test. b2 M5 Pro fountain: with `NWIIU_MSL_SCALAR_REGS=1` GPU busy 7.30 -> 6.51 ms/frame and guest render work -0.9 ms, pacing unchanged; without the register fix the late start of the long passes pushes frames over 34 ms from 2 % to 10 %, so use it only together with the register fix: on Metal, pass-align on with `NWIIU_MSL_SCALAR_REGS` off prints one `GPU-STREAM warning` line at startup (log only). A/B note: when testing `NWIIU_MSL_SCALAR_REGS=0`, also set `NWIIU_BATCH_PASS_ALIGN=0`. `<n>=512` saves about as much GPU but no CPU. |
| `NWIIU_RT_LOADSTORE=1` | gbuf switch (default off, `GPU_BATCH=2`): per batch, an attachment whose next touch in the same batch is a clear (or a pass that clears it on load) gets store action DONT_CARE (colour per target, depth and stencil per aspect). Only provably dead content: sampling, copies and the end of the batch keep STORE. `apply_store_policy` in `runtime/gpu_stream.h`, test gpu_loadstore_test (3000 random streams, poison simulation). Prints `RT-LOADSTORE` per 30 frames. Color Splash fountain: 3.6 dont-care stores/frame, no measurable GPU change. Not in any profile. |
| `NWIIU_COPY_DEDUP=1` | gbuf switch (`GPU_BATCH=2`; default off, ON in `NWIIU_PROFILE=color-splash-fast` since 2026-12-06, `=0` opts out): a texture copy identical to one still pending in the batch (same source, destination and region) with no write to either texture since is skipped (one blit encoder each). Only the last 64 batch entries are searched (an older identical copy is recorded again). `Stream::repeats_pending_copy`, test gpu_loadstore_test. Prints `COPY-DEDUP swap= frames=30 skipped=`. Color Splash fountain: the end-of-frame GX2CopySurface is issued twice, 1.1 copies/frame skipped, GPU -0.1 ms. `NWIIU_COPY_DEDUP=2` (pm18 2026-12-07, default off, exact): also repeats a copy across draws that cannot write its depth/stencil source (no depth write, no stencil test with a non-zero write mask); measured +~0.2 skipped copies per frame at the fountain, no GPU-time change, so not in any profile. |
| `NWIIU_FRAME_TRACE=<lo>-<hi>` | csgpu diagnostic (default off, with `NWIIU_FRAME_TIMES`): one `FTR swap= ms= rt_busy= rt_cmds= gwait= swap_ms= <frame-cost buckets>` line per frame in range: render-thread busy ms and commands, guest-thread fence waits, time in `swap()` (pacing / present), plus the `NWIIU_FRAME_COST` buckets of that frame. |
| `NWIIU_STREAM_LRU=0` | cslru 2026-12-05 (default ON, exact): `=0` restores the old linear-scan eviction in the vertex-stream cache (`drawprep::StreamCache`). The default keeps an intrusive touch-order list (find-hit = splice to back, insert = push_back, evict = pop front), which picks the identical victim in O(1) (`gx2_draw_prep_test` runs the old bookkeeping side by side). Box 3 Color Splash plaza entry frame 92 -> 56 ms. |
| `NWIIU_DL_SLOW=<ms>` | hitch2 diagnostic (default off): one `DL-SLOW swap= list= cmds= wall= cpu= pre= wr= maxcmd= top=` line per display-list replay (GX2CallDisplayList / GX2DirectCallDisplayList) whose wall time is >= `<ms>`: wall vs this thread's CPU time (wall >> cpu = blocked or descheduled), `pre` = list reservation before the first command, `wr` = payload / stack writes, `top` = the three slowest commands (wall); an arena-exhaustion call adds ` arena=exhausted:,free_blocks:,lists:,quarantine:,retire:,coalesce:(xN),pressure:` (ms). Also prints `DL-RETIRE swap= ms= lists= free_blocks=` for the periodic idle-list retirement when it takes >= 1 ms. Per-call thread CPU time is a syscall: expect a few hundred microseconds of overhead per replay, never in a speed measurement. `runtime/dl_slow.h`, test dl_slow_test. |
| `NWIIU_DL_ARENA_FAST=1` | hitch2 2026-12-06 (default off; ON in `NWIIU_PROFILE=color-splash-fast` since 2026-12-06, USER-approved, `=0` opts out): display-list replay arena free blocks merged with their neighbours when a block is returned (`runtime/display_list_arena.h`), idle-list retirement returns its blocks in one sorted pass and tests bindings against a pre-gathered range. Removes the stop-the-frame coalesce (copy every free block, sort, rebuild the multimap) and the per-list binding scan that ran once per ~100 swaps inside one GX2CallDisplayList at the fountain (5-23 ms, 40-55k lists). Blocks only place replay payload bytes in a scratch window no guest code reads. The one-pass bulk retirement is inactive with the render thread on; the win is the coalescing on free and the range-gated binding scan. Startup line `dl-arena: fast=<0|1> (env|profile|default)`. Tests dl_arena_test, plus gx2_runtime_test and gx2_render_live_test re-run with the switch on. |
| `NWIIU_HEAP_FREE_FAST=1` | hitch2 2026-12-06 (default off, needs `NWIIU_HEAP_FAST=1`): `MEMFreeToExpHeap` merges the freed block into its free neighbours in place and reuses the list position (one search instead of four). Same final lists and dirty set: `heap_replay --fast both` over the 384k-op route oplog = 0 mismatches, MEM2 image identical; `heap_fast_test` re-run with it on. Measured only in replay: 297 -> 270 ns/free, mass-free frame heap work 14.8 -> 13.6 ms (about -1 ms); too small to move the frame, not recommended for the profile. |
| `NWIIU_HEAP_OPLOG=<path>` | heapscan diagnostic: binary log (44-byte records, `runtime/heap_oplog.h`) of every expanded-heap create / destroy / alloc / free / resize with arguments, result, host wall ns, free / used block counts and the free blocks an alloc examined, tagged with the swap number; replay offline with `heap_replay`. Never in a speed measurement. Default off. |
| `NWIIU_HEAP_FAST=1` | heapscan 2026-12-05 (default off, ON in `NWIIU_PROFILE=color-splash-fast` since hitches 2026-12-06, `=0` opts out; whole-route b2 oplog replay 382,528 ops: results + MEM2 image identical): expanded-heap HLE (MEMAllocFromExpHeapEx / MEMFreeToExpHeap / MEMResizeForMBlockExpHeap and the default-heap wrappers) on chunked lists (`runtime/heap_chunks.h`: 64-128-element sorted chunks with a per-chunk maximum free size) instead of the flat free vector and the `std::map` of allocations. Same first-fit order (a chunk is skipped only when none of its blocks can hold the request and none can fault in `align_up`), same splits, coalescing, delta-mirror dirty set and header-shadow rule, so addresses, guest block headers and free-list order are identical (`heap_fast_test`, `heap_replay --fast both`). Applies to heaps created after start-up (the MEM2 default heap stays on the old lists). |
| `NWIIU_GX2_LEAN=<parts>` | gx2lean: cheaper GX2 / import handler entry on the guest thread. `1` / `all` = every part, or a comma list: `record` (display-list recorder reads the live context instead of a full CPUContext copy per recordable GX2 call; precomputed payload kind; the recording buffer keeps its capacity; one map lookup per GX2EndDisplayList), `replay` (generic display-list replay reuses a per-depth scratch context and resets the registers a handler can see instead of zero-building a context per command), `copydl` (raw PM4 shader lists in GX2CopyDisplayList / GX2CallDisplayList: one bulk read of the list words, decode reused while the words are unchanged, handler index by name, and the `NWIIU_SYNTH_FAST` shader-object cache compares the program bytes in place instead of copying and hashing them), `import` (per-thread direct-mapped pc cache in front of the two `std::map` lookups per import call). Same handlers, arguments and results (gx2_lean_test). Default off. |
| `NWIIU_IMPORT_CENSUS=<lo>-<hi>` | With `NWIIU_FRAME_COST=1` + `NWIIU_FRAME_TIMES=1`: counts import calls whose return address (lr) is in the hex range `[lo, hi]`, per call site, and appends ` census=LR:n,...` to each `FRAME-SPIKE` line. Shows how often a guest loop goes round (its lock / unlock / sleep imports) without a regenerated export. Up to 32 call sites. |
| `NWIIU_PC_SAMPLE=<us>` | With `NWIIU_FRAME_COST=1` + `NWIIU_FRAME_TIMES=1` (cooperative scheduler): a host thread samples the running guest thread's block pc and lr every `<us>` microseconds; each `FRAME-SPIKE` line gets ` pcs=THREAD:PC<LR:n,...` (top 8). A pc in the import range (`C000xxxx`) means the time is inside that HLE import. `NWIIU_PC_SAMPLE_TOP=<n>` (1-512) widens the list for an offline per-function roll-up. |
| `NWIIU_FRAME_TIMES=1\|2` | `1`: a `FRAME-SPIKE swap= ms=` line per frame over 50 ms and a `FRAMETIMES` summary. `2`: also one `FT swap=<n> ms=<x>` line per frame (present-to-present), so a route window (swap range) can be scored offline as p50/p95/p99. Logging only. |
| `NWIIU_UPSCALE_DEFER=1` | With `NWIIU_UPSCALE=metalfx` + `NWIIU_UPSCALE_ZEROCOPY=1`: the MetalFX upscale is committed without a main-thread `waitUntilCompleted`; each frame presents the previous ring slot (waited on, normally already complete). One frame of present latency; the first frame repeats once. On in `color-splash-fast` (USER-approved, +1 frame latency); `NWIIU_UPSCALE_DEFER=0` turns it off; off in other profiles. |
| `NWIIU_UPSCALE_GPU_INPUT=1` | cspresent 2026-12-04 (default off; set by `color-splash-fast` since csc3pair 2026-12-05, `=0` opts out). With `NWIIU_UPSCALE=metalfx` + `NWIIU_UPSCALE_ZEROCOPY=1`, the Metal backend and the vendored `tools/sdl-patched` SDL: MetalFX shares SDL_GPU's MTLDevice/queue and reads the TV colour target itself (a compute pass does the scan sRGB encode), so the 1x GPU->CPU readback, CPU encode and upload of every presented frame go away; the IOSurface ring is drawn by the SDL renderer as before (overlays unchanged). With `NWIIU_UPSCALE_DEFER=1` the upscale is committed behind the frame's draws and the previous slot presented: no main-thread wait, one frame of present latency (the readback path with `NWIIU_SCAN_ASYNC` + DEFER has one more). Without DEFER the main thread waits for the frame's whole GPU work. Stock SDL / Vulkan / unsupported scan transfer: the ZEROCOPY path (startup lines `SDL-METAL-HANDLES patched=` and `METALFX gpu-input ... defer=`). |
| `NWIIU_TEX_UPLOAD_BATCH=1` | cspresent 2026-12-04 (default off; set by `color-splash-fast` since 2026-12-05, plaza max 76 vs 83-87 ms, fountain neutral; `=0` opts out): texture uploads (`upload`, guest mip levels, native BC levels) are staged into one persistent transfer buffer (mapped with cycle, so SDL_GPU rotates its backing buffers while a batch is in flight) and submitted together (one command buffer: base copies, mip generations, guest levels) right before the next GPU submission of any kind, which keeps the queue order of the unbatched path. A texture already staged or a full buffer submits first; uploads larger than the buffer go direct. `NWIIU_TEX_UPLOAD_BATCH_MB=<1..256>` (default 16). `TEX-UPLOAD-BATCH` lines count batches/ops. |
| `NWIIU_TEX_PRELOAD=1` | csplazapre 2026-12-05 (default off; ON in `NWIIU_PROFILE=color-splash-fast` since 2026-12-06 with `NWIIU_TEX_PRELOAD_MB=8`, USER-approved, `NWIIU_TEX_PRELOAD=0` opts out; the first play records each first use in the use list `textures.nwtl` and can already preload keys recorded earlier in the same session; a missing or old-version journal preloads nothing): sampled textures are decoded before their first draw. `GX2InitTextureRegs` announces each texture; at the next swap the renderer snapshots the image bytes of single-sample 2D textures that are not render targets (R8, RGBA8, BC1/3/4/5) and decodes them on worker threads (`NWIIU_TEX_PRELOAD_THREADS`, default 2). It then creates and uploads them under the normal texture-cache key and content signature, within `NWIIU_TEX_PRELOAD_MB` (default 32; 8 in the fast profile; `=0` or an invalid value means the 32 MB default) of decoded bytes per swap. A texture whose bytes changed since the snapshot (signature), whose descriptor moved, or that a draw already used, is dropped. The normal signature check refreshes a preloaded texture that the guest rewrites later. `=2` is trace only (no decode): it counts how many first uses an init announced, and how many swaps ahead. `TEX-PRELOAD` lines every 60 swaps. |
| `NWIIU_TEX_PRELOAD_LIST` | hitches 2026-12-06: the use list that `NWIIU_TEX_PRELOAD=1` filters by is a journal, like the pipeline journal. Unset = `<shader cache dir>/textures.nwtl` (per title profile): every first use of a texture appends its content key (signature + surface parameters, no address); keys are buffered and appended once per swap. The first session records and preloads nothing; later sessions preload only textures earlier sessions drew. Version header (`# nwtl v1`): another version starts a new list, a headerless 12-05 list is read as is, a write cut mid-line loses that line only, at most 65536 keys. `=<file>` another journal, `=all` no list (every eligible announced texture: about 1.9 GB of RGBA on the plaza route, diagnostic), `=0` nothing preloaded or recorded; no shader cache and no list = nothing preloaded. One `TEX-PRELOAD-LIST mode= keys= path=` line at the first swap. Local data, never shipped. |
| `NWIIU_TEX_PRELOAD_PREFILTER=0` | texpre 2026-12-06: turns off the swap-time prefilter of `NWIIU_TEX_PRELOAD` (default on with the preload). The prefilter skips the content signature for an announced texture whose shape (size, format, mode, swizzle, pitch, component map; recorded next to each key in `textures.nwtl`) no listed texture has, and for one that failed the list check at the same address and shape within the last 300 swaps. Exact: a skipped texture is decoded at first use with the normal signature check. A journal recorded before shapes existed turns the shape test off until you delete `textures.nwtl` (nothing re-records it). |
| `NWIIU_TEX_PRELOAD_US=<n>` | texpre 2026-12-06: wall-clock budget in microseconds for the swap-time work of `NWIIU_TEX_PRELOAD` per swap (default 400; 0 = unlimited). The preload runs after the flip on the paced path, so time it spends adds to that frame: a 1-3 ms swap showed as a 34-36 ms frame (frames > 34 ms doubled). The announcement scan gets half of it, the checks and uploads the rest; work past the budget stays queued for the next swaps (always at least one item per phase). `NWIIU_TEX_PRELOAD=1` also logs `scan_ms`, `adopt_ms`, `slow_swaps` and `deferred=scan/adopt` in the `TEX-PRELOAD` line; `NWIIU_TEX_PRELOAD_SLOWLOG` (on for any value, including `0`) prints one line per swap that spent over 0.5 ms. |
| `NWIIU_TEX_PRELOAD_AGE=<n>` | pm18 2026-12-07 (default 3600 with `NWIIU_TEX_PRELOAD=1`; `0` = never): an adopted texture that is not drawn for more than n swaps is released exactly like a stale one (GPU texture freed, entry erased, bytes subtracted) and decodes normally at a later first use; the sweep runs every 64 swaps, so it lives n+1 to n+64 swaps. Keeps the adopted-but-unsampled cap from filling over a long session; `aged=` in the `TEX-PRELOAD` line counts releases. |
| `NWIIU_FS_READ_BULK=1` | hitches 2026-12-06 (default off, ON in `NWIIU_PROFILE=color-splash-fast` since 2026-12-06, `=0` opts out): `FSReadFile` / `FSReadFileWithPos` copy each read into guest memory with one validated memcpy per 1 MiB chunk (`GuestMemory::write_bytes_bulk`) instead of a checked `write8` per byte from 4 KiB stream reads. Color Splash reads whole resource archives in one call (up to ~12.8 MB); the byte loop costs ~2.5 ns per byte on the cooperative guest host thread (`fsread` 23-41 ms in the post-load frame at swap ~1264). Same bytes, destination, transfer count and short-read rule; memory without an arena, a memory trace env or a range that would fault takes the byte loop (same partial write and fault). Test `fs_read_bulk_test`. |
| `NWIIU_SHADER_CACHE_PAGEIN=1\|all` | csplazapre 2026-12-05, scoped by hitches 2026-12-06 (default off): when the shader cache opens, one background thread reads the cache files that play loaded in earlier sessions, so translation loads during a scene load hit the OS file cache on a cold machine. Every `tr/` / `st/` load that hits outside the startup prewarm appends its cache-relative path once to `<cache dir>/pagein.nwpi`; the next open pages in exactly those (b2 route: 72 files, ~9 MB); entries whose file is gone are pruned by that page-in (journal rewritten), and at 65536 entries new loads stop being recorded with one `SHADER-CACHE-PAGEIN-FULL` line. `=all` reads every file under `tr/`, `st/`, `msl/` instead (12-05 behaviour; 692 MB on a shared rig cache). Cap `NWIIU_SHADER_CACHE_PAGEIN_MB` (default 512). Nothing is parsed. One `SHADER-CACHE-PAGEIN mode= listed= files= mb= ms= pruned=` line. Cold page cache on b2: play-time translation loads 14 ms -> 60 ms over the route without it. |
| `NWIIU_RESIDENT_GEOMETRY=1` | Synchronous renderer: keep immutable decoded vertex vectors resident in GPU buffers across batches and frames (the `resident-geometry` capture experiment, 64 MiB / 8192 entries, `GPU-RESIDENT` lines every 30 frames) without that experiment's stage-profile timing. A capture-experiment control file, when set, still decides. Off by default. |
| `NWIIU_IDLE_WAIT_CENSUS=1` | Diagnostic (paced runs): each idle jump's host sleep is charged to the earliest sleeping guest thread (`s:THREAD@LR`, the sleep call's return address) and to every thread blocked on a wait object (`b:THREAD@OBJECT`), plus `w:THREAD@N` (remaining guest sleep ~2^N us) and one `IDLE-WAIT-THREAD` name/entry line per thread; an `IDLE-WAIT total_ms= jumps=` line with the top 12 rows every ~2 s. Off by default. |
| `NWIIU_VSYNC_GRACE_US=<us>` | Paced runs (1..8000, else off): a `GX2WaitForVsync` arriving at most `<us>` after the latest vblank counts it as reached and moves the vblank grid to now (variable-refresh style), so a frame that misses its vblank by ~1 ms no longer waits a whole extra vblank (34 ms -> 34 ms instead of 50 ms). Each vblank counts once: a wait right after an earlier wait returned still waits a whole vblank. `PACE-STATS grace_hits=` counts uses. On at 4000 in `color-splash-fast`; off in other profiles. |

`NWIIU_CAPTURE_EXPERIMENT_FILE=<absolute path>` enables a development-only live
capture comparison. The guest side reads its first word once per swap: `baseline`
uses ordinary capture, `measure` samples 256 draws (one in 61), and `shader-reuse`
uses the existing exact-validated immutable shader capture cache. `vertex-reuse`
compares full bound vertex buffers and shares unchanged immutable captures,
with at most 512 entries / 64 MiB retained and 4 MiB per range. Unsupported,
partially mapped or oversized ranges keep ordinary capture. It applies to the
full-buffer path; independently enabled used-range capture keeps its own path.
Shader reuse stays independent. This is an opt-in experiment, not a default.
Missing/unknown
contents select baseline. Replace the file atomically when switching modes.
No controller file is read unless this variable is set. Existing
`NWIIU_SHARED_SHADER_CAPTURE=1` remains independent and must be unset for an
ordinary baseline comparison. Switching back does not discard queued captures.

`CAPTURE-BYTES` and `CAPTURE-CLASS` attribute actual copied local blocks to
shader, vertex, index, uniform, texture, descriptor and sampler requests. Blocks
requested by multiple classes count once in `overlap`; `unknown` reports blocks
not tagged by a request. Exclusive classes + overlap + unknown equal copied
bytes. `requested` counts raw requested bytes, including duplicates and failed
ranges. Measurement is bounded and should be excluded from FPS windows.
Mode transitions report shared-cache hits, misses, newly copied bytes and byte
ranges offered to exact comparisons (not hardware-measured read bandwidth).
With the controller enabled, `CAPTURE-FOCUS` logs SDL input-focus changes.
Use fixed-camera, focused, stationary windows after warmup, with timing profiles
off, when comparing baseline and reuse. The controller is not enabled by default.

`NWIIU_GRAPHICS_PROFILE_START_SWAP=<count>` delays both display-list and draw
capture timing until that guest swap. Default is 6000; zero starts immediately.
The existing strict count parser rejects signed, overflowing or trailing-junk
values and retains the default. Report limits remain unchanged (64 per existing
profiler scope). Use with `NWIIU_DL_TIME_PROFILE=1` and/or
`NWIIU_CAPTURE_TIME_PROFILE=1` to avoid exhausting reports before a later scene.
These are CPU wall-time diagnostics and do not directly measure GPU execution.

`NWIIU_DL_INDEX_SCRATCH=1` enables an experimental replay-index scratch path
(default off). It reserves 16 MiB within the existing replay mapping, preserving
the stack-argument page, and uses the remaining arena for persistent payloads.
Each active replay reserves its largest index payload, reusing it across that
list's draws; nested replays get disjoint ranges. Scratch shortage or oversized
indices use the original per-list path. Synchronous rendering dispatched to
another host thread also uses the original path. Async draws must fully capture
their index range before queueing; a missing capture fails instead of falling
back to live scratch. Recorded host index vectors remain intact. Descriptors,
uniform payloads and the 120-swap retirement heuristic retain their existing
policies. `index_scratch_reserved` reports the extra fixed reservation separately
from resident list bytes in class diagnostics. This is an opt-in experiment,
not yet a validated fix for the manual transition or a gameplay FPS improvement.

`NWIIU_DL_ARENA_CLASSES=1` enables allocation-class diagnostics. It reports on
replay at most every 300 swaps (32 periodic reports per runtime), plus allocation
failure. `DL-ARENA-CLASS` separates index, uniform, descriptor, register-struct
and other host payload bytes, including the subset belonging to resident lists.
`DL-ARENA-CLASSES` reports actual reserved capacity separately, host alignment
padding, free space, largest hole, tail and current pixel-texture/color bindings
into live reservations. `DL-ARENA-BIN` bins resident list capacities at 256 B,
4 KiB, 64 KiB and 1 MiB, and ages at 0, 30, 120 and 240 swaps. Failure emits at
most 16 `DL-ARENA-BOUND` details. The failed list's returned old allocation is
excluded from resident totals. Bindings in saved contexts and missing async
captures are not tracked; this diagnostic is not a lifetime proof. Re-recorded
lists can retain an older reservation until replay, so resident payload bytes
describe current host commands, not necessarily the bytes staged in that block.
Presence enables the flag (including a value of `0`); unset to disable. Scanning
adds diagnostic overhead; do not use this run as an FPS baseline.

Malformed numeric values are rejected (treated as off or the default) rather than
wrapped; `NWIIU_TRANSLATION_CAP` and `NWIIU_BATCH_FLUSH` parse strictly.

`VERTEX-REUSE` mode transitions report cumulative hits, misses, comparison-range
bytes, newly cached bytes and fallbacks. Cached bytes and retained limits exclude
older captures still owned by queued commands. Comparison bytes are not measured
hardware bandwidth. The baseline remains ordinary full vertex capture.

The live controller also accepts `profile`, bounded to 120 guest swaps after
entry. It enables the existing capture-stage timers and per-command render
timing selection, preserved in the queued command. `RENDER-COST` reports
30-swap aggregates for GPU draw preparation, nested uniform construction and
nested host graphics recording/submission, plus clear/depth/scan/swap handling.
These are host wall durations (including preemption), not GPU timestamps.
Uniform and submission time are included in draw time and must not be added
again. Capture texture/signature clocks likewise nest inside collection.
Diagnostic FPS is not a baseline. Return the mode file to `baseline` after
collection; timing automatically stops after the 120-swap bound regardless.

Live `uniform-reserve` reserves the full known uniform table capacity, including
block/fetch words and room for the pixel alpha-test vec4, before copying register
words. It changes allocation/copy work only and is opt-in through the controller.
Selection is captured per command; baseline retains the original allocation path.
It is independent of shader/vertex reuse. Gameplay benefit requires comparison.

The temporary `guest-profile` mode and executor hooks were removed after the
bounded investigation because disabled-path overhead was measurable. Historical
GUEST-COST logs are local evidence only; the current binary has no such mode.

`stage-reuse` enables reuse of already-staged immutable decoded vertex vectors
within one GPU batch, bounded to 256 owners. Guest content validation is unchanged.
`stage-profile` combines reuse with the 120-swap profile; ordinary `profile` logs
duplication opportunities while retaining baseline copies. `GPU-STAGE` reports
30-frame staged/uploaded byte totals and repeated/saved immutable vertex bytes.
`GPU-BATCH`/`GPU-PASS` and Metal debug groups cover at most 256 batches per trace
activation. Baseline bypasses reuse and tracing; timing runs are not FPS results.

## PC sampling safety update (2026-12-01)

`NWIIU_PC_SAMPLE` now samples owned PC/LR/thread snapshots published at executor
boundaries. It does not read live CPU fields from the sampler thread. A sample
identifies an import/interpreter step or generated dispatcher entry; chained
blocks inside that dispatcher are not individually identified. The sampler joins
at shutdown, and slice scopes remove targets on returns and exceptions. Historical
live-PC histograms have different resolution and must not be compared directly.

### Synchronous upload-cache experiment (2026-12-01)

`NWIIU_CAPTURE_EXPERIMENT_FILE=<local file>` also accepts `stage-profile` and
`stage-reuse` during synchronous rendering. `stage-profile` measures duplicate
immutable vertex uploads; `stage-reuse` reuses their batch-local upload offsets.
Both enable renderer timing/traffic diagnostics. Write `baseline` to restore
the ordinary path. With no control file, reuse is off. No launcher default
changed. The fountain test saved ~2.2 MB/frame but did not improve FPS; keep
this opt-in for investigation, not as a demonstrated speed setting.

`resident-geometry` uses the same controller to retain immutable decoded vertex
vectors in GPU buffers across batches and frames (`GPU_BATCH=2`). The fast
Color Splash profile now enables it without the controller; other profiles
leave it off. It is bounded to 64 MiB / 8,192 entries and declines admission when queued
draws pin all eviction candidates. Pending bindings retain their resources until
submission; SDL then defers buffer destruction until GPU consumers are safe.
Transient data, empty/unaligned vectors and failed admissions keep ordinary
staging. Switching to `baseline` clears cache ownership without invalidating
queued draws. This changes neither uniforms nor render-pass order.

`GPU-RESIDENT` reports reuse, admissions/evictions and retained bytes/entries.
During stage profiling, `GPU-FLUSH-COST` separates plan, upload, command encoding
and submit wall time over 30 frames. These are nested inside the renderer's
backend/draw costs, not additional frame time or GPU execution durations.

The fountain test reduced staging from ~29.7 to ~5.3 MB/frame and draw handling
by roughly 2–3 ms, but remained ~15 FPS in that historical configuration. The later combined
residency/defer/grace comparison is recorded in the December 4 followthrough. Actual GPU output
can be checked with `NWIIU_GPU_RENDER_TEST=1` and the opt-in
`resident_geometry_render_test` target; without the variable CTest reports it
as skipped. Set `NWIIU_GPU_BACKEND=metal` for that test on macOS.

## Music routing diagnostics

`NWIIU_AUDIO_CAPTURE_DIR=<local directory>` opts into bounded PCM diagnostics.
Create `capture.start` inside it to begin one capture: at most 4,000 quanta
(nominally 12 seconds), 64 MiB and 128 files. Streams contain consumed voice
PCM, SRC/gain, TV main/Aux C, pre/post callbacks and host output, before mute.
Samples are signed 32-bit little-endian; names specify rate/channels.
`frames.tsv` records monotonic time/voice state; up to 4,096 address-update
events include arguments and guest LR. Keep PCM/logs outside Git. Normal
launches do no capture I/O; diagnostic FPS is not clean performance evidence.
See [the title stream fix](investigations/2026-12-02-title-music-stream-handoff.md).

`NWIIU_MUSIC_TRACE=1` reports bounded pre-routing `MUSIC-SOURCE` decoded peaks
and `MUSIC-CALL` auxiliary/final callback registration and return-volume calls.
With `NWIIU_AUDIO_TRACE=1`, it also prints `MUSIC-ROUTE` raw mix-table words
(first three channels, four volume/delta bus pairs per channel). Source reports
are limited to 128 lines (first eight voice observations, then every 1000);
callback setup is limited to 128 lines, routes to the existing first 64 mix calls.
It changes no playback or callback behavior and writes no audio assets.
See [the missing-music diagnosis](investigations/2026-12-02-missing-music.md).

`NWIIU_AUDIO_WALL_CLOCK=1` opts the native renderer into elapsed-host-time audio
supply. Default off; `0` disables it. It primes one swap interval, retains
fractional samples and caps catch-up after pauses at 100 ms per service call.
It does not change guest timing/render pacing or introduce an audio thread.
The saved-game test supplied ~11.88 audio seconds in 12.001 host seconds versus
7.56 seconds using swap-based supply; user hears correct gameplay music speed,
but glitches/deep notes remain. Movie and long-play acceptance is pending.
See [the music implementation report](investigations/2026-12-02-auxiliary-music-fix.md).

The native window now has a top-right **Mute / Unmute** button. It controls SDL
stream gain only, leaves guest processing active, and starts unmuted each launch.

`NWIIU_AUDIO_EXPERIMENT_FILE=<path>` enables live cost comparisons. First word
`audio` uses restored audio; `no-aux` suppresses auxiliary callbacks/returns as a
diagnostic; `swap-clock` keeps auxiliary work but overrides host-clock supply.
`host-bulk` keeps full configured audio and uses checked bulk audio-plane memory
access; it is off by default and has not established a repeatable FPS gain.
Both scalar and bulk modes share staged planes and hoisted capture metadata.
`profile` keeps full audio and enables cumulative `AUDIO-CALL-COST` guest
callback instruction/latency reports (up to 64 functions and 32 two-second
reports, collection stops at the report limit). Timings include scheduling and
waits; they are not exclusive CPU costs. The temporary investigation app also
enables native-batch/PC/LR timers in this mode; these are not in the normal
generated build. Never use instrumented windows as clean FPS evidence.
Unknown/missing mode falls back to `audio`. Transitions reset the host-clock
origin and log `AUDIO-EXPERIMENT`; focus changes log `CAPTURE-FOCUS`. Discard
transition warmup. These modes are not a shipping performance fix.

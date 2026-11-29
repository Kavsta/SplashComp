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
| `color-splash-fast` | `color-splash` + the speed set (incl. `NWIIU_GMEM_FAST=1`). |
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
| `NWIIU_DEPTH_COPY` | `1` | `color-splash`, `color-splash-fast` | GX2ConvertDepthBufferToTextureSurface / GX2CopySurface of a GPU-resident depth source copies depth on the GPU (needs `RASTER_STATE`). |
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
| `NWIIU_SCAN_ASYNC` | `1` | `color-splash-fast`, `wwhd-fast` | Fenced async TV scan readback (frame presented one swap late). |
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
| `NWIIU_SWKBD` | `1` | `wwhd`, `wwhd-fast` | System keyboard HLE (WWHD New Game name entry). Companions: `NWIIU_SWKBD_TEXT=<name>`, `NWIIU_SWKBD_TRACE=1`. |
| `NWIIU_RT_MIP` | `1` | `wwhd`, `wwhd-fast` | Render-to-mip-level targets with LOD-pinned sampling (fixes the WWHD bloom block). |
| `NWIIU_SCAN_RGB10_TABLE` | `1` | `wwhd-fast` | RGB10A2 sRGB scan encode via tables. |
| `NWIIU_SCAN_SKIP_DRC_GUEST` | `1` | `wwhd-fast` | Skip the GamePad (DRC) guest scan copy. |
| `NWIIU_SCAN_GUEST_LAZY` | `1` | `wwhd-fast` | Defer the guest scan-buffer write until GX2GetLastFrame / SetTV/DRCBuffer / readback. Does not detect guest CPU reads of the scan buffer; needs `SCAN_COPY_TABLE`. |
| `NWIIU_VTX_VIEW` | `1` | `wwhd-fast` | Shared vertex-cache views instead of per-draw copies. |

## Optional gates (not set by any profile; default off)

| Gate | What it does |
| --- | --- |
| `NWIIU_LOAD_OVERLAY=1` | Loading card instead of a frame the game could not draw (software-fallback draws, unpatched display-list shader binds, shaders still building, no TV scan-out for 3+ swaps, a swap stall of 1500 ms+). Tunable: `NWIIU_LOAD_OVERLAY_{FALLBACK,SKIPPED,NOSCAN,STALL_MS,HOLD_MS,GOOD,FADE_MS}` (0 disables a class); `NWIIU_LOAD_TITLE="..."` sets the heading. Own art, no game content. |
| `NWIIU_RES_SCALE=2` | Native 2x scene targets (colour, G-buffer, depth); viewport/scissor scaled, guest readbacks reduced to 1x. `NWIIU_RES_SCALE_TARGETS` lists the guest sizes scaled (default `1280x720`); the GamePad target, shadow maps and half-res effect targets stay 1x. Heavy: use on Pro/Max-class chips. |
| `NWIIU_UPSCALE=metalfx`, `NWIIU_UPSCALE_SCALE=2` | MetalFX spatial upscale of the presented TV frame (about 9 ms CPU round trip). Mutually exclusive with `NWIIU_RES_SCALE` (RES_SCALE wins). |
| `NWIIU_SWAP_PACE=0` | Uncapped (benchmarking). Default in code is also off; the game profiles turn pacing on. |
| `NWIIU_FPS_CAP=<n>` | Extra hard cap on wall-clock flip spacing, on top of pacing. |
| `NWIIU_SWAP_PACE_STATS=1` | Once per second: flips/s, vsync waits/s, swap interval, guest-time ratio, flip-interval histogram. |
| `NWIIU_SWAP_PACE_CLOCK=0` | Debug: pace without the guest-clock tie. |
| `NWIIU_PACE_VSYNC_SLEEP=1` | Paced + clock tie: `GX2WaitForVsync` and a `GX2SwapScanBuffers` that must wait for the previous flip block only the calling guest thread (the swap re-executes when due; residual waits < 1 ms still host-sleep) instead of sleeping the host thread, which with one host thread froze every guest core. Fixes the Color Splash boot stall (loader stops after `data_btl_map`, 2-3 draws/swap). `PACE-STATS ... swap_blocks=` counts guest-blocked swaps. In the `color-splash*` profiles. |
| `NWIIU_SKIP_UNPACED=1` | Test tooling with `NWIIU_GPU_SKIP_TO_SWAP=<n>`: swaps before n run unpaced (reach n in seconds, not n/30 s); pacing and the clock tie start at swap n. |
| `NWIIU_ASYNC_RENDER=1` | Async GX2 renderer. |
| `NWIIU_SHADER_ASYNC=1` | Asynchronous shader builds (draws are skipped while pending; pairs with the loading card). |
| `NWIIU_NATIVE_MOVIE=1\|2` | Native movie path: 1 builds movie textures from the host decoded frame; 2 also presents the decoded frame directly. `NWIIU_NATIVE_MOVIE_MATRIX=bt601_full\|bt601\|bt709`, `NWIIU_NATIVE_MOVIE_GAMMA=<g>` (Color Splash measured: `bt601_full`, 2.2 unless `SCAN_SRGB` is on, in which case the movie skips its own power). |
| `NWIIU_TEX_SIG_FAST=1` | Texture signature reads sampled words in place (about neutral on paged memory). |
| `NWIIU_SWKBD_TEXT`, `NWIIU_SWKBD_TRACE` | WWHD name entry text / trace (with `NWIIU_SWKBD=1`). |
| `NWIIU_MSL_SAFE_MATH`, `NWIIU_DEPTH_RELAX`, `NWIIU_GPU_SYNC`, `NWIIU_GPU_BATCH_LIMIT`, `NWIIU_GLSL_DUMP_PS` | WWHD diagnostics added with the z-prepass investigation; leave off. |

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
| `NWIIU_CAPTURE_TIME_PROFILE=1` | Bounded draw-capture stage timings from swap 6,000: preparation, range/texture collection, nested signature checks, snapshot finalization and enqueue. Up to 64 two-second reports. |
| `NWIIU_DEPTH_COPY_VIEW=1` | Experimental contiguous source view for CPU depth-to-texture copies; avoids source staging, retains destination staging and falls back for fragmented/callback memory. Default off. |

Malformed numeric values are rejected (treated as off or the default) rather than
wrapped; `NWIIU_TRANSLATION_CAP` and `NWIIU_BATCH_FLUSH` parse strictly.

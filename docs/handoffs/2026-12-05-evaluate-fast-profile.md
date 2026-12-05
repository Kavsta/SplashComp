# Evaluating the 2026-12-05 `color-splash-fast` defaults

Since 2026-12-05 `NWIIU_PROFILE=color-splash-fast` (the default of
`tools/run-color-splash-macos.sh`) turns on the combined main-thread stack, and
`configs/color-splash.toml` generates the runner with the matching code flavour.
The plain `color-splash` profile is unchanged.

## What changed

Profile rows added to `color-splash-fast` (each overridable with `=0`):

| Gate | Value | Piece |
| --- | --- | --- |
| `NWIIU_RENDER_THREAD` | `1` | live-read render thread: GX2 work leaves the guest thread |
| `NWIIU_RENDER_THREAD_RING` | `2048` | command ring slots |
| `NWIIU_RENDER_THREAD_SURF_ASYNC` | `2` | clears / copies / depth converts without the surface fence |
| `NWIIU_RENDER_THREAD_SNAP` | `2` | draws carry by-value copies of only what their shaders read |
| `NWIIU_NATIVE_CHAIN` | `2` | lean native re-dispatch, direct block entry |
| `NWIIU_BLOCK_CHAIN` | `1` | guarded block-to-block tail calls |
| `NWIIU_GX2_LEAN` | `1` | cheaper GX2 / import handler entry |

`NWIIU_TEX_UPLOAD_BATCH=1` was already in the profile.

Generator (`configs/color-splash.toml`, new `[generator]` table):
`chain_blocks = true`, `batch_accounting = true`, i.e. the normal generate
command now produces what `--chain-blocks --batch-accounting` produced.
`NWIIU_NATIVE_CHAIN=2` and `NWIIU_BLOCK_CHAIN=1` need that flavour; a runner
generated without it still works with the profile (`NATIVE_CHAIN` then acts as
`1`, `BLOCK_CHAIN` does nothing).

Also in the profile since the clean M6 pair (2026-12-05):
`NWIIU_UPSCALE_GPU_INPUT=1`, `NWIIU_SCAN_COPY_FAST=1` (main guest thread a further
12.25 -> 11.10 ms/frame on the M6, GPU busy unchanged). `NWIIU_UPSCALE_GPU_INPUT`
needs the vendored `tools/sdl-patched` SDL; without it the old present path is used.
Diagnostic: `NWIIU_GPU_TIME=1|2` (Metal GPU time per frame, `GT` / `GPU-TIME-WIN`
lines). See `docs/env.md`.

## Shipped shader list (`NWIIU_SHADER_LIST=1`, `NWIIU_SHADER_OPT_CACHE=1`)

Both rows are in the profile (`=0` opts out). Needs `NWIIU_TITLE_CONFIG`, which
`tools/run-color-splash-macos.sh` sets. What an evaluator sees:

- The repo ships `configs/color-splash/color-splash.nwpl` (pipeline records: hashes
  and register state only, no game bytes), `.nwsg` (signatures) and `.nwvr`
  (register variants). A record names a shader pair by id; it carries no shader code.
- **First launch** (shader cache dir empty): the loading card shows "SCANNING SHADERS"
  and reads the player's **own dump** (`[shader_scan]`: the bfsha archives, particle
  packs and the static shaders in `code/*.rpx`; about 0.3 s), keys every program the
  way the runtime does, then "COMPILING SHADERS" translates and builds the list's
  pipelines. Card about 6.9 s with Apple's compiler cache cold. Records whose shader
  is not in the dump are skipped; nothing is downloaded or copied from the dump.
- **Later launches**: assembled translations are cached, the card is about 0.07 s.
- Log lines: `SHADER-LIST-CONFIG`, `SHADER-PREPARE-SCAN`, `SHADER-PREWARM-LIST`,
  `SHADER-PREPARE scan_ms= prewarm_ms=`, `SHADER-LIVE-COUNT translate= pipeline=`.
  `NWIIU_SHADER_LIVE_ALL=1` names every compile that still happens live.
- Measured (b2, Port Prisma route to swap 5450, cold = empty cache dir +
  a fresh `NWIIU_METAL_COLD_SALT`, so Metal's compiler cache misses): live 82 / 190 ->
  0 / 0, stalls 149 (11.8 s) -> 0, plaza max 378 -> 71 ms (warm 65 ms).
- **Honest limit**: the list is the union of the harvested play sessions. An area or
  effect none of them reached can still translate/compile once on first sight;
  re-harvest with `pm_harvest_pipelines.sh` after new play and gate with
  `pm_shadergate.sh prepare|game`.

## Build

Toolchain and tests as in `docs/building/macos.md` section 3, then regenerate
(a runner generated before this change has no chained blocks):

    ./build/nWiiURecomp/nwiiu-recompile \
      --config configs/color-splash.toml \
      "$GAME_RPX" export/color-splash

The summary ends in `Options: chain-blocks=on batch-accounting=on`. Build the
runner as before:

    cmake --build build/color-splash --target paper-mario-color-splash-native -j4

The chained runner is larger (about 430 MB vs 290 MB) and takes longer to
compile. For a plain runner to compare against, generate into a second
directory with `--no-chain-blocks --no-batch-accounting` and build it in its own
build directory.

## Run

    ./tools/run-color-splash-macos.sh "/absolute/path/to/the/game"

Do not set `NWIIU_HOST_THREADS` (non-zero) or `NWIIU_ASYNC_RENDER=1`: the render
thread then switches itself off (`RENDER-THREAD ignored` on stderr). With it on,
the log shows `RT-STATS` lines.

Useful measurement envs: `NWIIU_FRAME_TIMES=2` (one `FT swap= ms=` line per
frame), `NWIIU_FRAME_COST=2` (per-thread ms per frame in `FRAME-COST-WIN`, the
main guest thread is `thr=01000000`), `NWIIU_GPU_TIME=2` (GPU busy ms per frame).

## Old vs new on the same runner

New = the profile as is. Old (previous `color-splash-fast`):

    NWIIU_RENDER_THREAD=0 NWIIU_NATIVE_CHAIN=0 NWIIU_BLOCK_CHAIN=0 NWIIU_GX2_LEAN=0 \
      ./tools/run-color-splash-macos.sh "/absolute/path/to/the/game"

(The ring / surface / snapshot rows only act with the render thread on.) The
measured A arm below also had `NWIIU_TEX_UPLOAD_BATCH=0` and a plain runner; the
batched accounting alone is worth about 0.2 ms/frame, so the same runner with
the four switches off is a close stand-in.

## Expected numbers (Port Prisma pad route, fountain, 2026-12-05)

| | M6, 16 GB | M5 Pro |
| --- | --- | --- |
| main guest thread, ms/frame (old -> new) | 22.6 -> 12.2 | 30.1 -> 13.8 |
| render thread busy + copy, ms/frame (new) | 11.4 + 1.6 | 13.5 + 1.7 |
| GPU busy, ms/frame (new) | 14.5 | 22-23 (p95 26-27) |
| fountain fps (old -> new) | 29.5-29.9 -> 29.9 (cap) | 23.5-23.7 -> 29.8 (cap) |
| fountain p99, ms (old -> new) | 39-44 -> 37-38 | 54-55 -> 43-44 |
| plaza-entry max frame, ms (old -> new) | 83-88 -> 70 | 97-103 -> 78 (94 in a `NWIIU_VSYNC_GRACE_US=0` run) |

Correctness: render-thread read check 0 bad / 0 cover misses over the whole
route; frame dumps every 300 swaps differ from the old set only within the
run-to-run noise of old vs old (the faster arm reaches some animated frames a
few swaps earlier). Canal and walk sections stay at the 30 fps cap.

## Known items

- The plaza entry still has one ~70 ms (M6) / ~78 ms (M5 Pro) frame. It is a CPU
  spike (guest code plus an expanded-heap allocation burst), not GPU or texture
  uploads; the GPU time of that frame is ~20-25 ms.
- On the M5 Pro the GPU is now the largest per-frame cost (22-23 ms busy of the
  33.3 ms frame, ~1.55x the M6). Both CPU threads are near 14 ms, so above 30
  fps or on a slower GPU the GPU is the next limit.
- On the M5 Pro, `NWIIU_UPSCALE_GPU_INPUT` moves MetalFX input preparation onto
  the GPU (+1.1-1.5 ms GPU busy there; not visible on the M6).

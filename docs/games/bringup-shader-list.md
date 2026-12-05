# Bring-up step: shipped shader list and startup precompile (every title profile)

Status 2026-12-05: design and procedure. Most of the machinery exists already
(see "What exists"). The missing parts are a list shipped with the profile, a
first-launch path that resolves it on a player's machine, a total live-compile
counter and a release gate. Those are the stages under "Plan".

Goal: a player's first launch builds every shader pipeline the title is known to
use behind the progress card. After that, play shows **zero live compiles**.
This is the same model the PS5 runtime uses for its titles: a shipped list that is
the union of every session, level and machine; the card with a progress bar
during the build; any live compile in a release smoke run is a FAIL.

The runtime stays generic. A title adds only profile data: a pipeline list and a
signature file, both under `configs/<title>/`, and its `[shader_scan]` section.

## What the list may contain

Only keys and pipeline state, never shader binaries, programs, GLSL, SPIR-V or
MSL. That means:

- `<title>.nwpl`: pipeline list (`nwiiu_pipeline_merge` format). Each record
  holds the stamp-bound translation key, the stamp-free vs/ps ids (hashes), the
  renderer pipeline hash, the blend word, the vertex stream layout, the format
  pack, the raster word and the MRT masks/blend words.
- `<title>.nwsg`: vertex signatures, meaning the vertex program hash plus the
  fetch input layout (semantic, components, dst_sel). There are no programs in it.

Translations (`tr/`, `st/`, `src/`, `msl/`) are game-derived. They are built on
the player's machine from the player's own dump and are never committed.

## What exists (runtime, all generic)

| piece | where | notes |
|---|---|---|
| Translation cache | `shader_cache.h`: `tr/<key>.nwtr`, `st/<key>.nwst`, `src/<key>.nwsrc` | 128-bit content key = all translator inputs + `kFormatVersion` + translator stamp (hash of `latte_shader.cpp`) + output-changing gate salts |
| MSL cache | `msl_convert.h`: `msl/<key>.nwmsl` | key = SPIR-V hash + stage + sampler count + `kConverterVersion` + safe-math/invariant/frag-depth bits |
| Pipeline journal | `pipelines.nwj` (legacy), `pipelines2.nwj` (extended) | append-only, deduplicated, every pipeline built in play |
| Prewarm | `ShaderCache::prewarm*`, `NWIIU_SHADER_PREWARM[_HOLD,_MAX_S,_THREADS]` | replays journal + `NWIIU_PREWARM_LIST`; holds the game behind the card |
| Progress card / badge | `compile_progress.h`, `compile_card.h` | card during prewarm; badge after a live stall > 16 ms |
| Static scanner | `nwiiu_shader_scan`, profile `[shader_scan]` | pre-fills `st/` (all PS, VS for known signatures) and `st_index.nwsi` from the player's dump |
| List tools | `nwiiu_pipeline_merge merge/sigs/info/coverage`, `tools/pm_harvest_pipelines.sh` | union of journals into one versioned list (`kListVersion`, `kPipelineKeyVersion`, `kFormatVersion`); `coverage` = how many `SHADER-LIVE` lines a list covers |
| Offline prepare | `nwiiu_shader_prepare [--gpu]` | replays a cache's journal without the game |
| Log lines | `SHADER-PREWARM`, `SHADER-PREWARM-LIST`, `SHADER-FIRSTFRAME`, `SHADER-LIVE translate/pipeline` (only > 16 ms), `SHADER-LIVE-SUMMARY` (clean exit only) | |

Metal: pipelines go through SDL_GPU with MSL source. Metal compiles the MSL in
each process; only Apple's system shader cache makes this fast. There is no
`MTLBinaryArchive` because SDL_GPU does not expose one.

## Gaps (why a fresh install still compiles live)

1. No list ships. `NWIIU_PREWARM_LIST` is off and no profile names a list. The
   only lists are machine-local and stale (a test-box list from 2026-11-24,
   193 records, against 408 journal records on the current route).
2. A player's cache starts empty, so the journal is empty and prewarm has nothing
   to replay. Every pipeline on the route is built live on the render thread.
3. Nothing runs the scanner on a player's machine. Without `st/` stages, a list
   record has no translation to build from (the list carries ids, not code).
4. There is no total live counter in the log. `SHADER-LIVE` lines appear only for
   compiles over 16 ms, and the summary only at clean exit (timeout-killed runs
   print none). There is no release gate.
5. The `NWIIU_SHADER_OPTIMIZE=1` SPIR-V optimizer runs on every pipeline build,
   prewarm included, before the MSL cache lookup. That is why a warm held
   prewarm took 16.2 s (386 pipelines) instead of ~0.1 s.
6. Journals go stale whenever gate salts change. They are re-keyed from `src/`
   on every launch (`SHADER-PREWARM-REKEY rekeyed=407` on every b2 run) and never
   rewritten.

## Procedure for a title (the bring-up step)

Do this once the title renders its route with its profile gates. Repeat the
harvest whenever play reaches new areas.

1. **Profile section.** Add `[shader_scan]` to `configs/<title>.toml` (containers,
   roots, compression, key_path). Add `[shader_list]` with `list =
   "configs/<title>/<title>.nwpl"`, `signatures = "configs/<title>/<title>.nwsg"`,
   `gates = "<the profile's raster/format gates>"` and `allow =
   "configs/<title>/live-allow.tsv"` (stage S1).
2. **Harvest.** Every run with `NWIIU_SHADER_CACHE=1` records its journal. Merge
   all machines and sessions, then commit the result:
   `tools/pm_harvest_pipelines.sh configs/<title>/<title>.nwpl <cache dir>...`.
   Box caches are merged where they live; only the `.nwpl`/`.nwsg` files move
   between machines. The list grows as a union and is never trimmed to one
   session.
3. **Coverage check.** Run `nwiiu_pipeline_merge coverage <list> <logs>` on the
   newest runs. Any uncovered `SHADER-LIVE` line means that area was not
   harvested yet. Harvest again.
4. **Cold rehearsal (player path).** Use an empty cache dir and the shipped
   launcher only. The first launch scans the dump, prewarms the list behind the
   card, then plays the route. Gate: `tools/pm_shadergate.sh game <log>` passes
   (0 live translates and 0 live pipelines outside the allowlist), and the card
   reaches 100 %. Record the prepare time and the first-frame time.
5. **Warm rehearsal.** The same route a second time gives 0 live and a short
   prewarm (record its ms).
6. **Invalidation.** A translator, converter or pipeline-key change bumps
   `kFormatVersion`, `kConverterVersion` or `kPipelineKeyVersion` as documented
   in their headers. A list refused for a version mismatch
   (reported on the `SHADER-PREWARM-LIST` line) fails the gate. Re-harvest before
   release. Stamp-only changes (any `latte_shader.cpp` edit) do not need a new
   list, because records resolve through the stamp-free ids.

## Plan (stages; each is generic, gated and unit tested)

- **S0 (tiny): total live counter.** Add a `SHADER-LIVE-COUNT translate=N
  pipeline=M stalls=K stall_ms=T` line every 600 swaps and at exit. It reads
  the existing `progress::Counters` (`live_started`), with a split
  translate/pipeline counter. Tests: counter split in `shader_cache_test`.
- **S1: profile list wiring.** The profile loader reads `[shader_list]`. When
  `NWIIU_PREWARM_LIST` is unset, the list path comes from the profile;
  `NWIIU_PREWARM_LIST=0` opts out. Tests: profile parse + env precedence in
  `env_profile_test`.
- **S2: first-launch prepare.** When the cache has no `st_index.nwsi` for the
  current stamp and the profile has `[shader_scan]`, the runtime runs the scan
  in-process on worker threads behind the card (phase 1 "scanning shaders",
  phase 2 "building pipelines") before prewarm. This reuses the
  `scan::run` library and the profile's `.nwsg`. Tests: a synthetic container
  + list -> all records resolve via `st_index`, with progress counters
  monotonic.
- **S3: optimizer cache.** Key the MSL cache entry on the *pre-optimizer* SPIR-V
  plus the optimizer flag and version, so `spirvopt::optimize_fragment` runs
  only on an MSL miss. Tests: hit skips the optimizer (counted), key changes
  with the flag.
- **S4: gate + allowlist.** `tools/pm_shadergate.sh prepare|game <log>`:
  - prepare: FAIL unless `SHADER-PREWARM-LIST` shows the list loaded and
    `failed=0`, and the card completed;
  - game: FAIL on any `SHADER-LIVE-COUNT` > 0 not covered by
    `configs/<title>/live-allow.tsv` (key + reason + date).

  Tests: the gate script on synthetic logs.
- **S5: harvest hygiene.** Rewrite re-keyed journal records once per launch, so
  gaps item 6 stops repeating. Add `nwiiu_pipeline_merge merge --prune-gates` to
  drop records whose gates no profile uses. Tests in `pipeline_list_test`.
- **S6 (optional, measure first):** pipeline binary archive. This needs SDL_GPU
  (vendored) to expose `MTLBinaryArchive` for the Metal backend. Do it only if
  the cold-machine prewarm (Apple cache empty) is too long behind the card.

## Measurements to record per title

On an empty cache with a cold Apple shader cache (a fresh user account or a new
machine): prepare ms (scan + prewarm), first-frame ms, and the live counts on
the route. Then the same on a warm cache. Record the list size (records, gate
split) and the coverage of the latest runs.

Color Splash reference data (M6 test box, 2026-12-04): a route run whose
prewarmed 325 records (the journal later grew to 408) stalled 6.1 s (29 pipelines ~176 ms each, 17
translates ~55 ms; only compiles over 16 ms are logged). With all 408 records
warm, the 407 buildable ones prewarm in 66-143 ms and play shows 0 live compiles.

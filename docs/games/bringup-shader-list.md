# Bring-up step: shipped shader list and startup precompile (every title profile)

Status 2026-12-05 (csshaderlist, branch pm/shaderlist-impl-2026-12-05): stages
S0-S5 are implemented, unit tested and env/profile-gated (default off), and
Color Splash has a harvested list in `configs/color-splash/`. The rehearsal
results (R) and the profile switch are recorded at the end of this file.

This line ships that catalog as a union with the earlier harvests (1,729
records, 355 signatures; `shader_list_test` S5 checks the union form), so a
catalog from another save lineage is added with `--add`, not swapped in.
For the current Color Splash source release, build the list from documented
New Game and early-story captures. The 1,337-entry catalog combines normal
story footage and shader journals from room landings on early saves. A
room landing covers the draws seen during the visit. First-time encounters
and cutscenes have their own verification. See the
[Color Splash release notes](../release.md).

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
- `<title>.nwvr`: register variants, keyed by program hashes. The scanner
  applies the recorded register changes to shaders found in the player's
  dump and verifies the resulting stage IDs.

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

## Gaps identified before the shipped-list implementation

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
   Titles that ship shaders in gzip resource packs (`*.pack.gz`, a table of GFD
   files; Twilight Princess HD `content/Shaders.pack.gz`) add `"gzip"` to
   `compression` and the inner extension (`"pack"`) to `extensions`; gzip
   files are read only when the profile names it. Offline translation check
   of a new title: `NWIIU_SCAN_MSL_DIR=<dir> nwiiu_shader_scan --report ...`
   also converts every translated stage to MSL (`<dir>/<kind>_<file>_<n>.metal`,
   failures in the report as `msl: ...`), then compile them with
   `xcrun -sdk macosx metal -std=macos-metal2.1 -c`. Keep that dir local
   (game-derived).
2. **Harvest.** Every run with `NWIIU_SHADER_CACHE=1` records its journal. Merge
   the selected sessions, then commit the result:
   `tools/pm_harvest_pipelines.sh configs/<title>/<title>.nwpl <cache dir>...`.
   The machine-local caches remain private. Share the resulting metadata
   files. Start with a new output list when replacing an existing catalog
   with a set of captures from a different save lineage. With
   `PM_TITLE_ROOT` + `PM_SCAN_PROFILE` the script ends with the
   **harvest check** (`nwiiu_shader_scan --check-list`): it runs the
   first-launch scan with the new `.nwsg`/`.nwvr` (PS catalog, temporary cache)
   and resolves every record like the runtime: VS through the stage index, PS
   through the catalog. A register variant the scan cannot rebuild is dropped
   with the records that need it (one printed line per variant, counts in the
   `check:` summary); other unresolved records (VS, or a PS the game submits
   with registers no display list of the dump has) are listed with the reason
   and kept (`PM_DROP_UNRESOLVED=1` drops them; the prepare gate counts kept
   ones). `nwiiu_pipeline_merge check` is the VS-only form against an index file. The rehearsal below
   must use the exe built from the same tree as the list's tools: an older exe
   shows `variants=B/L` with B < L, which the prepare gate fails.
   **Prewarm priority sidecar** (`<title>.nwpr`, optional): `PM_TIERS="TAG=CACHE_DIR ..."` on the
   harvest makes the script write it next to the list (`nwiiu_pipeline_merge tiers --hash-tags`).
   TAG is the room the save resumes in (the `map_name` of a per-room warp save, `tools/pm_save_warp.py`),
   CACHE_DIR the cache of a run that started there. The file holds identities only and the room names
   hashed (`plist::room_tag`), so it is shipped like the list. A later harvest keeps it and drops ids the
   list no longer holds. At launch `NWIIU_SHADER_PREWARM_PRIORITY=auto` (in the Color Splash fast profile)
   reads the resume room from the save under `--save-root`, builds that room's records first and closes the
   card when they are done; an unknown room or no sidecar gives the ordinary full card. Risk: a player who
   leaves the resume room before the background tail is built (about 10 s cold) compiles the missing
   pipeline live (the release gate counts it).
3. **Coverage check.** Run `nwiiu_pipeline_merge coverage <list> <logs>` on the
   newest runs. Any uncovered `SHADER-LIVE` line means that area was not
   harvested yet. Harvest again.
   **Completeness check against a published template** (Wind Waker HD): the upstream Wind Waker HD port
   publishes a code-free shader template with its releases (program hashes, GPU register values, typed
   pipeline state; no shader code). `tools/shader_template_convert.py coverage --template <template.bin>
   --digest <digest.tsv> --cache <cache dir>...` lists which of its states and pipelines our harvested list
   covers and groups the missing ones by area (stage / actor archive names from the dump), so harvest runs
   can target them. The digest comes from the player's own dump: `nwiiu-recompile shader-extract --content
   <dump>/content --out corpus.raw`, then `shader_template_convert.py digest --corpus corpus.raw --out
   digest.tsv` (numbers only; keep both local). `measure` checks the converted records against our journals
   (recall / precision); `convert --corpus corpus.raw --out-cache <new dir>` writes the converted records as
   a cache dir (src/ blobs + journal) that `nwiiu_pipeline_merge merge` (under `NWIIU_PROFILE`) turns into
   a list with ids. Converted records are seeds: a list we ship holds only records a run of our own build
   computed (confirmed = present in a journal of a run without the converted list). Never harvest a cache
   dir that was prewarmed with converted records: the prewarm journals every pipeline it builds. Credit the
   upstream Wind Waker HD port (MPL-2.0) in the list provenance when its template seeded a harvest.
4. **Cold rehearsal (player path).** Use an empty cache dir and the shipped
   launcher only. The first launch scans the dump, prewarms the list behind the
   card, then plays the route. Gate: `tools/pm_shadergate.sh game <log>` passes
   (0 live translates and 0 live pipelines outside the allowlist), and the card
   reaches 100 %. Several logs (or a run dir) are judged one by one and all must
   pass; `SHADER-LIVE` lines after the last count line add to that count. Record the prepare time and the first-frame time.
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

## Implementation and Color Splash rehearsal (2026-12-05, csshaderlist)

Branch `pm/shaderlist-impl-2026-12-05` (from wiiu/main 7d9e4dc). Everything is
generic and default off; a title opts in through its profile.

| stage | what shipped | switch |
|---|---|---|
| S0 | `SHADER-LIVE-COUNT translate= pipeline= async= stalls= stall_ms= swap= at=` every 600 swaps, before `NWIIU_EXIT_SWAP` and at exit; `SHADER-PREPARE scan_ms= prewarm_ms= total_ms= hold=` | always |
| S1 | `[shader_list]` in `configs/<title>.toml` (list, signatures, gates, allow); `NWIIU_TITLE_CONFIG` names the toml (the launcher sets it); `NWIIU_PREWARM_LIST` set by hand wins, `=0` opts out; `SHADER-LIST-CONFIG` line | `NWIIU_SHADER_LIST=1` |
| S2 | first launch: in-process scan of the player's dump behind the card ("SCANNING SHADERS", monotonic bar), marker `scan/inproc.nwsk` (stamp + list + signatures; written only after the prewarm that follows completed, so a launch cut by a quit, crash or the prewarm deadline scans again), then the list resolves exactly: VS through the scan's stage index, PS through the dump's PS catalog + the record's `ps_full` id (program + registers + cube mask), stored under the runtime's own stage key | `NWIIU_SHADER_LIST=1`, `NWIIU_SHADER_SCAN=0` skips the scan |
| S3 | MSL cache keyed on the pre-optimizer SPIR-V + `kOptimizerVersion`: the SPIR-V optimizer runs only on an MSL miss (`opt_runs=` on the prewarm line) | `NWIIU_SHADER_OPT_CACHE=1` |
| S4 | `tools/pm_shadergate.sh prepare\|game <title> <logs>`, allowlist `configs/<title>/live-allow.tsv` (kind, max, reason, date; printed every run) | - |
| S1b | `color-splash-fast` sets `NWIIU_SHADER_PREWARM_THREADS=auto` (every core, max 16): cold card ~16 s -> ~10 s on 12 cores; set a number to override | profile word |
| S5 | re-keyed / id-less journal records written back once into `pipelines2.nwj` | `NWIIU_JOURNAL_REWRITE` (default = `NWIIU_SHADER_LIST`) |
| H | `pm_harvest_pipelines.sh` needs `PM_PROFILE=<title profile>`: ids follow the profile's gates (NWIIU_SPI_MAP / NWIIU_CUBE / NWIIU_SHADER_MASK) exactly as the game computes them; legacy src blobs get their cube mask back from the pipeline hash; journals copied from another box take ids from any input dir holding the key; `nwiiu_pipeline_merge vsdiag` explains unresolved VS | - |
| diag | `NWIIU_METAL_COLD_SALT=<text>` (Metal compiler cache miss without deleting the shared per-user cache), `NWIIU_SHADER_LIVE_ALL=1` (log every live compile) | default off |

Color Splash list: `configs/color-splash/color-splash.nwpl` = 636 records
(443 current pipeline identities, 442 resolvable; 193 from 11-24 journals that
match no current identity and have no src blob anywhere), `.nwsg` 89 vertex
signatures. Coverage: every live pipeline/translate of the cold runs below is
in the list.

Rehearsal on b2 (M6, pad6 prisma route to swap 5450, color-splash-fast, cache
dir empty for cold runs, Metal compiler cache missed via `NWIIU_METAL_COLD_SALT`):

| run | list | card (scan + prewarm) | first frame | live translate / pipeline | stalls > 16 ms | plaza max (swap) |
|---|---|---|---|---|---|---|
| slH1 cold | no | 42 ms (nothing to build) | 0.36 s | 82 / 190 | 149 = 11.75 s | 378 ms (3436: pipe 242, xlate 71) |
| slR3 cold | yes | 0.16 + 5.53 = 5.7 s (398 built from scan stages) | 5.9 s | 15 / 20 | 29 = 2.45 s | 184 ms (3448: pipe 77, xlate 70) |
| slR4 warm | yes | 1.09 s (426 built) | 1.2 s | 0 / 0 | 0 | 71 ms (3435: pipe 0.1, xlate 5.5) |

- The cold card (5.7 s with Metal cold) is far below the 20 s that would justify
  S6 (MTLBinaryArchive): S6 is not needed.
- Gate today: warm `game` PASS; cold `game` FAIL (15 translates + 20 pipelines)
  and `prepare` FAIL (237 unresolved records). The allowlist is left empty on
  purpose: the residue is real and its rows need the USER's OK.
- The cold residue is not a harvest gap. The 48 `nw4f_bfsha` archives hold 119 of
  the route's 137 VS programs and 125 of 137 PS programs (`nwiiu_shader_scan
  --verify-journal`); the other 18 VS / 12 PS come from another container (the
  profile validator already names `gfd` / `rpx_gfd`, not implemented). Their 44
  current records (20 VS ids) stay unresolved until the scan reads that container.
- Warm launch: the card holds 1.09 s because every launch also builds the ~170
  list records the route did not play from stages (the union across areas);
  without a list the warm prewarm was 66-143 ms (pzA runs, 408 journal records).
- Plaza: the warm plaza xlate (5.5 ms, of which xmiss 4.6 ms over 824 misses) is
  the in-memory translation memo (scene load = new descriptor addresses), not a
  compile; the list does not change it.

### Round 2 status (2026-12-05)

- Scanner container `gfd` (profile `extensions`): reads GX2 GFD streams embedded in other files (Color Splash: `content/Effect/**/*.ptcl.lz`), keyed from the
  GX2 struct words like the runtime's direct GX2SetVertexShader path. Route coverage 129/137 VS, 135/137 PS programs.
- Harvest rule: journal records with no src blob anywhere, or whose legacy blob cannot prove the cube mask (no ps_full), are skipped
  (`--keep-unresolved` / `PM_KEEP_UNRESOLVED=1` lists them). Color Splash list now 442 records. A `--add` list is kept as is: re-harvest from all sources to purge.
- Staged pairs are cached (`staged_pair_key`): warm card 0.29 s (was 1.09 s). The translation memo shares instead of copying.
- Rehearsal: cold 5 translates / 9 pipelines (was 15 / 20), warm 0 / 0 (game gate PASS). Remaining cold residue = 18 records whose VS/PS are runtime-patched or
  size-variant programs of archive shaders, plus one program found in no container; allowlist stays empty (needs the USER). Details: work/pmrecomp/csshaderlist-2026-12-05.md section 6.

### Round 3 status (2026-12-05 night)

- Cold first launch: 0 live translates / 0 live pipelines / 0 stalls with an EMPTY allowlist on the prisma route (b2: card 0.28 + 6.58 s, warm 72 ms, game and prepare
  gate PASS both). Plaza first visit 184 -> 71 ms.
- Scanner container `rpx_gfd` (profile `containers`): static GX2 shader structs in `code/*.rpx` data (Color Splash: 5 VS + 6 PS, including the 336-byte VS and the PS
  that looked like a variant). The scanner also emits each stage's program at the record's own size when the display list's SQ_PGM_SIZE disagrees.
- Register variants `<title>.nwvr` (next to the `.nwsg`): scanned vertex program + word edits + the stage id they must produce; rebuilt and verified by the first-launch
  scan. Harvest: `nwiiu_shader_scan --verify-journal DIR --emit-variants FILE` under `NWIIU_PROFILE` (the VS id hashes gated words); `pm_harvest_pipelines.sh` does it when
  `PM_TITLE_ROOT` and `PM_SCAN_PROFILE` are set. Color Splash needs 3 (trimmed semantic table). `--verify-journal` names differing register words
  (`verify miss pair ... vs[16]=8/a`). The scan report names every variant it cannot rebuild and why (`variant miss <id> base <program>: base program not
  in the scanned dump | edit word out of range | no harvested vertex layout ...`); the harvest check drops those with their records, and the prepare gate fails on
  `variants=B/L` with B < L (never allowlisted).
- Pixel register variants (`P <ps_full> <base ps_id> <cube hex> <word>=<hex>,...` lines in the same `.nwvr`): a pixel program the game submits with SPI/export
  register words no display list sets (Color Splash: one Theater room) has no scanned register set that gives its `ps_full`, so the first-launch PS catalog could not
  translate it and the record compiled live. The harvest (`--emit-variants`) writes the edits from the closest scanned register set (<= 32 words); the first-launch
  scan applies them to every scanned set of that program and adds the result to the PS catalog only when `ps_stage_full_id` matches exactly (a miss is listed in the
  report like a vertex variant and counted in `variants=B/L`). `--check-list` / the harvest check drop a pixel variant the catalog cannot rebuild with exactly
  its records. Pixel variants need the first-launch catalog (they are reported as misses in a non-catalog scan).
- Profile switches still off by decision (USER). Details: work/pmrecomp/csshaderlist-2026-12-05.md section 7.


## Optional: pre-translate every scanned program (`NWIIU_SHADER_PRETRANSLATE=1`, default off)

After the first-launch scan and the list prewarm, translate each scanned PS variant under cube mask 0 and the masks the shipped list recorded, and write the vertex / fragment MSL entries under
the keys the pipeline build looks up (fragment: depth target x alpha test x injected-depth keep/strip). Nothing is produced for state-dependent parts: the pair translation (needs the fetch
program), VS programs without a harvested signature, other cube masks. Own marker (`scan/pretranslate.nwsk`): warm launches skip it. Measured on Color Splash (b2): covered routes are already 0 live;
in a simulated no-harvest area it cut live translates 82 -> 64 and stall time 16 %, for a first-launch card of 17-29 s (was 6.9 s) and +250-470 MB of cache. Left off; the lever is more harvest
(list records, signatures, masks). Details: work/pmrecomp/csshaderlist-2026-12-05.md section 9.

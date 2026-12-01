# Retained shader optimizer: initial route validation — 2026-12-01

## Result

The retained `NWIIU_SHADER_OPTIMIZE=1` implementation now runs in a separately
linked native app using the **canonical checkout headers and runtime**, rather
than the earlier switchable shadow-header prototype. The supplied save loaded,
Mario crossed from the save-block section to the fountain, movement worked,
and the user completed the transition to the adjacent area on the right.
The new area visibly rendered. The user reported **no new visual or audio
problems noticed** during this optimized test.

This completes the first bounded validation step of the
[major FPS roadmap](2026-12-01-large-optimization-roadmap.md). It does not
complete whole-game shader acceptance or establish stable 30 FPS gameplay.
Introductions, movies, longer play, additional effects, sustained cache pressure
and other shader families still need checks. The option remains off by default.

## Build and preserved work

- Compiled one canonical generated `main.cpp` with the existing release flags
  and linked existing generated objects against the current runtime archive
  and installed optional SPIRV-Tools libraries. No transformed CPU-region
  sidecars or reduced-rendering diagnostic headers are linked.
- Limited compile/link took **6.8 seconds**; no full generated-title rebuild.
- Original `build/color-splash/paper-mario-color-splash-native` SHA-256 was
  checked before and after: unchanged. The usual app/defaults are preserved.
- No implementation or configuration source changed for this validation.
  All previous staged, unstaged and untracked work is preserved.
- A per-run copy of `post-fountain-seed` was used. Original saves and the
  persistent shader cache were preserved. No GitHub operation occurred.

Temporary app:
`/private/tmp/colorsplash-production-shader-validation/ColorSplashShaderValidation.app`.
Temporary build metadata, exact compile/link arguments, object response files
and linked-library list are in the same directory (`build.json`, `libraries.txt`).
These game-derived objects/binaries/logs must not be committed.

## Recorded configuration

The complete environment is in `live/manifest.json` under that temporary root.
Key settings:

| Setting | Value |
| --- | --- |
| Profile / GPU | `color-splash-fast` / Metal |
| Shader optimization | `NWIIU_SHADER_OPTIMIZE=1` |
| Host threads / async rendering | `0` / explicitly `0` |
| Async shader compilation | `0` |
| FPS cap / timebase | 30 FPS; existing profile pacing retained |
| Persistent cache | Existing user cache; enabled |
| Pipeline prewarm / hold | Both enabled |
| SDL | Homebrew SDL 3.4.20; startup `patched=0` |
| Scene / presented output | 1280x720 scene, profile MetalFX 2560x1440 output |
| Diagnostics | Pace/draw/pad logs; no live experiment controller or workload suppression |

SDL GPU creation still requests debug checks. Explicit `MTL_*` overrides were
not carried into the clean launch environment; activation of Metal's separate
validation layers was not independently established. The MetalFX log reports
zero-copy **output**; stock SDL means it does not establish GPU-native input.
Do not confuse this with the already available patched-SDL input path.

## Startup and shader behavior

With the existing warm persistent cache, held prewarm built **386 pipelines in
16,191 ms**, and first frame was logged at **17,755 ms**. This is one observed
launch, not a general cold/warm startup distribution. The post-translation
optimizer runs again on pipeline misses; retaining MSL cache entries alone does
not remove that work. Startup cost must be addressed or accepted explicitly
before promoting the setting. No shader implementation change was made here.

Across the complete run, **412 optimization applications**, no optimizer
fallbacks, no invalid-output report and no optimizer warning were logged.
This is module validation evidence, not proof of every shader's semantics.
Earlier focused unit, unavailable-tooling fallback and Metal pixel-comparison
checks remain the relevant correctness tests; they were not rerun unchanged.

## Observed scenes and rates

| Scene / observation | Result | Limit |
| --- | --- | --- |
| Fully animated title after Mario arrives | About 29.9–30 FPS; user noticed it held smoothly | Earlier title logs were not aligned to the exact same phase; no causal A/B claim |
| World map | User reported roughly 25–28.5 sustained, peak 29.5 | User's impression that more content was drawn is unverified |
| Left fountain entrance | 12 pace reports: median **19.99**, range 19.92–20.04 FPS | No buttons or shader compiles in the window; continuous focus logging was not enabled |
| Moving through other fountain angles | Window-title readings included roughly 16–20 FPS | Different views/workloads; not interchangeable with the stationary checkpoint |
| Adjacent right-hand area, stationary | 10 reports: median **20.085**, range 19.94–20.96 FPS | User completed the exit; scene visually confirmed, no buttons/compiles during the window |

These are **route-validation observations, not a new matched performance
comparison**. The earlier fully focused switchable comparison established the
~16.6% window-median benefit; do not recompute a larger gain by comparing this
19.99 result to an unrelated baseline or an instrumented earlier window.

The initial automated A at swap 450 reached the animated title. Further manual
confirmation was needed to advance to the world map, select Port Prisma and
start the area. Some inputs were not received, while later logged inputs did
advance the separate map stages. Do not label a map screen as save-block
gameplay from swap count or FPS alone. Future automation should verify each
stage rather than send movement immediately after one A press.

From the visually confirmed save block, exactly **S for 1.33 seconds and D for
2 seconds once**, with UI refresh between inputs, reached the correct fountain
entrance. No extra Right was sent before its checkpoint. Later movement was
explicitly a separate acceptance test. Automated navigation reached the right
wall but did not find the exit; the user then took Mario into the next area.
No exit route was inferred or recorded as successfully automated.

## End state and next step

The test game was shut down normally via SIGTERM; wrapper exit **0**. Final logs
report **0 missing HLE imports** and no guest-memory fault/arena exhaustion.
There is no live game process or live controller to resume from this run.

Artifacts under the temporary root: `live/game.log`, `live/manifest.json`,
`live/observations.json`, `live/fountain-validation.json`,
`live/next-area-validation.json`, and `run.py`. The copied save is under
`~/Library/Application Support/nWiiURecomp/playtests/safety-2026-12-01/production-shader-validation`.

Next: the roadmap's focused optimized CPU/GPU critical-path capture, then pick
the measured large shader, command-pipeline or function-lowering target. Record
the same configuration and scene; do not substitute a reduced-rendering probe
for an optimized gameplay control. No new backend/compiler rewrite has begun.

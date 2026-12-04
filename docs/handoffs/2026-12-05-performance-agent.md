# Color Splash performance work for a collaborator's agent

Continue the Paper Mario: Color Splash macOS native recomp performance work
from the latest shared review branch. Compare it with Kavsta's `main`, the
head of [PR #25](https://github.com/Kavsta/Paper-Mario-Color-Splash-Recomp/pull/25),
and [the fork checkpoint](https://github.com/computerguy526/Paper-Mario-Color-Splash-Recomp/commit/a659cdb08dd9f7b621f907fa9a2f90b7cf4e0908).
Identify the exact source and build for each run. If the latest candidate was
shared as a patch, apply it to the `eebaf8f` PR head in an isolated worktree.
Use the current checkout's [handoff](current.md) and
[route trials](../investigations/2026-12-04-demanding-route-trials.md) for
benchmark evidence and current decisions.

Aim for stable 30 FPS at the Port Prisma fountain and reduce drops in
larger gameplay areas. Work through all three tracks. Profile, implement a
bounded candidate, build it, playtest it, and keep or revert it based on
comparisons. Continue to the next experiment after a neutral result.

Keep full repaired wall-clock audio, residency, deferred zero-copy
MetalFX, 4 ms vsync grace, the validated shaders and Apple silicon XXH3
index hashing in the reference. Retain the 30 FPS cap, correct game time
and complete rendering. Use a personal game dump to build the native title
locally. Use copies of saves and shader caches. Preserve the protected
reference executable throughout the work.

Use the [macOS build guide](../building/macos.md) and
`tools/run-color-splash-macos.sh`. For comparisons, set
`NWIIU_HOST_THREADS=0` and `NWIIU_ASYNC_RENDER=0` explicitly. Use
`NWIIU_PAD_SCRIPT` with a saved route and log the script alongside the results.
The tracked `tools/color-splash-pad-walk7.txt` is an input format example.
Check the actual scene before scoring a route on a different save.

## 1. Renderer preparation and draw submission

Start at the stationary entrance, then follow the moving plaza route.
The entrance drew about 1,200 draws per frame. The walk drew about 1,480.
Measure exclusive texture and sampler resolution, uniform construction,
prepared-draw cache validation and backend submission cost. Find one
repeated operation that can be skipped or reused while preserving guest
writes, render-target dependencies, live descriptor and sampler state,
fault behavior and draw ordering. Compare lower CPU scope time with
actual FPS and frame-time changes. Keep the already validated XXH3
change. Prior larger batches, geometry-only keys, pure PM4 decode reuse,
redundant index copies and the descriptor/direct-shader pair failed to
show a reliable sustained gain. Use a different mechanism for the next
trial.

## 2. GX2 retirement, arena pressure and map hitches

Match the slow plaza section by camera, movement and draw load. Large
retirement sweeps spent about 33 of 36 ms erasing host records. A private
30-swap crowded cleanup trial cut the largest sweep to 14 ms. The route
entered the waterfront earlier in that run, so confirm with the same
binary at 120 versus 30 swaps and matching scene landmarks. Keep bound
payloads, active lists, idle-age rules, memory budgets and fallback.
Retain it only if the tail benefit repeats. If the comparison fails, time
object destruction and allocator churn and try a bounded change there.

Use a fixed world-map node and zoom, plus a matched navigation path. Keep
the roughly 1.45 s map transition distinct from first-draw compilation.
A 115-record shader journal cut estimated time to the map in one run.
Repeat with identical cache blobs and report startup and first-render
time. Guest PC samples put the separate load stall in byte-scanning and
comparison blocks near `0x0243D100`. Count calls and compared bytes at
the sampled callers before changing guest code.

## 3. Sustained guest CPU work and GPU limits

After the renderer trial, sample the winning build at the entrance, the
moving plaza, warm Ruddy Road and the restored rainbow fountain. Confirm the
share of generated guest work before targeting a routine. Start with
the bounded integer region in shard 2735 if present in the shared code.
Verify that dispatch registration actually routes through it and that
live cases enter the optimized region. Require differential agreement
for guest registers, memory writes, faults, instruction budgets and
callback/patch boundaries. Earlier region linking and dispatch experiments
showed small or neutral results. Prioritize a hot routine where local
register state removes measurable repeated guest loads or stores.

Capture synchronized CPU and Metal measurements in demanding scenes.
The restored six-star fountain produced roughly 61–63 ms swap intervals
and averaged 17.48 ms on-GPU in a separate capture. Work on an individual
shader or submission change when a timed pass or GPU wait shows a meaningful
critical-path contribution. Measure a warm castle crossing and an
effects-heavy battle as additional checks. First-visit compilation belongs
in the startup and hitch record.

## Evidence and keep or revert decisions

- Use the same save, route, camera, mode, resolution, sound, frame cap,
  focus and shader-cache state for control, candidate and returning
  control. Reverse the order for a close result. Keep builds and heavy
  profilers outside clean FPS windows.
- Log `NWIIU_FRAME_TIMES=2` and report FPS, mean, p95, p99, percentage
  over 34 and 50 ms, and maximum frame time. Preserve genuine in-game
  stalls. Record focus interruptions or scene mismatches beside the run.
- Score the same fountain route before every promotion. Compare survivors
  on the full moving plaza, Ruddy Road and fixed and moving world map.
  Check the capped waterfront and tower, the restored fountain, and the
  late-game route before calling the combined build ready.
- Use these prior local runs as orientation: entrance 24.63 FPS/40.60 ms,
  moving plaza 20.62/48.50, warm Ruddy bridge 25.34/39.47, fixed map
  27.88/35.87, restored fountain 15.86–16.41/61–63, and warmed castle
  entrance 29.99/33.34. The fork's ~29.5 FPS run is a separate fixture
  until same-save, same-camera and full-audio measurements establish parity.
- Integrate repeatable gains with correctness evidence. Keep ambiguous
  candidates in isolated branches or patches. At the end, compare the
  combined winner with the preserved reference and document the remaining
  budget gap by scene. Record exact build revisions, settings, routes,
  rejected variants, and tests. Stop test games normally. Keep saves, dumps,
  generated sources, binaries, caches and raw playtest files out of Git.

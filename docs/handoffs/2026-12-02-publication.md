# Integration-to-publication handoff — 2026-12-02

## Publication state and provenance

This is the consolidated record of work since taking the friend's integrated
branch. Read [current engineering state](current.md) for the immediate next task,
and [TODO](../../TODO.md) for outstanding work. Detailed reports linked below
retain configuration, measurements, exclusions and local artifact locations.

- Local checkout: `Paper-Mario-Color-Splash-Recomp-safety`.
- Branch: `codex/color-splash-safety-2026-12-01`.
- HEAD / pinned friend base: `eef5231f8d09b2492cd0fa22ae2b92357ae75a88`, from
  `computerguy526/Paper-Mario-Color-Splash-Recomp`, `wiiu/main`.
- Last reviewed revision: `6a4d9c1ee586340b2729ab3f3b120020ea5a3746`.
  Local Git confirms **38 commits / 58 changed files** through the pin.
- Earlier public snapshot `5db9363` is an ancestor, **42 commits** behind the
  pin. These counts have different starting points; neither means four missing
  commits. Integration was complete before the later local experiments.
- Subsequent safety/runtime/tests/docs changes are included in this handoff
  revision. Preparation preserved the mixed staged/unstaged work; publication
  explicitly includes the complete 47-file inventory below, including new files.
- Destination: **Kavsta/Paper-Mario-Color-Splash-Recomp**, publication branch
  `main`. Here **`upstream` is Kavsta's remote; `origin` is the friend's**.
  The configured author name is `Kavsta`; no identity change was made.
- The user authorized publication after local preparation. A single start fetch
  confirmed public `upstream/main` still at `5db9363`, an ancestor of this work:
  no conflict merge was required. The publication uses an explicit destination,
  `upstream HEAD:refs/heads/main`, without a force-push. Later server changes
  would cause a normal push rejection rather than overwrite collaborators.

## What is included from integration onward

| Work | Implementation / outcome | Evidence |
| --- | --- | --- |
| Friend's integrated branch | Full pinned history retained, including renderer, LZ/HLE, movie/profile/launcher work; not selectively reconstructed | [Safety integration](2026-12-01-safety.md) |
| Replay arena safety | Bound texture/colour descriptor ranges, abandoned bound blocks/tails and active nested lists protected during retirement/pressure reclamation | Runtime regression covers live bytes, rebinding/reuse and pending immutable snapshots |
| LZ11 lifetime | Machine-owned hook sessions; joinable jobs; independent/recreated sessions cannot reuse abandoned jobs at identical guest keys; worker exceptions decline the native path | Machine/session checks and loading-time graceful shutdown; no universal loading/crash claim |
| Optional CPU instancing | Custom divisors and partial groups handled; unsupported/missing divisors reject explicitly | Synthetic divisors 1/2/3; remains opt-in, incomplete shader-ID semantics |
| PC sampler safety | Owned PC/LR/thread snapshots replace live CPU pointers; per-host targets, scope cleanup and joined worker | Focused concurrent/lifetime tests; historical standalone ThreadSanitizer check |
| Synchronous staging reuse | Existing immutable reuse controller made reachable in synchronous rendering | About 2.2 MB/frame saved; unchanged ~15 FPS, remains off |
| Persistent vertex residency | Owned immutable geometry, bounded cache, pinned pending resources and transient fallback | Unit/Metal checks; less traffic but no demonstrated gameplay FPS benefit |
| Direct/loop/function regions | Temporary sidecars connect original lifted bodies with budget/patch/hook/fallback guards | Differential matrices and real-state checks; about 49% counted instruction coverage did not improve scene FPS |
| Local-state/accounting trials | Whole/field-array state variants tested in temporary artifacts | Mixed/worse kernel results; not promoted, not true individual-register lowering |
| Fragment shader optimizer | Optional SPIRV-Tools post-specialization fragment optimization; input/output validation and original fallback; immutable per-device setting | Matched full rendering benefit, tooling-unavailable check, Metal output checks, bounded route validation |
| Optimized critical path | Focused system trace plus a separate clean per-frame Metal interval | Graphics about 51% of main-thread samples; generated leaves 39%, executor 6%; overlapping CPU/GPU intervals are not additive |
| Prepared command replay | Ten builtin binding families directly use shared checked helpers; custom/diagnostic/draw/other commands fall back; payload writes/lifetimes preserved | 12 differential scenarios × 3 modes; full fountain comparison unchanged at ~19.99 FPS, default off |
| Reproduction and docs | Authored experimental generators, switches, dated investigations, handoffs and backlog | Generators are source tooling; their game-derived outputs stay out of Git |

None of these results establishes whole-game compatibility or stable 30 FPS.
The general Wii U tool has not been completed by this game-specific validation.

## Performance ledger: keep controls separate

| Comparison / scene | Observed result | Interpretation |
| --- | --- | --- |
| Pinned friend versus safety, same save-block scene | 20.0 / 20.0 FPS | No median regression established from safety fixes in that view |
| Unoptimized fountain synchronous staging reuse | ~14.98 throughout | Fewer bytes, no FPS gain |
| Resident geometry / bounded native regions | ~15 FPS; variants mixed or worse | Not a playable gain; caches and sidecars remain experimental |
| Full-rendering fragment comparison | Baseline/candidate/baseline/candidate/baseline: 14.69 / 17.04 / 13.985 / 17.21 / 14.75 | About 16.6% higher candidate window medians; actual matched benefit |
| Canonical optimized entrance, later clean profile | Median 19.965 FPS | Different run/configuration checkpoint; not a new percentage against the earlier baseline |
| Optimized clean Metal metrics | Frame interval 50.10 ms mean; on-GPU 16.66 ms mean | CPU/graphics production warrants attention; not 33.44 ms of measured recoverable CPU work |
| Prepared replay, same optimized fountain | 19.985 / 19.990 / 19.985 / 19.990 / 19.980 FPS | All windows focused/full rendering; no useful FPS gain despite ~41% typed command count |

Instruction coverage, dispatch counts, fewer copied bytes and reduced-rendering
diagnostic throughput are not gameplay performance. Exclude interrupted focus,
movement, cold compilation and instrumented recording intervals from controls.
One canonical prewarm took 16.2 seconds despite a warm disk cache; a later warm
launch took about 10.1 seconds. These are not controlled startup distributions.
Shader optimization remains off by default until startup and broader acceptance.

## Playtest progress and unresolved symptoms

- Title, opening movie and controllable gameplay are reached. The saved route
  loads the fountain and the user has crossed to the right-hand adjacent area
  without a crash in bounded validation. This improves on earlier blocked/crashing
  runs; it does not prove long-run arena stability or every transition.
- Fresh-start feedback: first input/movie were good in one safety run; dock
  arrival ~29 FPS, ship/dialogue ~20–25, introductions ~18–20. Hammer/pier/stair
  views sometimes reached 26–30; fountain views were ~15–20. Later optimized
  animated title held near 30, map ~25–28.5 with a 29.5 peak. These are scene/run
  observations rather than a consistent 30 FPS playthrough.
- Centre-projecting particles were reported fixed. The old black silhouette-like
  artifact still needs targeted reproduction; do not attribute it to a specific
  change without a matching control.
- Missing **title-screen background music**, first-A glitches, introduction
  glitches and choppy/static-like fountain audio remain open. Low FPS correlates
  with symptoms in reports; causation has not been established. A good movie
  report does not close all earlier movie/audio/color issues.
- First battle, painting, extended progression and full-game compatibility are
  unverified. No new Wind Waker playtest was performed in this local work.

## Verification and build limits

The initial safety phase regenerated the title and completed one full native
build: 394,365 blocks, 1,916,181 instructions, 3,081 shards. Seventeen targeted
checks passed then. Later experiments reused generated objects with compatible
headers and separate runner/runtime builds to avoid repeated full recompiles.
See each report for compatibility checks and exactly which objects were reused.

Shader optimizer tests include the unavailable-tooling identity fallback and
actual Metal pixel comparisons. GPU-residency tests cover ownership and queued
draws. Region matrices cover budgets, callbacks, patches and guest state; their
large counts overlap between runs and are not additive unique coverage.

Latest verified focused set: `gx2_prepared_replay_test`, `gx2_runtime_test`,
`cafe_runtime_test`, `machine_test`, `gx2_pm4_resource_test` all passed in 0.98 s;
the existing GX2 suite also passed with `NWIIU_PREPARED_DL=1` in 0.13 s.
These were executed in the preceding engineering step. Documentation preparation
does not rerun a full build/game/suite or claim a fresh complete-suite result.
Metal-dependent tests can skip without the required backend; distinguish skips
from actual rendering acceptance.

### Collaborator setup after publication

Use the [macOS build guide](../building/macos.md) from the published revision.
A fresh collaborator build must generate/compile its own title code from its
own dump; temporary apps and machine-local object files are not deliverables.
The short relinks in these reports are not a promise of a short clean build.
Allow for the previously observed 25–40 minute full title build when needed.

The optional optimizer's CMake switch is `NWIIU_ENABLE_SHADER_OPTIMIZER`.
Detection needs `spirv-tools/optimizer.hpp`, `spirv/unified1/spirv.hpp`, and the
`SPIRV-Tools-opt` / `SPIRV-Tools` libraries. Without them the runtime builds the
identity fallback; it must not claim optimized shader performance. Explicitly
setting `-DNWIIU_ENABLE_SHADER_OPTIMIZER=OFF` builds that fallback as well.
Runtime optimization still requires `NWIIU_SHADER_OPTIMIZE=1`; building with
the optional library does not turn it on. Prepared replay independently needs
`NWIIU_PREPARED_DL=1` and is not recommended for a performance default.

For reproducing the latest comparison, match the documented Metal/profile,
host-thread/async settings, 30 FPS pacing, warm cache and actual fountain view.
Restore copied saves, never overwrite a collaborator's authoritative saves.
Use `ctest --test-dir build` and the focused target names above. For a complete
new test selection, build its targets first; an unbuilt test is not a pass.

## Next engineering work

1. Select expensive repeated structural shader/descriptor/uniform draw
   preparation by exclusive cost, then define a reusable recipe's complete
   dependencies. Keep live content checks wherever generated stores/DMA/HLE
   writes are not tracked. Do not simply widen typed command coverage.
2. True per-register function lowering is a separate substantial target;
   prior region connections/whole-array copies did not implement it. Preserve
   exact budgets, hooks, callbacks, patch guards and fault-visible guest state.
3. If returning to shaders, capture final per-pipeline costs. The existing
   system trace is not a full Metal shader capture. Pass-lifetime work needs a
   complete attachment/resource dependency model before reordering anything.
4. Retain useful changes only after short matching full-rendering comparisons,
   then test movement, introductions, audio and transitions. Keep correct game
   time and the 30 FPS cap. Preserve saves and warm shader caches.

## Publishing procedure once authorized

Use this checkout and preserve all staged/unstaged/untracked work. Review the
candidate inventory below, explicitly include new headers/tests/docs/tooling,
and exclude dumps, keys, saves, generated shards, binaries, caches, screenshots
and traces. Do not use a blanket add of arbitrary untracked files.

When publication is requested, check the fetched **Kavsta** destination once
before integrating. Preserve the pinned friend ancestry and any later public
collaborator commits. If a safe merge needs conflict resolution, preserve local
work and resolve or report it; never reset/clean/force-push to get past it.
Create the agreed commit(s) as `Kavsta`, with the default-off experiments and
measurement caveats explicit. Push with an explicit remote and branch/ref.
This document does not assert permission to overwrite `main` or discard work.

The usual app is unchanged; last game PID 28572 exited 0, zero missing HLE
imports, no logged guest fault/arena exhaustion. Controllers were restored to
baseline. Temporary test apps, saves and profiling artifacts remain local.

## Detailed record index

- [Safety integration, original playtests and control](2026-12-01-safety.md)
- [Original business-profile checkpoint and reference research](2026-12-01-business-profile.md)
- [Hot guest loops and draw attribution](../investigations/2026-12-01-fountain-loops-and-draw-costs.md)
- [Direct-dispatch proof](../investigations/2026-12-01-direct-dispatch-prototype.md)
- [GPU residency and loop regions](../investigations/2026-12-01-residency-and-loop-regions.md)
- [Call-connected function regions](../investigations/2026-12-01-function-dispatch-regions.md)
- [Major bottlenecks and fragment optimizer](../investigations/2026-12-01-major-bottlenecks.md)
- [Major optimization roadmap](../investigations/2026-12-01-large-optimization-roadmap.md)
- [Canonical shader route validation](../investigations/2026-12-01-retained-shader-validation.md)
- [Optimized CPU/GPU profile](../investigations/2026-12-01-optimized-critical-path.md)
- [Prepared replay proof and no-gain comparison](../investigations/2026-12-02-prepared-command-replay.md)
- [Runtime switches](../env.md), [build instructions](../building/macos.md)

## Candidate file inventory

The following inventory is filled from the final local tracked/untracked scope
against the pinned HEAD. It includes previous staged changes as well as later
working-tree edits. It is a publication scope, not a claim of a new code review.

<!-- PUBLICATION-INVENTORY -->

### Documentation (20)

- `CHANGELOG.md`
- `README.md`
- `TODO.md`
- `WORKING-LINE.md`
- `docs/README.md`
- `docs/env.md`
- `docs/handoffs/2026-12-01-business-profile.md`
- `docs/handoffs/2026-12-01-large-target-continuation.md`
- `docs/handoffs/2026-12-01-safety.md`
- `docs/handoffs/2026-12-02-publication.md`
- `docs/handoffs/current.md`
- `docs/investigations/2026-12-01-direct-dispatch-prototype.md`
- `docs/investigations/2026-12-01-fountain-loops-and-draw-costs.md`
- `docs/investigations/2026-12-01-function-dispatch-regions.md`
- `docs/investigations/2026-12-01-large-optimization-roadmap.md`
- `docs/investigations/2026-12-01-major-bottlenecks.md`
- `docs/investigations/2026-12-01-optimized-critical-path.md`
- `docs/investigations/2026-12-01-residency-and-loop-regions.md`
- `docs/investigations/2026-12-01-retained-shader-validation.md`
- `docs/investigations/2026-12-02-prepared-command-replay.md`

### Runtime and build source (16)

- `nWiiURuntime/CMakeLists.txt`
- `nWiiURuntime/include/runtime/display_list_retire.h`
- `nWiiURuntime/include/runtime/frame_cost.h`
- `nWiiURuntime/include/runtime/gx2_draw_prep.h`
- `nWiiURuntime/include/runtime/gx2_runtime.h`
- `nWiiURuntime/include/runtime/machine.h`
- `nWiiURuntime/include/runtime/native_hooks.h`
- `nWiiURuntime/include/runtime/resident_geometry.h`
- `nWiiURuntime/include/runtime/shader_optimizer.h`
- `nWiiURuntime/include/runtime/wwhd_gpu.h`
- `nWiiURuntime/include/runtime/wwhd_renderer.h`
- `nWiiURuntime/src/executor.cpp`
- `nWiiURuntime/src/gx2_runtime.cpp`
- `nWiiURuntime/src/machine.cpp`
- `nWiiURuntime/src/native_hooks.cpp`
- `nWiiURuntime/src/shader_optimizer.cpp`

### Tests (9)

- `nWiiURuntime/tests/frame_cost_test.cpp`
- `nWiiURuntime/tests/gpu_submit_test.cpp`
- `nWiiURuntime/tests/gx2_draw_prep_test.cpp`
- `nWiiURuntime/tests/gx2_prepared_replay_test.cpp`
- `nWiiURuntime/tests/gx2_runtime_test.cpp`
- `nWiiURuntime/tests/machine_test.cpp`
- `nWiiURuntime/tests/resident_geometry_render_test.cpp`
- `nWiiURuntime/tests/shader_optimizer_render_test.cpp`
- `nWiiURuntime/tests/shader_optimizer_test.cpp`

### Experimental reproduction tools (2)

- `tools/experiments/color_splash_function_regions.py`
- `tools/experiments/color_splash_gpu_probe.py`

Candidate scope: **47 authored files** against the pinned HEAD.
No generated objects, dumps, keys, saves, caches or traces are included.

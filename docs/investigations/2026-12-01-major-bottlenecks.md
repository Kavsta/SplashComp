# Larger execution and fragment-work targets — 2026-12-01

## Current result

Fragment-shader optimization is the first candidate in this investigation to
show a repeatable full-rendering fountain gain. One uninterrupted comparison
measured baseline / optimized / baseline / optimized / baseline medians of
**14.69 / 17.04 / 13.985 / 17.21 / 14.75 FPS**. The median of candidate window
medians is about 16.6% above the median of baseline window medians. These are
short stationary measurements, not a confidence interval or stable 30 FPS.

The implementation is retained behind **`NWIIU_SHADER_OPTIMIZE=1`**, default off.
No profile or launcher enables it. Full movement, area transitions, movies,
title behavior and another game's shaders still need acceptance testing.

The working app, saves and shader cache are preserved. All work remains local
and uncommitted. No GitHub check, merge, commit or push occurred. Only runtime,
focused-test and temporary main builds were done; the full generated title was
not rebuilt.

## Why broadened CPU regions did not establish an FPS gain

The earlier [call-connected experiment](2026-12-01-function-dispatch-regions.md)
covered about 49% of counted native instructions but stayed near 15 FPS. Three
further temporary variants were checked against it:

- Deferred instruction accounting removes per-instruction counter stores while
  restoring precise counts on faults. Callback-memory execution retains the
  original observable state. One short kernel improved about 19%, while other
  paths were neutral or up to about 8% slower than the earlier formed regions.
- A whole local CPUContext with RAII copyback was frequently slower, by up to
  about 40% in the small kernel matrix.
- Field-selected local state uses templated, otherwise unchanged semantics and
  omits unused whole fields such as the FPR array. It was mostly neutral/slower,
  by up to about 26% in this matrix.

Each variant passed 160,704 callback-memory and 160,704 fast-memory cases,
including budgets, faults, hooks and state/access ordering. The field-selected
version also passed 8,160 interpreter comparisons with all nine synthetic
regions forced through typed state. Callback observers check PC/count visibility.
These are bounded correctness fixtures, not a whole-title equivalence proof.
No production generator change or additional game boot was justified by these
mixed kernel results. Do not average synthetic timings into predicted FPS.

Temporary artifacts live under `/private/tmp/colorsplash-accounting/`, including
`comparison-summary.json`, `private-state/` and `scalar-state/`. They contain
game-derived code and must not be committed.

## GPU workload isolation

The reusable builder is `tools/experiments/color_splash_gpu_probe.py`. It writes
shadow headers and optionally compiles a temporary main and the optimizer's
identity fallback against existing objects. Shader optimization is disabled in
this diagnostic to avoid confounding workload isolation. Its output must be a
new/empty directory outside the checkout. It
rejects the checkout, its ancestors, its descendants and nonempty destinations.
Generated output gets an ignore file. Diagnostic reduced-rendering modes label
the window accordingly; their throughput must never be reported as playable FPS.

Example emission, without compilation:

```bash
python3 tools/experiments/color_splash_gpu_probe.py \
  --output /private/tmp/color-splash-new-gpu-probe --emit-only
```

Modes are selected through `NWIIU_CAPTURE_EXPERIMENT_FILE`. `stage-profile`
renders normally with timing; `baseline` restores normal rendering. The
diagnostic `probe-fragments` scissors every draw to one pixel; `probe-draws`
suppresses indexed draws while retaining CPU recording, transfers and clears.
Target-specific modes are `probe-scene` (1280x720 stream targets), `probe-shadow`
(1024x1024 stream targets), `probe-small` (other stream sizes), and `probe-direct`
(draws outside the stream path). The name “shadow” is shorthand for the target
dimensions, not a proven semantic classification. `probe-map` logs shader/target
bindings. Changing modes flushes already recorded work first.

In a visually confirmed stationary fountain view:

| Full/reduced rendering | Median FPS |
| --- | ---: |
| Baseline | 14.98 |
| All fragment footprints reduced | 19.985 |
| Baseline | 14.965 |
| Indexed draw calls suppressed | 19.96 |
| Baseline | 14.985 |

A separate target-isolation run measured:

| Mode | Median FPS |
| --- | ---: |
| Baseline | 14.535 |
| 1024x1024 footprints reduced | 14.99 |
| Baseline | 14.98 |
| 1280x720 scene footprints reduced | 19.8 |
| Baseline | 14.965 |
| Other stream footprints reduced | 14.97 |
| Baseline | 14.89 |
| Direct footprints reduced | 14.97 |
| Baseline | 14.915 |

All measured intervals passed focus/input checks. Reduced-rendering output was
intentionally incomplete. Scissoring changes pixel execution, tile/depth and
attachment traffic: this isolates scene-pass work, not pure fragment ALU cost.
The near-identical no-draw and one-pixel ceilings suggest additional vertex
suppression was not useful in these conditions. It does not establish a universal
20 FPS CPU ceiling for every scene or a benefit from dropping real draws.

Artifacts: `gpu-probe/live/` and `gpu-targets/live/` below the temporary root.
Both runs restored baseline and exited normally, without a guest-memory fault
or missing HLE import.

## Shader inspection and optimization

The target map contains 72 shader/target variants, 55 distinct renderer hashes
and 52 scene variants (33 single-target and 19 five-target variants). Cache-loaded
translations omit their GLSL strings; initial diagnostic GLSL files were empty.
A read-only cache/journal recovery recovered all 55 cached fragment SPIR-V
modules and converted them with SPIRV-Cross. These are base translations, not
necessarily the final pipeline module: the renderer still specializes alpha
testing and removes selected injected depth writes afterward.

The largest scene modules include:

| Renderer hash | Pixel shader guest address | Raw SPIR-V bytes |
| --- | --- | ---: |
| `55279BFBD1B4054B` | `0x60010E90` | 222,476 |
| `70E8BEE72E54D726` | `0x60015E20` | 188,912 |
| `D79C264764DFD946` | `0x6000C650` | 160,452 |

The translator emits a 128-element register array with a dynamic initialization
loop. Its GLSL-to-SPIR-V compiler does not request performance optimization.
Offline SPIRV-Tools performance passes with unroll hints reduced these modules
to 87,628 / 75,824 / 61,024 bytes; all passed Vulkan 1.0 SPIR-V validation. The
largest optimized MSL no longer contains that register array/initialization loop.
Smaller source alone does not prove faster GPU execution; the live comparison
below provides the performance evidence.

The depth audit did not establish a stale-cache or broad-depth-write bug.
Only the mapped `0x60010E90` shader writes the injected fragment depth, consistent
with the current narrow policy. Existing alpha/depth workarounds were retained.

Production source:

- `nWiiURuntime/src/shader_optimizer.cpp`: optional SPIRV-Tools performance
  passes, unroll hints only for loops with no existing control, binding/spec-ID
  preservation, input/output validation and original-module fallback.
- `nWiiURuntime/include/runtime/wwhd_gpu.h`: optimize fragment SPIR-V **after**
  existing depth stripping and alpha folding, before backend conversion. Vertex
  shader math, raster/depth policy, attachments and draw workload stay intact.
- `nWiiURuntime/CMakeLists.txt`: optional headers/libraries. Builds without them
  keep an identity implementation; `NWIIU_ENABLE_SHADER_OPTIMIZER=OFF` also
  disables discovery. No new mandatory collaborator dependency.

The production option is immutable per GPU instance, so prewarm/render workers
share one variant and its pipeline map. The temporary comparison instead adds
the variant to pipeline keys and flushes before switching. Optimized MSL uses
the existing content-addressed MSL cache; the original translations remain valid.
Optimization itself is currently repeated on pipeline misses, so first-use and
prewarm cost can rise. Do not enable it by default before checking startup.

## Full-rendering comparison and limitations

Temporary runner: `/private/tmp/colorsplash-accounting/shader-opt/`.
The corrected `live-repeat` run uses the copied post-fountain save, Metal,
`color-splash-fast`, cooperative execution (`NWIIU_HOST_THREADS=0`), synchronous
shader compilation/rendering, warm persistent cache/prewarming and the 30 FPS
cap. It does not run a transformed CPU region sidecar or suppress draw work.

Route: exactly **Down 1.33 seconds, Right 2 seconds once**, refreshing the UI
between inputs. Loading completed and the left fountain entrance view was
visually confirmed. No movement was sent during measurements. An earlier extra
five-second Right input was an automation mistake; the user corrected it and
that centre-view trial was discarded. Do not move farther right after arrival.

The first corrected comparison had a clean baseline median 14.93 and clean
optimized median 19.27 FPS. The following baseline window lost focus and is
discarded; this was not a completed five-window comparison. This optimized
window explains the user's observed “random” 19 FPS peak: it coincided with
the candidate switch, rather than a change to the FPS cap.

The completed warm repeat measured the five medians at the top of this report.
Each mode had six seconds to settle and ten seconds measured, with 9–10 pace
reports per window. All five had uninterrupted focus, no recorded buttons and
no shader-optimization/compilation events during measurement. Rate variation
between repeats remains; do not advertise 19 FPS as guaranteed. Afterward one
candidate screenshot confirmed the full coloured scene, Mario stationary and
the window around 16.6 FPS. No new obvious corruption was visible; this is not
complete visual/audio acceptance or pixel equality of animated game frames.

`live-repeat/measurement.json` retains the incomplete first comparison;
`measurement-warm.json` contains the complete repeat. The controller was restored
to baseline, the process was stopped and the wrapper recorded exit 0. No
guest-memory fault or missing HLE import was reported.

Focused validation of the retained implementation:

- `shader_optimizer_test`: malformed instruction bounds/fallback, register-array
  simplification, preserved resource/spec decorations and deterministic output.
- The same unit test linked to the unavailable-tooling stub passes.
- `shader_optimizer_render_test`: actual Metal rendering, baseline/optimized
  byte-identical images across 12 frames, 40 draws per frame, changed geometry
  and uniforms, dynamic register indexing, plus 80 queued draws before shutdown.
  It explicitly skips without tooling or `NWIIU_GPU_RENDER_TEST=1`; a CPU-only
  green suite does not imply GPU coverage.
- Earlier temporary switchable-Metal fixture also passed, including switches
  while draws were queued. The production option is fixed per device.
- Related Latte translation, GPU submission and MSL conversion tests passed;
  `git diff --check` passed. The reusable diagnostic builds successfully against
  the older game archive using its explicit optimizer-disabled fallback.

These tests do not establish accuracy for every game shader, Vulkan driver or
floating-point edge case. The installed optional SPIRV-Tools version is not
pinned; record versions when comparing other machines.

## Next substantial steps

1. Validate this opt-in path through movement, fountain effects, transitions,
   introductions and movies. Measure warm and first-use startup independently.
2. Profile CPU/GPU work again with optimized fragment shaders. The previous
   GPU-bound comparison could hide CPU region benefits; a combined check is now
   more informative than blindly widening regions or further upload tuning.
3. Target measured residual execution/recording costs, preserving precise guest
   fault/budget/hook behavior and draw-time state. Keep the 30 FPS cap/timebase.

Title music is missing by user report (the A sound works). Map music remains
unverified. Fountain audio is choppy and the title/A transition may have regressed;
their causes are unproven. Coarse startup logs using the same copied save do not
identify an exact visible animation and cannot rule out a short A-press hitch.

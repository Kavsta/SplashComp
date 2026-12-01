# Continue larger FPS work — 2026-12-01

Historical checkpoint. The optimized profile and first prepared-replay proof
are now complete; use [current state](current.md) and the
[publication handoff](2026-12-02-publication.md) for what to do next.

Research follow-up: read the [major optimization roadmap](../investigations/2026-12-01-large-optimization-roadmap.md)
before selecting the next implementation. It adds source-backed architectural
targets and decision criteria; it introduces no new code or performance result.

Later checkpoint: the [retained-option route validation](../investigations/2026-12-01-retained-shader-validation.md)
now completes the first bounded build/movement/transition step. A canonical test
app works; the usual app is preserved. Game closed normally, no new issues
reported. Next is the optimized CPU/GPU critical-path capture. The older
unverified-build statements below are historical; use the later report.

## Workspace and rules

Work in `/Users/kavi/Downloads/Paper-Mario-Color-Splash-Recomp-safety`, branch
`codex/color-splash-safety-2026-12-01`. Read `AGENTS.md`, this handoff, then
`docs/investigations/2026-12-01-major-bottlenecks.md` and
`docs/handoffs/current.md`.

Preserve **all staged, unstaged and untracked changes**. Recent work is not on
GitHub; this local checkout is required. Do not fetch, merge, commit or push
unless asked. Preserve saves and warm shader caches. Keep correct game timing
and the 30 FPS cap. Prioritize substantial execution/rendering improvements;
do not resume small copy tuning without evidence. Use short relevant tests,
logs and infrequent visual checks. Avoid a full generated-title rebuild until
a limited experiment justifies it.

## Verified progress

- Broader CPU regions cover about 49% of counted native instructions but did
  not improve the ~15 FPS fountain baseline. Deferred accounting, whole local
  CPUContext and field-selected state variants pass bounded correctness checks
  but have mixed/worse kernel timings. None is promoted.
- GPU workload isolation points to **1280x720 scene-pass fragment/attachment
  work**. Reduced-rendering diagnostics reached ~20 FPS; those are deliberately
  incomplete frames, not playable performance.
- **Full-rendering fragment optimization** now shows a repeatable gain:
  baseline/candidate/baseline/candidate/baseline medians
  **14.69 / 17.04 / 13.985 / 17.21 / 14.75 FPS**, about 16.6% by window medians.
  An earlier clean candidate window reached 19.27; that longer comparison later
  lost focus. Do not promise 19 FPS or stable 30.
- Retained optional setting: `NWIIU_SHADER_OPTIMIZE=1`. It runs SPIRV-Tools
  performance passes with loop hints after existing depth/alpha specialization.
  Vertex math and draw workload remain intact. The option is immutable per GPU
  instance; unavailable tooling or failed validation retains original shaders.
- Unit, unavailable-tooling fallback, actual Metal byte-identical rendering,
  Latte translation, GPU submission and MSL conversion checks pass.

Implementation: `nWiiURuntime/src/shader_optimizer.cpp`, its public header,
`wwhd_gpu.h`, CMake and two optimizer tests. No profile enables it. Gameplay
numbers came from an equivalent temporary switchable implementation; **the
ordinary game app has not been rebuilt/tested with the retained option**.

## Exact next steps

1. Inspect the retained implementation and prepare a limited build using
   existing generated objects. Validate the production opt-in during movement
   and transitions, and check first-use/prewarm costs separately. No need to
   repeat the completed stationary comparison unchanged.
2. Capture a fresh CPU/GPU profile with **optimized full rendering** at the
   same stationary fountain view. Earlier GPU-bound tests may have hidden CPU
   execution improvements. Compare combined CPU regions only after establishing
   this new control; preserve budgets, hooks, precise faults and callback state.
3. Target the measured remaining execution or command-recording bottleneck.
   Keep inconclusive experiments disabled; stable 30 FPS is unresolved.

## Run state and route

The game is **closed**, last exit 0, zero missing HLE imports, no guest-memory
fault. Controller is baseline. Working app/defaults are unchanged.

From the copied save block: hold **Down 1.33 seconds**, then **Right about
2 seconds once**, checking arrival. Refresh the UI between keyboard actions.
**Do not send a second Right after arrival**: that previously moved Mario too
far, invalidating the comparison; the user corrected it.

Artifacts: `/private/tmp/colorsplash-accounting/shader-opt/`, especially
`live-repeat/measurement-warm.json` (completed comparison), `measurement.json`
(incomplete first comparison), `manifest.json`, and `game.log`.
CPU region artifacts: `/private/tmp/colorsplash-functions/` and
`/private/tmp/colorsplash-accounting/`. Temporary game-derived code/logs must
not be committed. The reusable `tools/experiments/color_splash_gpu_probe.py`
intentionally disables optimization for workload isolation; it is not the
optimized gameplay launcher.

Outstanding separate symptoms: missing **title-screen music** (A sound works;
map music unverified), choppy fountain audio and a possible title/A-transition
hitch. Their causes remain unproven; do not assume FPS explains all audio.

# Fountain performance followthrough, 2026-12-04

Keep residency + deferred MetalFX presentation + 4 ms vsync grace. The two
remaining pairwise comparisons favor the full bundle. It is integrated into
the local source alongside the existing repaired audio and retained vertex
shader specialization. Stable 30 FPS at the fixed fountain entrance remains
unresolved; the waterfront holds approximately 29.9 FPS.

No commit or push was requested or performed. Earlier working apps and the
original friend-performance comparison binary are preserved. Private builds,
logs, profiles, copied saves and scripts live outside the repository at:

`~/Library/Application Support/nWiiURecomp/playtests/performance-followthrough-2026-12-04/`

The earlier full comparison evidence remains under the sibling
`friend-performance-2026-12-04/` directory.

## Remaining pairwise checks

One focused process, same fixed fountain left-entrance camera, Metal,
`color-splash-fast`, 30 FPS cap, host threads zero, synchronous rendering,
shader optimizer, retained vertex specialization, checked direct texture
signatures and full repaired wall-clock audio. Input is scripted only; there
is no movement after swap 1896. Each window settles for eight seconds, then
measures twenty seconds. All ten windows were accepted on their first attempt:
no focus, input or mode changes, shader compilation, heavy diagnostics or
faults within measurement. No building or profiling ran during these windows.

| Settings | Windows | Sustained FPS range | Mean interval across windows | p95 range |
| --- | ---: | ---: | ---: | ---: |
| Residency + grace, no defer | 3 | 20.70–21.30 | 47.67 ms | 51.59–52.00 ms |
| All three | 4 | 23.50–23.72 | 42.35 ms | 45.58–46.70 ms |
| Defer + grace, no residency | 3 | 22.97–23.12 | 43.35 ms | 46.47–48.43 ms |

Mean throughput is 20.979 / 23.611 / 23.068 FPS respectively. Residency is a
smaller benefit once defer and grace are active, but the full bundle wins both
throughput and tail times. Removing defer costs substantially more. Retain the
full bundle, including its already documented one-frame presentation latency.
These are renderer swap intervals, not physical display scanout or measured
input latency.

The previous clean stationary full-bundle windows averaged 23.49–24.15 FPS.
Their fastest rolling 24-frame segment reached 25.96 FPS; a short high is not a
sustained rate. The near-30 result was at the matching waterfront camera. The
old binary's recorded SHA-256 still matches: the faster build was not lost.

Evidence: `pairs1/fountain-comparison.json`, `pairs1/decision.json`, and the
older `live1/fountain-comparison.json` / `live1/fountain-highs.json`.

## Friend source/build audit

User-authorized GitHub audit captured friend branch tip
`a659cdb08dd9f7b621f907fa9a2f90b7cf4e0908` and upstream
`ed6b645fddc5aa6696f38a55555a4d3bd0937de5` once. No end-of-session fetch.
The six commits add diagnostics and the three performance features/defaults;
there is no hidden CPU compiler optimization. CPU context, memory, executor
header, PPC semantics, native/project generators, game config and macOS launcher
are byte-identical to the corresponding local base files. Current generated
host objects use arm64, `-O3`, `-DNDEBUG`, C++20.

There are relevant differences beyond the three gates:

- Friend source supplies audio once per rendered swap; local repaired audio
  supplies it against wall time and preserves independent music stream bases.
  Adopting an underfed audio path would not be an acceptable FPS improvement.
- The local build retains validated exact-source Metal vertex specialization;
  the friend profile has no equivalent. Current measurements also explicitly
  enable shader optimization and direct texture signatures.
- The published historical pad6 fountain metric is a moving dip window,
  approximately 1,500 draws/frame. This comparison stops at one entrance camera
  with approximately 1,200 draws/frame.
- Historical friend documentation describes an M-series cloud Mac, without an
  exact model for the final table. This host is an Apple M4 with 16 GiB RAM.
  That is an uncontrolled difference, not proof of the cause of the FPS gap.

Raw December 3 per-frame logs/manifests, exact final save/camera/script, and
hardware/compiler identity for the supplied 33.8 ms table are absent from the
published repository. Commit notes instead record roughly 34.2–34.5 ms. The
available evidence cannot establish a matched 29.5 FPS result at this camera.
No questions were sent to the friend.

Sources: [friend tip](https://github.com/computerguy526/Paper-Mario-Color-Splash-Recomp/commit/a659cdb),
[historical route](https://github.com/computerguy526/Paper-Mario-Color-Splash-Recomp/blob/a659cdb/docs/handoffs/2026-11-30-overnight.md).
Private audit receipts: `github-audit/findings.json` and the captured source archive.

## Integration and route acceptance

Port the seven core renderer, resident-buffer, MetalFX, pacing and frame-time
changes plus their focused tests, preserving local audio and shader work.
`color-splash-fast` defaults to residency=1, defer=1, grace=4000 us; explicit
user environment values still win. The macOS launcher retains the tested
wall-clock audio, shader optimizer and direct texture signatures by default,
with explicit overrides. No test controller is compiled into production.

Fix live capture precedence: a present `NWIIU_CAPTURE_EXPERIMENT_FILE` overrides
the environment/profile residency default. Only `resident-geometry` enables
residency through that controller; `baseline` really disables it. Without a
controller, the environment setting wins. Eight boolean combinations cover
this distinction. Async command behavior is unchanged.

A production-source partial relink reuses compatible generated guest objects;
CPU context, memory and PPC semantics are unchanged. The test app has no private
live renderer-options code. Its launch does not set the three performance
variables: this exercises actual profile defaults. Two clean fixed-camera
windows measure 23.40 and 23.18 FPS, means 42.74 / 43.13 ms, p95 45.43 / 47.48 ms.

A separate copied-save run replays the corrected plaza/stair route into the
waterfront. The matching yellow-building camera, Mario at left spawn, HP 50 and
five coins are visually confirmed. After eight seconds settling, its clean
20-second waterfront window is **29.865 FPS**, mean **33.484 ms**, p95 **34.072
ms**, 5.69% of intervals over 34 ms. There are no newly observed visual issues
in these views. This is bounded route acceptance, not whole-game validation or
an input-latency measurement. A historical full-bundle waterfront window was
29.827 FPS; baseline was 24.930 FPS, one window each.

Ten focused CTest targets pass, including actual opt-in Metal rendering for
resident geometry versus transient staging and optimized fragment shaders
versus originals. MetalFX tests execute the real scaler, including deferred
surface behavior. Existing audio and machine tests pass. The private executor
trial also passes existing executor tests in both modes. Do not describe this
focused verification as a fresh run of all historical 108 friend tests.

Evidence: `focused-tests.log`, `render-tests.log`,
`executor-tests-final.log`, `executor-sampling-enabled.json`, `integrated/build-before-executor.json`,
`integrated/fountain-defaults/fixed-fountain.json`,
`integrated/route-defaults/fixed-waterfront.json` and normal exit receipts.

## Fresh integrated profile and next candidate

Two six-second main-thread sample trees agree:

| Exclusive sample category | Share |
| --- | ---: |
| Generated guest code | 47.9–48.6% |
| Guest executor | 5.5–5.9% |
| Renderer draw preparation | 17.2–17.4% |
| GX2 replay/state | 13.4–13.5% |
| Metal batch encode/submit | 5.4–5.8% |
| Other renderer/presentation | 3.8–3.9% |
| Audio | 0.7–1.0% |
| Host waits | 0.1–0.4% |

The profiles are collected after FPS measurement and are never counted as FPS
windows. Focus holds and there are no movement, compile or fault events during
profiling. The large old vertex-copy stack has shrunk. Hot guest shard dispatch
sites include 2385 and 2735, with the numerical block `0x025BD28C` still visible.

A fresh Metal System Trace, bounded by complete MetalFX submissions, records
approximately 6.86 ms vertex, 7.75 ms fragment and 1.88 ms compute active time
per upscale interval. Those stages overlap; do not add them as recoverable
frame time. Current labels identify mixed passes, not individual shader
pipelines. This capture cannot justify a new individual shader rewrite; retain
the validated shader optimizations. CPU work remains the first target.

The executor calls `framecost::pc_sample_target` on every block even with PC
sampling disabled. That no-op helper itself accounts for roughly 1.0–1.1% of
main-thread samples. A private trial hoists its enable check to the existing
per-slice sampler scope and skips disabled calls. Both complete executor paths
are selectable in one process; baseline and candidate preserve the same guest
semantics and enabled-sampling behavior. This is a smaller measured target,
not a claim that it closes the approximately 9–10 ms remaining fountain gap.

Keep the sampler enable-check change. All seven stationary windows are clean,
with first-attempt acceptance and no profiling/building during measurement.
Candidate windows are 23.510 / 23.361 / 23.500 FPS; the four returning baselines
are 23.092 / 23.233 / 23.271 / 23.340 FPS. Compared with each candidate's two
neighboring controls, gains are 0.347 / 0.110 / 0.194 FPS (0.47–1.50%, mean
0.935%). Each candidate also has lower p95 than its neighboring-control mean.
This is a small scene-specific signal, not a precise whole-game percentage.

A clean six-second candidate sample no longer contains the disabled
`pc_sample_target` leaf. Existing executor tests pass in both private modes.
The production change is only a guard using the existing per-slice sampler
scope's enable flag; all private mode controllers and duplicated test functions
remain outside production. Fresh production executor/frame-cost tests and an
enabled-sampling executor run verify the final guard.

Evidence: `fresh-integrated-findings.json`, `integrated/fountain-defaults/fresh-*`,
`executor-trial/`.

## Labeled current shader/pass review

A separate private probe uses the current integrated renderer and retained
executor change. It labels existing Metal encoders through the previously
built SDL label shim and records each pass's actual shader mix; it does not
split or reorder render passes. The ordinary production binary contains none
of this diagnostic code or the label shim. These data rank current work and
are not FPS comparison windows or proof of the shim's absolute performance.

The seven-second capture yields 167 complete guest swaps (2525–2691), with
focus held and no scripted movement. The largest group is the 1280x720,
five-color-target, depth-enabled scene pass group: approximately **4.624 ms
vertex / 2.715 ms fragment active time per flip**, 454.5 draws/flip. Shader pair
**d43292a4 / 300f0bc1** dominates its submitted indices (about 71%) and draws
(about 67%). Those are workload shares; the full mixed-pass duration cannot be
attributed to that individual pair.

The next 1280x720, one-color/depth group is approximately 1.142 ms vertex /
0.677 ms fragment, dominated by e88edb54/0934ba56 and ca1e7d00/2c3f12da. Across
all labeled scene passes, unions are 7.115 ms vertex and 6.984 ms fragment per
flip; the stages can overlap. The largest recurring single pass instance has
median 1.532 ms vertex and 1.326 ms fragment, also dominated by the first pair.

The heaviest vertex shader d43292a4 is already one of the three exact-source
specializations retained in this build. Keep the validated shader work. A
further shader rewrite is not justified as the first route to the remaining
approximately 9–10 ms fountain gap: current CPU samples, little host waiting,
and this bounded GPU capture point first to guest execution and draw/replay
preparation. Per-pipeline counters or equivalent isolation would be required
to claim an individual mixed-pass shader's elapsed GPU time.

Evidence: `gpu-probe/fountain-probe/current-mixed-summary.json`,
`current-metal.trace`, labeled metadata in `game.log`, and normal exit zero.

## Saved winner

The named normal-launch app is
`build/color-splash/Color Splash Fountain Winner.app`. It contains the production
renderer/pacer/profile changes, repaired audio, retained vertex specialization,
shader optimizer and direct texture signatures via the macOS launcher, and the
small retained executor guard. It has no live test-mode controller. Its normal
launcher uses a separate copied fountain save under
`~/Library/Application Support/nWiiURecomp/saves/color-splash-fountain-winner/`.
Explicit user environment overrides remain available.

The default native executable is updated. Its predecessor is preserved at the
private evidence root as `before-integration-native`, with a hash in
`winner.json`. Both the protected music-fix app and the earlier good friend
comparison app match their recorded original hashes. The named app passes
strict/deep signature verification after re-signing its nested executable and
new launcher metadata. No commit or push occurred.

Final normal-launch acceptance reaches the matching fountain entrance with
normal controls, HP 50 and five coins. After eight seconds settling, a
20-second acceptance window is **23.646 FPS**, mean **42.290 ms**, p95 **45.128
ms**, with no logged input, compile or fault events. Focus and camera are
visually confirmed at both endpoints; this normal launch has no continuous
focus-transition logger, so this is bounded acceptance, not another causal A/B
window. The named winner remains running at the fountain with normal keyboard
controls. See `winner-play/final-acceptance.json` and `winner.json`.

All 21 unrelated pre-existing file/app fingerprints checked against the session
start remain unchanged. The five completed comparison/profile games exit zero,
with zero missing HLE imports and no logged guest fault/arena exhaustion. The
new named winner is the only game intentionally left running. The approximately
9–10 ms remaining fountain gap is still open; this round does not establish
stable 30 FPS there.

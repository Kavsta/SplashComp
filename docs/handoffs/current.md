# Current Color Splash handoff

Updated 2026-12-08. The `951fc63` gameplay baseline includes the merged
fast-profile and battle corrections, the LZMA 9.20 decoder, and 1,540 shader
pipeline records after the room and battle sweep. The controls update adds
native macOS title-bar display controls and shared SDL and RWUG input. See the [release notes](../release.md) for verification and the
[macOS build guide](../building/macos.md) for reproduction.

The dated performance notes below describe earlier revisions. See the
[documentation index](../README.md) for more history and the
[2026-12-02 publication handoff](2026-12-02-publication.md) for earlier
integration provenance.

## December 5 performance work

The [collaborator prompt](2026-12-05-performance-agent.md) covers the three
remaining performance tracks and the controlled playtest procedure. The
December 3 draft at `eebaf8f` records the earlier repaired-audio and vertex
shader baseline. The review candidate adds the integrated pacing defaults,
resident geometry, frame-time diagnostics and Apple silicon XXH3 index
hashing. The fork's [`wiiu/main` checkpoint](https://github.com/computerguy526/Paper-Mario-Color-Splash-Recomp/commit/a659cdb08dd9f7b621f907fa9a2f90b7cf4e0908)
contains the original pacing changes and a separate idle-wait diagnostic.
The review candidate includes the synchronous residency control fix.

## Demanding-route optimization trials

See [live trial results](../investigations/2026-12-04-demanding-route-trials.md).
Paused at the user's usage limit. The test games exited normally and the
pending runs were canceled. The protected XXH3 app is still the reference.
The two renderer candidates remain private after essentially flat
throughput across the valid windows of the partial reversed comparison.
The corrected guest shard build awaits live confirmation. The shorter
crowded GX2 interval cut the maximum retirement sweep from 36.41 to
14.09 ms. Its route progressed farther in the same swap count and needs
the same-binary returning control and repeat.

The clean protected build reached 27.88 FPS on the fixed world map and
28.28 FPS navigating. The 115-record title/map shader journal reduced
estimated startup to swap 750 by 4.13 s versus empty replay in one sequence.
The distinct 1.45 s load frame persists, with guest samples concentrated
near `0x0243D100`. The completed save added the restored rainbow fountain
at 15.86–16.41 FPS, with 17.48 ms average on-GPU work in a separate trace.
Black Bowser's Castle reached 29.99 FPS inside the warmed entrance hall
after an entry frame of 1.26 s. The evidence directory's `CONTINUE.md`
records the remaining tests and exact builds.

## Fountain-to-plaza attribution

Use the fountain entrance as the primary clean A/B benchmark, then test the
full moving plaza and warm Ruddy Road. The [comparative profile](../investigations/2026-12-04-fountain-route-attribution.md)
shows 1,201 draws/frame at the entrance and 1,483 on the plaza walk. On-GPU
work rises from 12.73 to 14.84 ms while displayed intervals rise from 41.10
to 48.80 ms and drawable wait stays below 0.01 ms on average. Texture
validation, shader preparation and GX2/guest CPU work are the sustained
targets. The reproduced arena release and retirement took 9.06 ms before
a 69.05 ms plaza frame. Retirement times of 17.54–20.74 ms on other frames
make it a separate tail-latency target. The report contains clean benchmark
windows, diagnostic provenance and promotion checks.

Warm Ruddy Road averaged 38.52 ms between displayed frames and 10.05 ms
of on-GPU work outside stack sampling. Its bridge CPU stack sample assigned
59.8% to generated guest code and the executor. Screen confirmation at the
entrance, scripted movement and comparable draw counts support the cross-check.

Add the world map to clean comparisons. Focused warm measurements with the
completed save were 27.23 and 27.52 FPS. The separate 1.44 s loading stall
reproduced with negligible pipeline cost. The focus-interrupted map window
is preserved and excluded from the comparison.

## Demanding gameplay routes

The [demanding-area baselines](../investigations/2026-12-04-demanding-area-baselines.md)
establish the moving plaza as the primary sustained target. Its first 700
walking frames average 20.62 FPS, with a worst 120-frame segment at 19.62 FPS.
The waterfront is a regression control. The completed save is staged in the
private playtest directory and loaded Ruddy Road and The Crimson Tower.
The instrumented warm bridge view measured 25.66 FPS. First visits also
showed pipeline stalls, including a 2.58 s map frame and a 646 ms bridge
frame. Repeat crossings, clean gameplay timing and first-visit hitches need
their own comparisons. Time arena pressure on the moving plaza. The completed
save playtest exited normally.

## Faster index hashing retained

The [renderer cache trials](../investigations/2026-12-04-renderer-cache-trials.md)
confirmed XXH3-128 index hashing. Mean fountain frame time improved by
0.94–1.15 ms in two bracketed comparisons, with better p95 and p99 in both.
The hash is enabled in the Apple silicon fast profile with an explicit
`NWIIU_PREP_INDEX_HASH=0` override. The clean build reached 24.63 FPS at the
fountain and 29.94 FPS after walking into the visually confirmed waterfront.
The signed `Color Splash Index Hash.app` and exact measurements are in the
renderer research playtests directory under `hash-release/`. The original
winner bundle and normal native executable are preserved.

The geometry-only key was flat on throughput. The exact PM4 cache passed
163,840 decode comparisons and showed a small performance signal with noisy
controls, so it stays private. Reuse of shader preparation, redundant
descriptor reads and retained uniforms remain open. Both test games exited
normally.

## Previous: renderer preparation and GX2 replay investigation

The user redirected work to renderer preparation/GX2 replay and requested broad
Internet research and in-game investigation before harder guest CPU work.
Read [the fresh measurements and implementation order](../investigations/2026-12-04-renderer-replay-research.md).
This priority supersedes the old three-track resume instructions. **No game,
build or test is running.** Production source, the protected winner app and the
default native executable are unchanged. No commit, push or Git synchronization;
public GitHub and vendor documentation reads were research only.

Two private synchronous diagnostic runs reach the visually confirmed fountain
with normal residency, deferred MetalFX, 4 ms grace, full audio and validated
shaders. Fresh costs: geometry key/probe/validation 2.09 ms/frame (including
0.85 ms index hashing), sampler resolution 1.57 ms, uniform construction about
1 ms. Pure PM4 decode is only 0.37 ms despite 99.96% exact repeated list inputs.
Nine batch flushes/frame hit record capacity, none byte capacity. Repeated
fragment uniforms are common, but naive byte comparisons cost more than the
measured push calls. Scopes overlap as documented; do not add parent/child costs.

The strongest first trial is faster 128-bit index content hashing. On this M4,
the standalone synthetic mechanism benchmark is 0.80–0.86 ms/current versus
about 0.061 ms/XXH3-128 NEON over 1,200 index-sized spans. **No in-game FPS gain
is established.** Then investigate narrower geometry-cache dependencies,
retained PM4/shader recipes, packed uniform identities and repeated descriptor
resolution. Do not repeat unchanged copy-removal, typed-replay or larger-batch
trials. Stable fountain 30 FPS and demanding-scene coverage remain unresolved.

Artifacts, exact builds, sources, scripts, logs and preservation receipts:
`~/Library/Application Support/nWiiURecomp/playtests/renderer-replay-research-2026-12-04/`.
Both new games exit normally, status zero. All 43 starting fingerprints match
before the three existing documentation updates. Fresh protected winner from
the earlier control: 23.897 FPS, 41.847 ms mean, 45.392 ms p95.

The resumed three-track work did test actual async gameplay: parity-corrected
async gives about 21.73–21.92 FPS against returning synchronous controls around
23.13–23.44 and is rejected. Exact shared input caching reduced copy traffic
but also lost FPS. Later dedup experiments are private/incomplete and unpromoted.
Dense dispatch and lean integer regions retain only small provisional signals;
both are deferred with guest CPU work. No new candidate was promoted.
Older private experiments remain under
`~/Library/Application Support/nWiiURecomp/playtests/three-tracks-2026-12-04/`.

The checkpoints below are historical context, not the active resume sequence.

## Previous checkpoint: investigation only; gameplay stopped

Read [the remaining frame-budget investigation](../investigations/2026-12-04-fountain-frame-budget.md).
The user stopped gameplay and implementation experiments to investigate the
approximately **8.96 ms** needed to move the retained fountain winner from
42.29 ms to 33.33 ms. No game is running; the last comparison game stopped
normally, exit zero. Do not automatically resume playtests from this handoff.

Fresh main-thread samples allocate about 54% to guest/executor and 41% to
graphics-related CPU work. These are sample shares, not additive wall-time
scopes or guaranteed savings. Source review finds repeated index copying/
hashing, shader synthesis work before cache hits, full uniform construction
and restaging, and display-list payload/state reconstruction. Prioritize broad
draw preparation and guest dispatch work. Async needs a structural redesign:
it loses normal residency/prepared-draw reuse, and GX2/capture still consume
the guest worker's frame budget. Keep the validated shaders; future heavier
areas need their own CPU/GPU critical-path evidence.

Earlier completed numerical-kernel and 48-shard higher-inlining comparisons
show no useful sustained FPS/tail improvement and stay private. Integer-only
cached regions pass bounded correctness checks, but their reversed FPS test
is incomplete; no gain established. Mixed floating regions failed FP exception
equivalence and were excluded before live use. Dense PC lookup passes bounded
correctness checks but has never been launched. None changes the winner.

Private evidence, exact trials, proposed measurements and preservation receipts
are in `~/Library/Application Support/nWiiURecomp/playtests/guest-cpu-2026-12-04/`.
All 39 preserved starting fingerprints remain unchanged outside the three
updated existing documents, including production source, the named winner and default
native executable. No new game/build/source change, remote fetch, commit, push
or power change after the investigation-only request.

## Retained fountain performance winner and current profile

Read [the December 4 followthrough](../investigations/2026-12-04-fountain-performance-followthrough.md)
for the remaining pairwise checks, friend-source audit, integration, route,
fresh CPU/GPU evidence and retained executor change.

Keep residency + deferred MetalFX + 4 ms vsync grace. Three residency/grace
windows without defer give 20.70–21.30 FPS; the full bundle gives 23.50–23.72
FPS across four windows; defer/grace without residency gives 22.97–23.12 FPS.
Full audio and the validated vertex specialization remain active. The
production profile now enables the three winning settings, with explicit
user overrides. The live capture `baseline` also correctly disables a
profile-enabled resident cache.

The integrated build reaches the matching waterfront camera: a clean window
is 29.865 FPS, mean 33.484 ms, p95 34.072 ms. The fixed fountain remains around
23–24 FPS; stable 30 is unresolved. Do not confuse short highs or waterfront
results with sustained fountain performance.

Fresh CPU samples show generated guest code/executor about 54%, renderer/GX2
work about 40%, direct host audio under 1.1%; guest audio is in the generated
code category. A small retained executor guard avoids calls
to the PC-sampling helper when sampling is disabled. Three same-process reverse
checks improve by 0.11–0.35 FPS against neighboring controls. Focused tests,
actual resident/fragment GPU comparisons and the enabled sampler check pass.

A named `build/color-splash/Color Splash Fountain Winner.app` preserves the
combined winner, with a normal launcher and separate copied save. The usual
native executable is updated; its predecessor is backed up outside the tree.
The older music-fix app and earlier good comparison app hashes remain unchanged.
All source changes remain uncommitted. The labeled GPU review identifies the
heaviest five-target pass group containing d43292a4/300f0bc1; its vertex shader
already uses the validated specialization. Final normal-launch fountain
acceptance gives 23.646 FPS, mean 42.290 ms, p95 45.128 ms, with focus/camera
checked at endpoints. The named winner was subsequently stopped; **no game is
running** during the current investigation. Earlier comparison games exit zero with no faults or
missing imports. All 21 unrelated starting fingerprints remain unchanged.

## Previous checkpoint: renderer preparation and direct texture reads

Read [the preparation investigation](../investigations/2026-12-03-render-preparation.md).
New exclusive scopes identify ~2.1 ms/frame staging, ~1.05 ms uniform packing
and ~1.67 ms texture-signature work. Pipeline cache lookup is only ~0.095 ms.
The existing `NWIIU_TEX_SIG_FAST=1` path lowers signature cost to ~1.19 ms;
the extra private sample-cache layer adds almost nothing and loses ~0.15 FPS
against neighboring direct-read controls. Keep that new cache private.

Fresh signature/memory tests plus 8,064 bounded-table comparisons pass. A live
cached/direct check matches 1,152 signatures with direct reads enabled; the
earlier inactive-gate setup is excluded. Ten focused full-audio windows show a
modest direct-read signal with variable controls, not stable 30 FPS or a precise
whole-game percentage. The unchanged original executable also passes startup,
map/save/fountain route acceptance with the existing flag on: **19.965 FPS**.
No new probe/cache code is in that original executable. Defaults remain intact.

**No game is running.** All five games stop normally, exit zero; last PID 90753.
No logged guest fault/arena exhaustion/input error or missing HLE imports.
All 21 existing authored files and the protected working-app hash matched before
docs edits. No production source/export/profile change or full generated build.
No GitHub/fetch/merge/commit/push. Keep repaired music, stream bases, Mute/Unmute,
Metal, fast profile, optimized shaders, host threads zero and normal rendering.

Next split staging bytes/cost into vertex versus index data and select reuse
only with immutable input and batch/resource lifetime proofs. Prior vertex-only
reuse/residency and exact-index geometry lookup were neutral; do not repeat
unchanged. Broader binding/uniform/draw recipes remain unimplemented. Stable
30 FPS is unresolved; movie work deferred. Persistent scripts/apps/results and
checkpoint: `~/Library/Application Support/nWiiURecomp/playtests/render-preparation-2026-12-03/`.
Read `CONTINUE.md`; game-derived artifacts and raw logs stay outside Git.

## Earlier: smaller executable tested; no fountain FPS gain

Read [the link-only comparison](../investigations/2026-12-03-dead-strip-fountain.md).
Fresh normal / smaller / normal focused fountain windows with full repaired
audio measured **19.950 / 19.685 / 19.975 FPS**. All passed on the first attempt
with the same fixed settings and visually confirmed left-entrance camera.
The smaller executable boots and reaches the fountain but shows no FPS gain.
Keep it private; no production linker flag/source change or rebuild today.
Its 28.6 MB machine-code reduction is not a performance improvement.

**No game is running.** All three runs stopped normally, exit zero; last PID
89075. No guest fault, arena exhaustion or missing HLE imports were logged.
Preserved authored files and protected working-app hashes matched before docs
updates. No GitHub/fetch/merge/commit/push. Keep real-time music, independent
stream bases and Mute/Unmute, Metal, `color-splash-fast`, optimized shaders,
host threads zero and normal rendering. Stable 30 FPS remains unresolved.

Next investigate reusable normal-renderer binding/uniform/target preparation
with complete dynamic dependencies and bounded output/invalidation/fault proofs,
or true per-register CPU promotion. Neither is implemented yet. Do not repeat
the neutral code-size/geometry tests or promote small private region signals.
Today's unchanged normal app near 20 FPS is not an optimization gain over a
separate day's ~18 FPS session. Movie work remains deferred.

Persistent evidence is under
`~/Library/Application Support/nWiiURecomp/playtests/normal-fountain-2026-12-02/`;
read its updated `CONTINUE.md` and `link/comparison-2026-12-03/results.json`.

## Earlier: normal fountain follow-up stopped for usage limit

Read [the normal-renderer follow-up](../investigations/2026-12-02-normal-fountain-followup.md).
**No game is running.** All test runs exited normally, zero; last PID 84024.
No production source/export change or substantial new FPS gain was promoted.
Keep repaired real-time audio and mute control, Metal, `color-splash-fast`,
`NWIIU_SHADER_OPTIMIZE=1`, host threads zero and normal rendering. No GitHub,
fetch, merge, commit or push. Stable 30 FPS remains unresolved.

Two bounded experiments are complete. An exact-index geometry lookup passes
72 checks plus 512 live same-draw comparisons, but five fountain windows are
18.250/18.130/18.250/18.310/18.095 FPS: no repeatable gain. Current-audio function
regions pass both 160,704-case matrices and 1,154 real-state checks; five windows
are 18.120/18.210/17.930/18.105/17.960 FPS, only a small ~0.16–0.19 FPS signal
against adjacent controls. Keep both private rather than expanding coverage.

At the December 2 checkpoint, a link-only candidate was ready (now tested above):
`-Wl,-dead_strip` removes 28.6 MB of machine
code and preserves every dispatcher/registration symbol (3,081 each). The
normal control's machine-code section matches the working app exactly. At that
checkpoint, no fountain FPS comparison had been completed and the smaller
executable had not been booted. The launched control's last scene was not
visually confirmed before the stop. Do not label its log rates as fountain FPS.

The pending next step at that checkpoint was fresh normal / smaller / normal
fountain controls (completed above), keeping full
audio and fixed settings, if investigating this candidate. Require actual FPS
and route/output/fault acceptance; size alone is not a win. Longer-term binding/
uniform/target recipes and true per-register CPU promotion remain unimplemented.

Persistent scripts, apps, checked inputs and results:
`~/Library/Application Support/nWiiURecomp/playtests/normal-fountain-2026-12-02/`.
Read `CONTINUE.md`; use its rebased launchers and new run names. Historical
manifests keep temporary paths. Pre-existing source and protected app hashes
were checked before these documentation edits. Movie work stays deferred.

## Earlier: larger FPS targets; normal renderer retained

The user prioritized larger gameplay FPS gains over recovering the small audio
cost. Read [the larger renderer investigation](../investigations/2026-12-02-larger-fps-renderer-path.md).
Keep repaired real-time music and Mute/Unmute, Metal, `color-splash-fast` and
`NWIIU_SHADER_OPTIMIZE=1`. Stable 30 FPS remains unresolved.

New exclusive scopes identify repeated backend recording (~3.74 ms/frame),
geometry (~3.01), replay (~3.00), textures (~2.62), flush encoding (~2.05) and
other preparation costs. Instrumented scopes are not guaranteed recoverable
time. A GPU-only MetalFX input experiment matches four real frames byte for
byte but has no FPS gain in five interleaved windows; leave private.

An isolated async-render control with host threads zero falls to ~10 FPS.
Existing smaller snapshots reduce reported traffic from ~2.4 GB/s to ~450 MB/s,
but copying alone does not explain the slowdown. Async mode rejects GPU surface
shortcuts and performs tiled guest-RAM copy/clear work. A private ordered
GPU-owner request prototype passes 25 routing cases plus GX2 regressions and
recovers **16.380 / 10.805 / 16.760 FPS** for GPU-on / original fallback / GPU-on
in the same focused fountain view. It still loses to normal rendering:
**17.810 FPS before and 17.980 after**. All five windows are clean. No candidate
is promoted and no production source/export change was made in this block.

Next prioritize bounded reusable draw preparation on the normal renderer,
with complete dynamic-state/content validation and output/fault proofs.
Async work needs cheaper producer capture plus dedicated FIFO/error/lifetime
tests and a gain against normal rendering before integration. Do not claim
async-control recovery as a gain over the working build or enable it by default.

**Normal rendering is running at this snapshot**, PID 82128, confirmed fountain
left entrance, full audio, no future scripted input/heavy capture/profile.
It is the unchanged working executable in a separate control bundle. Earlier
prototype PID 81892 stopped normally, exit 0; no guest fault, arena exhaustion
or owner-thread failure observed. Check process identity before acting: PIDs
and live paths may expire. Persistent scripts, private apps/headers, hashes,
logs and checkpoint:
`~/Library/Application Support/nWiiURecomp/playtests/larger-fps-2026-12-02/`.
Read `CONTINUE.md`; historical run manifests retain temporary paths. Existing
source changes and protected app hashes are preserved. No GitHub/fetch/merge/
commit/push. Movie work stays deferred.

## Earlier: DRC filter proofs and a small FPS improvement signal

Read [the filter experiment](../investigations/2026-12-02-audio-filter-cycles.md).
Two isolated prototypes preserve the repaired music/clock/mute path. Validating
sample/scratch spans once is faster in a kernel benchmark, but does not establish
a fountain FPS gain. A second prototype detects exact repeating filter states
on verified zero input, preserving signed zeros, history, output and guest
instruction accounting. It passes 204,812 synthetic differential cases across
four rounding modes and 64 live whole-loop states across six buffers/four
coefficient sets. This is bounded equivalence evidence, not whole-game proof.

Five clean focused fountain windows, original/cycle/original/cycle/original:
**17.260 / 17.500 / 17.320 / 17.655 / 17.400 FPS**. The candidate beats neighboring
baseline averages by 0.210 / 0.295 FPS; overlapping ranges and few repetitions
limit confidence. Separate selected filter CPU sample shares fall from
3.58 / 4.49% to 0.80%, including the candidate. Do not call this recovery of
the full ~1.3 FPS cost or compare absolute rates across separate sessions.

Keep the prototype outside production pending stronger performance/longer-state
coverage. It requires cooperative execution, enforced by its launcher only.
Next trace remaining suspected codec shards 2735/2736 with bounded PC/LR and
callback evidence; `0x02680128` is a sampled site, not a proven decoder identity.
No production source/export changes; pre-existing files and working music app
hashes were verified unchanged before these documentation updates. Repaired
music and the mute button remain intact. Stable 30 FPS is unresolved.

**No game is running.** Both isolated tests stopped normally, exit 0; latest
PID 69364, confirmed fountain left entrance, full audio/controller baseline.
No guest fault, arena exhaustion or live proof failure logged. Persistent
scripts/results/private app/checkpoint:
`~/Library/Application Support/nWiiURecomp/playtests/audio-filter-2026-12-02/`.
Read its `CONTINUE.md`; historical manifests retain original temporary paths.
No GitHub/fetch/merge/commit/push. Movie work stays deferred.

## Earlier: original fountain audio regression reproduced and isolated

Read [the fountain regression result](../investigations/2026-12-02-fountain-audio-regression.md).
The original pre-audio optimized app was taken all the way into the visually
confirmed fountain entrance: **19.97 FPS**. On the repaired app, the same-camera
live sequence is **audio 18.635 / swap-clock 19.970 / audio 18.700 / no-aux
19.340 / audio 18.680 FPS**. Each accepted window has eight seconds settling and
twenty seconds measurement; focus-changing attempts are retained but excluded.
The unfinished earlier pre-audio run was still at title and supplies no gameplay
evidence. Map before/after the latest stream fix was 24.695 / 25.440 FPS;
fountain 17.650 / 18.080, not the original pre-audio comparison.

The corrected real-time clock adds a repeatable **~1.3 FPS** cost in this view.
The old clock nominally supplied only 66.6% of required samples at ~20 FPS;
full audio schedules ~333 rather than ~222 quanta/second, including guest
filter/decoder/callback work on the cooperative execution path. This does not
close every historical 20 → 17.5 or 13 FPS observation. Separate CPU samples
show more DRC filter/decoder-related generated work, while host mixing remains
a small scope. A no-aux control improves this time, unlike the earlier nearly
neutral control; do not claim an invariant precise auxiliary cost or drop music.
Next target measured guest filter/decoder/callback cost with correctness proofs;
retain proper cadence, routing, independent stream bases and filter history.

**Stopped at the user’s request. No game is running.** Repaired game PID 41820
exited normally (0) after SIGTERM; last scene was the confirmed fountain entrance,
keyboard control, mode `audio`, no future scripted input/heavy capture/profile.
Title PID 39949 and pre-audio PID 41327 are also stopped. The preserved working app
is still `build/color-splash/Color Splash Music Stream Fix.app`. Persistent
scripts/results/source checkpoint are under
`~/Library/Application Support/nWiiURecomp/playtests/map-gameplay-regression-2026-12-02/`.
No new runtime code/build or implementation-test rerun in this block; source
changes preserved, documentation only. Whitespace/link checks pass. No guest
fault/arena exhaustion logged through verification. No GitHub/fetch/merge/commit/
push. Stable 30 FPS and broader map/gameplay sound quality remain unresolved.

## Earlier: title music stream handoff fixed and cross-validated

Read [the title music result](../investigations/2026-12-02-title-music-stream-handoff.md).
The user prioritized audio quality and selected the title. They report its
corrected music sounds **perfect**; requested sample cross-checks are complete.

Cause: queuing a future allocation with `AXSetVoiceLoopOffsetEx` immediately
changed the live decode base. Independent current/loop/end bases now switch
at the actual loop point, with proper reference-base conversions. No decoder
math, filter, gain, scheduler or render change was made.

Both 576,000-sample source channels match their aligned original track with
RMS error **0.845 / 0.795 PCM units** and correlation **0.999999926 / 0.999999944**.
Stale runs of eight or more samples fall to zero. Auxiliary/final callback
buffers and host capture preserve output exactly in this passage; no clipping.
Tiny codec residuals remain; this is not bit-identical AAC decoding. A shared
1.062-second passage also confirms the before/after improvement.

The regression fails before the fix and passes afterward for PCM16/PCM8/ADPCM,
independent bases, mid-frame boundaries and backward transitions. Final
CafeRuntime/Machine tests and whitespace check pass. Bounded opt-in
`NWIIU_AUDIO_CAPTURE_DIR` is documented in the report/environment guide.

At that checkpoint **title PID 39949** was running, audible, keyboard control,
no scripted A presses, mode `audio`, bounded capture complete. It has since
stopped normally for the fountain regression comparison above. Prior PIDs 37798,
39065 and 39438 stopped for these tests. No fault/arena exhaustion is logged
through verification. Preserved working app:
`build/color-splash/Color Splash Music Stream Fix.app`. Persistent evidence and
a normal title launcher are in
`~/Library/Application Support/nWiiURecomp/playtests/title-audio-2026-12-02/`.
All edits remain local/uncommitted; no GitHub, fetch, merge or push.

Next audio step: recheck map/gameplay with this shared stream repair. Their
earlier distortion reports may be outdated but are not yet revalidated. Title
success does not close movie audio, whole-game quality or stable 30 FPS.

## Earlier: three audio-cost investigation steps completed

Read [guest attribution and the host-buffer experiment](../investigations/2026-12-02-audio-work-costs.md).
The confirmed fountain entrance route is startup A at swaps 450/600/750/900,
four-swap holds; verify the colored save-block start, hold S 1.33 seconds then
D two seconds **once**, release and wait. The route succeeded and the fountain
entrance view was visually verified before the idle comparisons.

DRC final callback `0x025BD190` executes about 103,666 guest instructions/call,
versus 2,805 for TV `0x025BD464`. Auxiliary callback `0x026DB378` averages
11,094 and frame callback `0x026E96E0` 9,480. Timings are inclusive callback
latency, not exclusive CPU time. Temporary native-batch probes identify matching
PC/LR callers for the table/transform path around `0x0267FB10`, `0x0267FE4C`
and `0x0268079C`. Exact codec symbol/algorithm remains unproven; no guest filter,
decoder, scheduler or pacing shortcut was made.

The host candidate stages audio planes and offers opt-in checked bulk access.
Twenty pipeline scenarios compare all samples and guest-visible audio buffers
byte-for-byte between scalar/bulk paths. Focused CafeRuntime and Machine tests
pass after the final diagnostic-bound change; whitespace check passes.
Five clean full-audio windows: **scalar 17.160 / bulk 17.420 / scalar 17.370 /
bulk 17.430 / scalar 17.610 FPS**. No repeatable FPS gain; bulk stays off by
default. CPU samples show host mix/finalize/capture about 1.54% / 0.63% / 1.18%
in scalar/bulk/scalar order, a small scope. Different camera from the earlier
comparison is possible: do not treat historical cross-run rates as an A/B.
Stable 30 FPS and low-note/glitch quality defects remain unresolved.

At that checkpoint PID 37798 remained running; it has since stopped for the
title investigation above. Mute changes host gain only. Old PID 36769 stopped
normally, exit 0. The preserved final app is
`build/color-splash/Color Splash Audio Work.app`; it adds only profiler collection
limits over the measured app and has not had a separate gameplay relaunch.
Persistent scripts/evidence/checkpoint are in
`~/Library/Application Support/nWiiURecomp/playtests/audio-work-2026-12-02/`.
No guest fault/arena exhaustion is logged through this block. All source edits
remain uncommitted; no GitHub, fetch, merge or push. Keep the music/mute work.

Next: prove any guest numerical optimization bit-for-bit before a live comparison;
do not repeat neutral region experiments or bypass silent-channel filter state.
Further decoder work needs algorithm/thread/asset lineage rather than a guessed
symbol. Rendering remains the larger overall 30 FPS task. The audio clock stays
opt-in, and missing music quality is not marked fixed.

## Earlier: focused fountain clock comparison completed

Read [the audio/FPS result](../investigations/2026-12-02-audio-fps-comparison.md).
The preserved app hash was verified, launched with the checkpoint's exact lean
flags, and the user confirmed the stationary focused fountain camera. Five clean
20-second windows: **audio 18.430 / no-aux 18.645 / audio 18.295 / swap-clock
19.920 / audio 18.385 FPS**. No focus loss, input, cold compile, fault or mode
change in those measurement windows. The reported 13 FPS was not reproduced;
do not dismiss that earlier observation or claim a full regression fix.

Real-time supply costs about 1.5 FPS in this view compared with the swap-clock
control, which previously underproduced sound. Disabling auxiliary callbacks
alone does not recover 20 FPS. Keep proper music routing; do not describe silent
or underfed audio as a playable optimization. Clock option remains opt-in.
Separate audio/swap/audio CPU samples show host mix/finalize/capture only
~1.1% / 0.4% / 1.3% of main observations. Suspected codec shards 2735/2736 and
the file containing final callbacks `0x025BD190` / `0x025BD464` plus numerical
loop `0x025BD28C` rise with real-time supply. Semantic/exclusive attribution is
the next step; avoid a blind decoder or scheduler rewrite. Sample percentages
are not unprofiled frame milliseconds.

At this earlier checkpoint PID 36769 remained running; it has since been
stopped normally for the latest test above. Controller restored to `audio`; mute changes
host gain only. No missing-import/fault completion claim is made for the ongoing
process; no guest fault/arena exhaustion is logged. Artifacts and helper scripts
are in the persistent audio-fps-2026-12-02 playtest directory. No runtime/source
behavior edits, builds, implementation tests, commits or remote operations were
performed in this continuation. Preserve all earlier dirty source changes.

## Historical sleep checkpoint (comparison now completed)


User requested stopping for the night on 2026-12-02. **No game is running.**
The clock test PID 33665 stopped normally by requested SIGTERM, exit 0.
The next build is finished and preserved outside temporary storage:
`build/color-splash/Color Splash Audio Comparison.app` in this checkout.
It has not yet had a gameplay comparison. Source edits remain uncommitted.

The user reports the previously ~20 FPS fountain now reaches only ~13 FPS.
Treat this as a material regression report. A 3-second CPU sample assigns about
35 / 1571 main-thread samples to Machine::begin_callback, with mixer/finalization
inside that branch. This is ~2.2% for host stages, **not** total audio cost or
proof that audio cannot explain the regression; guest callback work runs through
normal generated-code dispatch. Do not claim recovered FPS or dismiss the report.

The new build supports `NWIIU_AUDIO_EXPERIMENT_FILE` modes `audio`, `no-aux`
and `swap-clock`. `audio` keeps the new restored path and configured clock;
`no-aux` omits auxiliary guest callbacks/returns (diagnostic silence, not a fix);
`swap-clock` keeps auxiliary processing but uses the older swap-based supply.
Modes switch during service with a log marker and reset the host-clock origin.
Queued earlier callbacks drain normally; discard warmup after switching.

A persistent launcher/checkpoint is at
`~/Library/Application Support/nWiiURecomp/playtests/audio-fps-2026-12-02/`.
Run its `run.py` with Python, keeping that process alive while testing. It uses
the preserved app, a copy of the supplied save, real audio, Metal,
color-splash-fast and shader optimization. Host threads/async rendering/shader
async are explicitly off to match the earlier canonical controls. Heavy audio/FS
traces and frame dumps are off. Keyboard only, **no scripted buttons**, no timeout.
`checkpoint.json` records the app hash; a local source patch and CPU/supply
measurements are preserved there, outside Git. Original apps/saves remain intact.

The user agreed to return to the same fountain camera after this restart.
Tomorrow: launch, let the user navigate, wait for **Ready**, then compare
`audio / no-aux / audio / swap-clock / audio` in that stationary focused scene.
Use clean 15–20-second windows after warmup; reject input/focus loss/cold compile
windows. The controller logs focus changes via `CAPTURE-FOCUS`, mode changes via
`AUDIO-EXPERIMENT`, and presented rate via `PACE-STATS`. The mute button only
changes host gain, so mute is not a control for audio CPU work. Preserve all
existing edits and diagnose the regression before promoting timing or making
broad scheduler/audio changes. Twenty scheduler scenarios pass in Machine test;
the latest focused CafeRuntime/Machine checks pass. Previous eight related
CTest checks also passed before the small comparison-controller addition.
No commit, fetch, merge, push or GitHub operation was done.

## Latest music fix and mute control

Read [the implementation and validation report](../investigations/2026-12-02-auxiliary-music-fix.md).
Auxiliary sends/callbacks/returns now reach output, and the selected AX renderer
rate is honored. The real auxiliary ABI has **three** arguments: channel-pointer
table, user data and `{u32 channels, u32 samples}`. Game code confirms this; the
older two-argument header/report was incomplete. Color Splash selects 32 kHz,
96 input samples per 3 ms, then host output is converted to 48 kHz.

The user confirms the top-right Mute/Unmute button works in both directions.
It only changes host stream gain; decoding/callbacks continue. The user also
reports substantially better intro music after the renderer-rate correction.
**Music quality is not fully fixed:** intro has unwanted low notes, map is
recognisable but has tuba-like notes/minor glitches, and gameplay retains
short low notes/glitches.

A saved-game control supplied 7.56 audio seconds over 12.001 host seconds.
The opt-in `NWIIU_AUDIO_WALL_CLOCK=1` run supplied 11.88 / 12.001 seconds
(rounded trace counters). The user reports gameplay music now at correct speed
and map music more recognisable. This option supplies audio by elapsed host time
at existing service points; it changes no game/render clock. It stays off by
default pending movie/long-session checks. The host ring now holds 64 blocks.
This identifies/corrects an undersupply mechanism, not the cause of every deep
note or glitch. Next isolate per-voice samples and auxiliary processing against
the original track to locate remaining distortion; do not guess at effects or
change scheduler/guest speed.

Runtime/native builds, 17 new scheduler scenarios inside Machine test and eight
targeted CTests pass. No full shard rebuild, commit, fetch, merge or push.
All edits remain local. Original apps/saves are preserved. The test build and
manifests are under `/private/tmp/colorsplash-music-clock-20261202/`, using
shader optimization, Metal and color-splash-fast. Final process status follows.

## Earlier music diagnosis checkpoint


Read [the missing-music diagnosis](../investigations/2026-12-02-missing-music.md).
Reviewed the local changes since Monday 2026-11-30 09:00 Sydney; none repairs
AX music mixing. Rebuilt current `ed6b645` runtime/canonical main and repeated
checks with `NWIIU_SHADER_OPTIMIZE=1`, Metal and `color-splash-fast`. Renderer
frames confirm title, world map and saved Blue Area gameplay.

Music assets load, play requests start and decoded PCM is nonzero. Music uses
Aux C-only sends (`+0x0C` / `+0x1C`), while the runtime only retains main L/R.
The game registers callback `0x026DB378` and full Aux C return gain. Auxiliary
callbacks are stored but never processed; return volume is stubbed. This drops
the sampled music before final output. Main-routed sound effects still mix.
This is separate from choppy audio/FPS; no audio pacing conclusion follows.

Added bounded `NWIIU_MUSIC_TRACE=1` diagnostics and updated TODO; **no playback
fix is implemented**. Next map the actual auxiliary callback buffer ABI/order
and implement bus accumulation, two callback arguments and returned mixing.
Do not force Aux C onto main or bypass the callback. Runtime/canonical diagnostic
builds, CafeRuntime test and whitespace check pass. Normal stop: PIDs 30729,
30932 and 31109 exit 0; no missing imports or logged guest faults. No game is
running. Original saves and usual app preserved; all evidence stays in
`/private/tmp/colorsplash-music*-20261202/`. No GitHub operation or commit.

## First prepared-command proof: correct, no measured FPS gain

Read [the prepared replay result](../investigations/2026-12-02-prepared-command-replay.md).
`NWIIU_PREPARED_DL=1` directly applies ten builtin shader/uniform/texture/buffer
command families using the same checked helpers as HLE. Payload writes,
descriptor lifetimes, draw/nested/other handler fallbacks remain intact.
Custom handlers and diagnostics use generic replay. Defaults remain off.

Twelve differential scenarios in three modes pass, plus the existing GX2 suite
off/on and CafeRuntime, Machine and PM4-resource checks. A separately linked
canonical test app renders the fountain correctly. Five matched windows are
19.985 / 19.990 / 19.985 / 19.990 / 19.980 FPS: **no demonstrated gain** despite
about 41% of replay command count using the typed path. Count is not CPU cost.

Do not expand typed coverage for its own sake. Next B1 scope is structural
draw-recipe preparation with explicit shader/descriptor/uniform dependencies,
retaining live resource validation where tracking is incomplete. That broader
recipe path is not implemented. True individual-register function lowering
remains available separately. The 30 FPS target is still unresolved.

Game PID 28572 stopped normally, exit 0; controllers baseline, zero missing
imports and no guest fault/arena exhaustion. Usual app hash unchanged. Source,
tests and docs are included in the handoff revision. No full shard rebuild was
needed for that experiment; its publication is recorded above.

## Optimized critical-path profile: next target selected

Read [the optimized CPU/GPU report](../investigations/2026-12-01-optimized-critical-path.md).
The same left fountain entrance holds about 20 FPS (clean median 19.965).
Apple's clean per-frame metrics show 16.66 ms mean GPU work and a 50.10 ms
presentation interval. A separate instrumented CPU sample assigns about 51%
of main-thread activity to graphics replay/preparation/presentation, 39% to
generated-code leaves and 6% to executor leaves. These are disjoint sample
shares; do not add nested CPU/GPU spans or claim recoverable frame milliseconds.

Next large proof is roadmap B1: typed recorded state/shader commands feeding
reusable draw preparation, with generic fallback and explicit dynamic resource
dependencies. Removing only context setup or a few copied bytes is insufficient.
True per-register function lowering remains the other large target. The first
runtime candidate is the prepared-command proof above. Full Metal shader capture remains
pending if returning to shader-family optimization; the system trace does not
provide per-pipeline shader costs.

The profiling game (PID 27107) stopped normally, exit 0, zero missing imports,
no guest fault/arena exhaustion. Metrics disabled, controller baseline; no live
game. No build or GitHub action occurred. Preserve the existing optional shader
implementation and all other staged/unstaged/untracked work.

## Retained shader build: first roadmap step verified

Read [the canonical-build route validation](../investigations/2026-12-01-retained-shader-validation.md).
A separate canonical-main/current-runtime build linked in 6.8 seconds, preserving
the usual app. With `NWIIU_SHADER_OPTIMIZE=1`, the save-block → fountain load,
movement, and user-assisted next-area transition passed. User noticed no new
visual/audio problems. Stationary observations were ~19.99 FPS at the entrance
and ~20.09 in the next area; these are not a new matched A/B gain. Other fountain
angles still fell to roughly 16–20. Fully animated title held near 30; map user
report was ~25–28.5 with a 29.5 peak. Exact-phase old-build controls are absent.

Held prewarm of 386 pipelines took 16.191 seconds despite a warm disk cache;
first frame 17.755 seconds. Keep the option off by default pending startup and
broader movie/introduction/long-play acceptance. The run logged 412 optimization
applications and no fallbacks/warnings, ended normally (exit 0), zero missing
HLE imports and no guest-memory fault. The later critical-path profile above
selects the next large implementation; broad shader acceptance is still pending.

## Latest larger-target result: optional fragment optimization

Read [the execution/fragment-work investigation](../investigations/2026-12-01-major-bottlenecks.md).
Reduced-rendering diagnostics isolate substantial cost in the 1280x720 scene
passes. Those diagnostic ~20 FPS results are not playable gains. Subsequent
full-rendering shader optimization measured **14.69 / 17.04 / 13.985 / 17.21 /
14.75 FPS** in a completed focused stationary baseline/candidate comparison,
about 16.6% higher candidate window medians. An earlier clean candidate window
reached 19.27, but that comparison later lost focus; do not promise 19 FPS.

`NWIIU_SHADER_OPTIMIZE=1` retains the candidate, off by default in every profile.
SPIRV-Tools is optional. Fragment optimization follows depth/alpha specialization;
vertex math and actual draw workload stay intact. The per-device option is
immutable for prewarm safety. Unit checks, a tooling-unavailable fallback check
and actual Metal byte-identical render checks pass. The later canonical build
above verifies the limited save/fountain/next-area route. Broader acceptance
remains pending. The original matched performance numbers in this section come
from the equivalent temporary switchable implementation.

Three further local-state/accounting CPU prototypes passed bounded correctness
checks but had mixed or worse kernel timings. None was promoted. Reprofile CPU
and submission work with optimized fragments before widening regions or tuning
more small copies. Stable 30 FPS remains unresolved.

The last temporary game run is closed normally (exit 0), controller baseline,
no guest-memory fault or missing HLE import. The working app/defaults, saves and
warm cache are preserved. No full generated-title rebuild or GitHub action.

## Route from the supplied save

User correction, 2026-12-01: from the save block, hold Down for **1.33 seconds**,
then hold Right for about **2 seconds**, until the loading zone triggers. Check
arrival visually; swap-count scripts repeatedly stopped short and needed extra
rightward input. Use this wall-clock keyboard route for the next launch.
Stop as soon as the loading zone/entrance view is reached. Do not send another
Right input after arrival. During the shader comparison I incorrectly added a
five-second Right input after the route was complete, moving to the fountain
centre. The user moved Mario back; that trial is discarded. The corrected view
must remain untouched during the replacement comparison.

## Broader function regions, latest checkpoint

Read [call-connected native regions](../investigations/2026-12-01-function-dispatch-regions.md).
A separate experimental sidecar now forms 327 call-connected regions from
2,232 blocks across 54 source shards, retaining original bodies, budget/patch
checks and hook stops. It handles known linked calls/continuations and preserves
whole loop components while packing straight-line paths. Host call depth is
bounded; unknown targets fall back. This version uses the original CPUContext
rather than copying it on each region entry. Production exports/defaults and
the working app are unchanged.

Corrected planner: 160,704 callback and 160,704 fast-memory original-code cases
pass; a 17-block nested-call/recursion fixture passes 8,160 interpreter comparisons.
An independent sparse-overlay check on real game CPU states also passes; the
report records its final counts and scope. Generated artifacts remain local
under `/private/tmp/colorsplash-functions/`. The generic sidecar is under
`tools/experiments/`; its source/facts reproduction and output protections pass.

In the user-confirmed stationary fountain view, baseline/function/baseline/
function/baseline windows all remain about **14.99 FPS**, with uninterrupted
focus and no input. The user reports no new visual/audio problems. The regions
cover **48.7–48.8% of counted native instructions**, but average only about 49
instructions per region entry. These are instruction deltas, not CPU-time
percentages. Wider coverage alone has not established a gameplay gain.

Next: measure actual hot region exits/call continuations and inspect state
promotion/accounting in the numerical regions, rather than widening all shards.
Keep exact fault state, budgets, hooks and callback visibility. No deferred
accounting or production generator rewrite is implemented. GX2 recording/pass
work remains the other substantial target. Stable 30 FPS is unresolved.
The later visually confirmed fountain combined check measured baseline / regions
plus GPU residency / baseline at 14.95 / 14.98 / 14.945 FPS. Real-state checks
passed 1,183 and 1,232 starting PCs in separate runs (counts overlap). All three
temporary runs are stopped, exited 0 and controllers are baseline. No guest fault
or new missing HLE import was observed. See the report for configuration limits.
No full rebuild, GitHub contact, commit or push occurred.

## Earlier GPU residency and loop-region checkpoint

Read [GPU residency and native loop regions](../investigations/2026-12-01-residency-and-loop-regions.md).
GPU residency is implemented behind the live experiment controller. CPU cache
lifetime tests, the stream planner test and an actual Metal render comparison
passed. After correcting an entry-count bound that caused thrashing, it reduced
fountain uploads ~29.7 -> ~5.3 MB/frame and draw wall time roughly 2–3 ms, but
FPS remained ~15. The user reported no new visual problems. It stays off by
default; movement/transition/pressure acceptance is outstanding.

A separate graph-based execution experiment selects 54 bounded loop regions
across twelve hot shards. It passed 73,728 fast-memory starting-state cases and
198,144 callback/fallback compatibility cases. Kernel-time results are promising
but fixtures differ between designs; no gameplay FPS gain is established.
Generated code, objects, the temporary controller extension and runner are under
`/private/tmp/colorsplash-resident/`, not the production export or working app.
The user completed the limited twelve-shard comparison in the same fountain
view: baseline 14.98, regions 14.98, combined 14.98 FPS. No new visual/audio
problem was reported. Short CPU profiles confirm experimental dispatch is used
while prominent paths remain in original dispatchers. A matched-input kernel
matrix shows input-dependent benefits; do not generalise the earlier ~37% result.
The game is closed (exit 0, zero missing HLE imports, no guest fault), all
controllers are baseline, and the working app remains unchanged. The next CPU
target is broader function/straight-line coverage and real-state validation.
No full shard rebuild, commit, remote check or push occurred.

## Account/profile switch checkpoint

Read the [complete continuation handoff](2026-12-01-business-profile.md) before
resuming. The user prioritises larger execution/dispatch and GX2 submission
improvements. The two supplied Wii projects were researched and pinned source
links recorded. Two limited direct-dispatch prototypes are now implemented outside the production export. Both passed 198,144 differential cases; the inline variant showed only ~4% lower time in one isolated kernel, not a demonstrated gameplay FPS gain. See the [prototype report](../investigations/2026-12-01-direct-dispatch-prototype.md).
That earlier checkpoint had all game processes stopped. See the latest section
above for the temporary run; changes remain uncommitted. No game-repository sync
or push is authorised.

## Safety integration, 2026-12-01

See [the safety integration handoff](2026-12-01-safety.md) for the pinned revision,
changes, test configuration and remaining checks. Work is isolated on
`codex/color-splash-safety-2026-12-01` in the sibling safety worktree; all changes
are uncommitted and the original checkout is preserved.

The pinned friend revision is integrated. Bound replay descriptors, LZ11 job
ownership, custom instancing divisors and diagnostic sampler shutdown have
focused fixes. Seventeen targeted tests and a sampler ThreadSanitizer check
passed; the native runner was regenerated and built.

The user confirmed the supplied save loads, the fountain area loads, and the
transition into the area right of the fountain completes without a crash.
The transition exercised arena pressure (34,340 blocks reclaimed). Fountain
performance remains about 15 FPS focused / 13 FPS tabbed out by user report;
these are separate conditions and no improvement is claimed. Fresh-start and
manual fountain-sequence completion still needs explicit confirmation. The user has
now checked the first input and opening movie (good), introductions (18–20 FPS),
dialogue (20–24 FPS) and reached the fountain introduction/dialogue (15 FPS).
Static-like audio persists after arrival; its cause is unverified. Hammer-route
views reach 26–30 FPS, and focused/unfocused FPS was reported unchanged.
The previously centre-projecting particle artifact is gone by user confirmation.
See the dated safety handoff for the full route observations. The next-area stationary
window measured a median 19.3 FPS and the run closed normally (exit 0).

The earlier manual configuration forced three host threads and asynchronous
rendering; this safety run follows the pinned cooperative synchronous launcher
defaults and has extra timing diagnostics. The recalled ~25 FPS and current
~15 FPS are not yet a matched regression comparison. All reviewed commits are
included; do not promise an automatic improvement from unfinished integration.

Matched same-save, same-view control: unchanged pinned upstream and safety both
have median **20.0 FPS** in four uninterrupted-focus reports each. A pair of
presented captures confirms the save-block view; no median regression is
established there. The later profile points to combined guest work and
GX2 draw/copy costs, including whole-texture signature copies. The opt-in
signature path was also measured at median 20.0 FPS, with no demonstrated FPS
gain. No performance default has changed.
Graceful shutdown after an unfinished decode was observed during loading
also completed with exit 0. See the dated safety report for limitations.

The fountain itself has now been profiled in a visually confirmed stationary
view (~15 FPS). A synchronous opt-in route to the existing immutable vertex
upload cache saved ~2.2 MB/frame and measured ~0.3 ms less draw handling, but
five focused baseline/profile/reuse/profile/baseline windows all remained
~15 FPS. It stays off by default. Both the local controller and all test
processes are stopped/restored to baseline. Next: identify specific hot guest
functions and draw/submission costs, rather than treating an entire dispatcher
shard as a single hot function. See the dated safety report for the measurements.

See the [fountain loop/cost investigation](../investigations/2026-12-01-fountain-loops-and-draw-costs.md).
Twelve separately compiled debug shards have byte-identical machine code to the
profiled objects. Several prominent sampled sites map to the generated budget/PC
switch loop, not named game functions. A real nested numerical loop is sampled
at `0x025BD28C`; its purpose is unconfirmed. Measured draw time splits into
1.09 ms uniform construction, 7.66 ms backend recording/submission and 7.74 ms
other draw work (16.49 ms parent total). Scan/upscale is ~3.17 ms separately;
MetalFX is nested inside it. No extra boot, full rebuild or optimisation was
performed for this offline mapping.

## Earlier measurements, through 2026-11-30

## Current state

> Day 2026-11-30 (box b2): see [2026-11-30-day.md](2026-11-30-day.md).
> Late 2026-11-30: there is a native LZ11 loop hook (`NWIIU_HLE_LZ11=1|verify`). Verify passed with 0 mismatches over 173 MB. The A/B is NEUTRAL, so it is not promoted.
> The hook is not the cause of the swap-1000 spike.
> Finding: any registered HLE patch costs about 18 % of guest time in the dispatchers' `is_patched` lookup (this also hits WWHD's Yaz0). The fix belongs in the generator; see the day doc.
> Evening (hookcov, `74938e3`): the generator emits the patch test only at blocks that start at a profile hook, and the runtime refuses a hook the module does not cover (regenerate the export after any `[hle_hooks]` change). Mainline vs new is neutral or slightly better; LZ11 on is now a win (boot -7 ms c1, +0.13 ms/flip, scene 2 about 1 s earlier) and is **in `color-splash-fast`**. WWHD old vs new codegen is neutral at the 30 fps pace.
> Swap-1000 spike solved (fifth agent): it was not a busy poll. A census shows the 0x02119EC8 loop is an idle 100 µs sleep poll. The 42 ms core-2 slice is the first VideoToolbox session, created inside the movie's first H264DECExecute (34 ms).
> `NWIIU_H264_PREWARM=1` creates one session at boot. Cluster 250/256 to 198/199 ms, gt50 11 to 10, boot and headroom neutral, frames identical outside the movie phase. It is **in `color-splash-fast`**.
> New diagnostics: `NWIIU_IMPORT_CENSUS`, `NWIIU_PC_SAMPLE`.
> Late (sixth agent): the scene-load spikes are broken down; see the day doc.
> `NWIIU_TEX_COMP_FAST=1` is **in `color-splash-fast`**: texdec at the loads 26-37 to 10-12 ms, and the swap ~587 and ~2713 frames 79-86 to 56-70 ms.
> `NWIIU_MEMCPY_FAST` (in-place guest memcpy) was neutral and stays opt-in.
> The swap-1001-1003 remainder is game work: a codec-like routine on worker 4D899848, plus scattered main-thread code. New diagnostic: `NWIIU_PC_SAMPLE_TOP`.
> Scene-load spikes are cut about 20-30 ms by the shader content memo and fast texture decode.
> Prepared draws reuse 98-99 % of the draw geometry, with verify at 0 mismatches.
> All three are in `color-splash-fast`. Flat-span is NEUTRAL and parked.
> S block: the suspect draw is i=523 (rainbow ramp shader); narrow-BCn decode and mip causes are ruled out.
> Later: a Latte SIN/COS bug (turns, not radians) is fixed behind `NWIIU_LATTE_TRIG_TURNS=1` (in both profiles, `66680d1`); it changes only the rainbow block. The S is still missing (parked); Cemu issues the same draws.

> Overnight 2026-11-30: see [2026-11-30-overnight.md](2026-11-30-overnight.md).
> The crash past the fountain is fixed (arena pressure, `e64731c`), and the route now reaches the next area at 30 fps.
> Cutscenes hold 30 fps; the only spikes are at scene loads. The canal beam streaks are fixed (`f2779a7`).
> Toad grain is the lit paper-normal relief: decode verified, and it needs a hardware reference to judge.
> pad6 reaches an arch passage and the dock.

The native build has reached the fountain area. In the latest stationary
baseline window there, it ran at about 15.3 presented frames per second. The
user reports lighter parts of the earlier area can reach 28–30 FPS. These are
different scenes and are not a matched before/after comparison. Stable 30 FPS
in the fountain remains unverified.

## Earlier opening-scene symptoms

The user reported about 22–25 FPS while idle in the starting dialogue view,
with lows near 22. Mario and Peach's character introductions drop further: user
observations and screenshots showed about 17–18 FPS; a later log sample recorded
roughly 12–15 FPS in parts of the introduction sequence. The first Mario intro
window had no shader-compilation events, so compilation alone does not explain
that dip. These results are from different samples, not a controlled comparison
with the fountain baseline.

One Plaza capture shows a black, misshapen silhouette-like artifact beside
Mario. It is not yet clear whether this is a character render, shadow, or
alpha/depth artifact. An earlier status note documents a Metal alpha-depth
workaround, but it has not been established that it fixes this exact artifact
in the current run. Small audio glitches were reported on the first A press and
during the introductions; audio tracing did not establish their cause.

The 120-swap baseline collection counted about 38.04 MB of staged GPU data per
frame, including about 6.02 MB of repeated immutable vertex data (roughly 15.8%
of all uploads). Baseline mode saved zero bytes by design. This measures an
optimization opportunity, not a performance gain.

A Metal trace showed substantial GPU activity. For regular traced frames, the
median active interval union was about 52.67 ms; Fragment, Vertex and Compute
channel medians were 41.02, 28.86 and 11.86 ms. The channels overlap and must
not be added. These traced intervals include possible scheduling and stalls and
are not a normal-play FPS measurement. The heavier passes have not yet been
mapped to specific game shaders or assets.

## Built but not validated in gameplay

An opt-in GPU staging cache can reuse a staged vertex vector when the same
immutable decoded vector appears again in a GPU batch. It keeps shared ownership
until the batch finishes and copies mutable, different or overflow inputs as
usual. Guest memory validation and draw execution remain unchanged. The option
is off in baseline mode and has not had a live gameplay A/B test.

The native target built and five focused runtime tests passed before this
documentation update. The cache must remain opt-in until a same-scene comparison
shows real saved bytes and a repeatable gameplay benefit without rendering
differences.

The opt-in display-list index scratch path helped the previously failing area
transition once. That single passage does not establish long-session stability
or fully resolve arena/descriptor fragmentation.

## Next steps

1. Compare baseline / stage-reuse / baseline at the same stationary fountain
   scene, with a warm shader cache, matched settings and no input or focus loss.
2. If the candidate saves uploads, check image correctness, movement and area
   transitions before considering broader use. If results are inconclusive, leave
   it disabled.
3. Identify the shader IDs and attachment dependencies behind the heavy fragment
   passes before changing render targets, depth behavior or shaders.
4. Continue transition-stability checks after the performance comparison. Movie
   audio/video glitches and remaining visual artifacts are separate open issues.

Older checkpoints and the fragmentation report are preserved in
[the archive](../archive/README.md) and
[the investigations folder](../investigations/2026-11-30-fragmentation.md).
Raw traces, game files and temporary run logs are local test artifacts and are
not stored in this repository.

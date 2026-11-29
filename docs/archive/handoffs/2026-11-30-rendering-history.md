> Archived investigation history captured on 2026-11-30. It includes superseded process and pre-publication notes; read [the current handoff](../../handoffs/current.md) for present status.

# Rendering investigation handoff

## Stopped for model handoff — 2026-11-30

Read **docs/handoffs/current.md first** for the concise current state and commit review
plan. User requested documentation and a stop: no more boots, experiments,
commits or GitHub operations in this wrap-up. Older checkpoints below are history.

The final 120-swap baseline upload measurement is complete with no focus loss.
Excluding the partial first window: median 38.04 MB staged/frame, 31.51 MB
immutable vertex requests/frame, 6.02 MB repeated immutable vertices/frame
(15.8% of all staging). Baseline saved ZERO bytes; this is an opportunity, not
an FPS gain. GPU stage reuse remains opt-in and has NOT had a gameplay A/B test.
Measured pass metadata includes five color targets near heavy GPU work; exact
shader/pass mapping and causation remain unproven.

PID 64929 remains the normal game build at the fountain, keyboard/muted,
controller mode baseline. No comparison wrapper remains running. The native
build and five focused tests passed before this documentation-only wrap-up.
The short handoff records evidence, limitations, future measurements and the
remote destination warning (origin is the friend's repo, upstream is Kavsta's).

## GPU critical path traced and stage reuse candidate prepared

User authorized measuring the critical path, inspecting expensive passes and
testing one supported FPS change. Used Apple's installed xctrace Metal System
Trace on the existing fountain PID 63589 without rebuilding first. Nominal
recording was five seconds; exported GPU intervals span ~5.78 s including trace
boundary/drain events. Trace-time FPS is not acceptance data. Export was first
attempted before trace saving finished and failed; after saving completed a fresh
export succeeded. The final trace and XML are valid.

Filtered GPU intervals to the game PID, excluded other processes, and merged
intervals rather than adding overlapping channels/nesting. Overall game GPU
active union was 4,127 ms across 5,777 ms of observed GPU span. Of 81 frame IDs,
77 have the regular 15 command-buffer submissions; their median active union is
52.67 ms/frame, Fragment 41.02 ms, Vertex 28.86 ms, Compute 11.86 ms. These channel
values overlap and MUST NOT be added. Median first-to-last GPU interval span is
72.59 ms. These are GPU-active intervals under tracing, including possible GPU
stalls/scheduling, not pure shader cycle counts or proof that CPU costs vanish.
This is new evidence that substantial GPU work is on the critical path.

Top depth-zero labels by aggregate interval duration include fragment Command
Buffer 6 / Render Command 2 (~1224 ms), fragment buffer 7 / Render Command 1
(~688 ms), and compute buffer 7 / Blit Command 0 (~590 ms). IDs/labels identify
submission positions, not yet individual game assets or shader root causes.
CPU encoding time is far smaller than those GPU intervals. No drawable-wait
interval rows were exported. Preserve the primary trace and the XML reference
resolution helpers before drawing finer conclusions.

Local evidence: /private/tmp/colorsplash-fountain-metal.trace,
/private/tmp/colorsplash-fountain-metal-toc.xml,
/private/tmp/colorsplash-metal-{decoded,frame-summary,summary}.json,
/private/tmp/colorsplash-analyze-metal.py and related exported XML. The user
scene was confirmed and focus was checked before tracing. No new runtime hot
native/import dispatch probe was added. All earlier guest-cost hooks stay removed.

The GPU stream source stages every VertexStream again even when the renderer
returns the same shared immutable decoded vector. Added opt-in GPU stage reuse,
independent of the failed guest snapshot vertex-reuse experiment. VertexStageCache
in gpu_submit.h retains up to 256 immutable owners per batch and reuses their
already-staged aligned offsets. Different owners do not alias, overflow/owned
streams keep copying, and cache identities clear at actual batch/arena reset.
Source content validation and decoded-stream cache behavior are unchanged; all
draws, uniforms and indices still execute. This preserves staged bytes across
later decoder-cache evictions, offset reuse and vector growth. The cache holds
owners only for the pending batch and never treats a mutable guest address as
an immutable data identity.

Live controller modes `stage-reuse` and `stage-profile` are available. The latter
combines candidate reuse with the existing bounded 120-swap profiling window;
`profile` measures baseline duplication opportunities without skipping copies.
Per-command flags carry mode selection to the render thread. GPU-STAGE reports
30-frame aggregate batches/draws/passes/upload bytes and immutable vertex
requested/repeated/saved bytes. GPU-BATCH/PASS metadata and Metal debug groups
are limited to 256 traced batches per profiling activation. Timing/logging phases
are excluded from FPS comparisons. Baseline has neither reuse nor trace clocks.

Native build plus five focused GPU submit/stream/snapshot/lookup/draw-prep checks
pass. New regression covers baseline opportunity-only counting, exact owner reuse,
different-owner separation, queued-byte survival during staging growth, owner
lifetime through flush, reset offsets and bounded-cache overflow. Whitespace
check passes. No GPU savings or FPS gain is measured yet; the candidate remains
opt-in. This did not require a full generated-code rebuild.

Stopped the unhelpful dispatcher candidate and launched normal generated code
with these controls as PID 64929, capture mode baseline, keyboard/muted audio.
Only executable path returned to the normal project runner; launch settings and
persistent cache were preserved. Current metadata/log:
/private/tmp/colorsplash-current-manual.json and
/private/tmp/colorsplash-stage-control-manual.log. User was asked to return to
the focused stationary fountain. After confirmation, use
/private/tmp/colorsplash-stage-opportunity-collect.py to measure duplication,
then /private/tmp/colorsplash-stage-reuse-compare.py for focused baseline /
stage-reuse / baseline windows. Each restores baseline. The A/B helper excludes
focus/input interruptions; inspect shader activity/draw traffic separately.
No GitHub checks, commits or pushes occurred. Preserve all earlier dirty files.


## Adjacent dispatcher gameplay result and progress checkpoint

User reports first-scene FPS feels normal again and confirmed the separate
candidate at the same fountain scene. The measured window has 20 reports,
median 14.935 flips/sec (10.92–15.44), versus normal-build baseline 15.265
(14.49–16.18). There was no recorded focus loss, button input, shader activity
or guest fault, guest time was 1.000x, and traffic stayed ~1,452 draws/swap /
583 list calls/swap. Early candidate samples dip; a single cross-process pair
cannot assign that dip to grouping. No gameplay gain is demonstrated. Do not
promote the temporary grouping into the generator or replace the normal build.
The isolated ~23% queue-loop improvement remains an operation result only.

Evidence: /private/tmp/colorsplash-dispatch-candidate-window.json and
/private/tmp/colorsplash-dispatch-normal-baseline.json. The candidate PID 63589
remains open at the fountain with keyboard/muted audio; capture mode baseline.
It is /private/tmp/colorsplash-queue-merged-native, NOT the ordinary on-disk
project binary, which remains unchanged after removing the guest profiler.
No wrapper, clocks or profile collection remains active. No source/build change
or restart was made during this gameplay window.

Overall status: coherent boot/title and early rendered gameplay are established;
manual movement/interactions work, lighter first-area scenes can reach 28–30 FPS,
and the previously failing transition into the fountain was passed with opt-in
index scratch. Longer stability/descriptor fragmentation are not proven fixed.
The fountain remains ~15 FPS and stable 30 is unresolved. Observed runs report
zero missing HLE imports, which does not establish correct semantics or coverage
for every import/path. Movie/audio issues and silhouette/blue-strip/coin rendering
artifacts remain open. Do not invent an overall completion percentage from FPS.
First-scene recovery is a user observation, not proof of a specific cause.
No GitHub access, commits or pushes occurred; preserve all other uncommitted work.


## Fresh dispatch baseline recorded and separate candidate launched

User confirmed the NORMAL build focused and stationary at the fountain. A valid
20-second window has 20 pace reports, median 15.265 flips/sec (14.49–16.18),
guest time 1.000x, no focus loss or button presses, ~1,451.9 draws/swap and
583 list calls/swap. Snapshot reports were 1115.5–1177.9 MB/sec, render busy
497–504 ms/sec. No profiling clocks or copy experiments were enabled.
Baseline result: /private/tmp/colorsplash-dispatch-normal-baseline.json;
metadata: /private/tmp/colorsplash-dispatch-baseline-manual.json. User scene
confirmation supports comparison; swap numbers alone do not establish scene.

Stopped baseline PID 62988 with SIGTERM and launched the SEPARATE candidate
/private/tmp/colorsplash-queue-merged-native as PID 63589. Only executable path
and output log differ; environment, arguments, dump/save root, pacing, small
snapshots, index scratch, cached shader setup and muted keyboard input match.
Capture controller remains baseline. Normal project binary was not replaced.
Current metadata is /private/tmp/colorsplash-current-manual.json and log is
/private/tmp/colorsplash-dispatch-candidate-manual.log.

User has been asked to navigate the candidate back to the same fountain camera.
No candidate FPS window has been measured yet. Once the user confirms focus and
stationary scene, run /private/tmp/colorsplash-dispatch-window.py: 10-second
settle + 20-second window, recording focus/input, shader activity, fault and draw
traffic. Output /private/tmp/colorsplash-dispatch-candidate-window.json; reject
interrupted or compiling windows. Do not attribute isolated loop savings to FPS
before this test. No commits, pushes or GitHub access.


## Guest trace collected and diagnostics removed

User reported early-area FPS around 20–22 in the temporary diagnostic build.
The stationary focused fountain trace completed 120 swaps (~8.07 seconds), no
focus loss. Worker totals were 115,321,765 native dispatch entries, 27,542,959
import entries and 22,287,322 yields. Named row GX2DirectCallDisplayList at
C0004E98 / LR 02384C9C on guest thread 01000000 covered all 120 frame calls:
1,928.021 ms handler wall time, 0.023 ms entry wait, max 25.793 ms. This is
~16.07 ms handler wall time per frame, including replay/capture and preemption;
it is not exact gate-held time or a complete frame budget.

Yield rows identify LR 025E2104 on worker threads. The 128-key limits filled;
substantial samples entered mixed overflow rows. Native/yield sampling is also
deterministic by entry count, so hot repeated loops can alias with the sample
stride. Do not extrapolate sampled waits into exact total waiting or claim a
complete ranking of all handlers. Raw/summary/results remain outside Git:
/private/tmp/colorsplash-guest-cost-{manual.log,results.json,summary.json}.

Removed the TEMPORARY dispatch_profile.h, every executor hot-path hook and the
live guest-profile mode, preserving all older diagnostics/optimizations.
`executor.cpp` is back to its prior tracked contents. Native rebuilt and all five
executor/machine/host-sleep/contention checks pass; binary symbol inspection finds
no dispatch_profile symbols. The slower synthetic disabled-path result was a
reason to remove it, not to keep an unmeasured performance change. No direct
matched early-area retest establishes how much it affected the user's report.
Diagnostic source copies remain in /private/tmp/colorsplash-guest-cost-saved-*.

Normal binary was reopened as PID 62988, baseline mode, keyboard/muted audio,
no sparse frame dumps. Metadata/log: /private/tmp/colorsplash-current-manual.json
and /private/tmp/colorsplash-normal-after-guest-cost.log. No FPS gain is claimed
from removing the temporary probe; the old experiments remain disabled.

## Adjacent queue-dispatch grouping prototype

A source detail corrects the earlier broad queue-lock description: 025E1F04
checks for an empty queue before OSFastMutex_Lock, so empty polling does NOT
lock/unlock that fast mutex. OSYieldThread still enters the global HLE gate.
The queue helper and its caller fall across generated sections 2448/2449. This
forces extra returns to Executor even when the same tiny loop immediately calls
back into the neighboring section.

Outside the checkout, combined the two dispatch switches without changing any
lifted instruction bodies, patch checks or instruction-endpoint guards. The
actual empty-loop fixture measured six alternating pairs at 5,000,000 guest
instructions with fast guest memory: original median 9.3305 ms vs merged 7.2223
ms (~22.6% less operation time). Executor dispatch entries fell 555,557 to 185,187;
yields stayed 185,186. This is dispatch work, NOT instruction coverage or FPS.
A one-job fixture additionally exercises mutex entry and queue removal, then
returns to empty polling. Both variants matched register/PC/CR/LR/CTR/XER and
stack/queue memory hashes, import counts, retired instructions and quantum
outcomes in 32 cases: empty/one-job states at 16 instruction budgets (1 through
5 million). These are queue-loop boundaries, not whole-game equivalence or all
code paths in the merged sections.

No generated checkout files or generator implementation was changed. Built a
standalone candidate by substituting only the combined object for the two
original generated objects in copied linker response files, retaining wrappers
for both dispatcher symbols used by the generated registry. Normal project
binary remains separate. Candidate: /private/tmp/colorsplash-queue-merged-native.
Helpers/results: /private/tmp/colorsplash-build-queue-dispatch-bench.py,
/private/tmp/colorsplash-queue-{results,boundary-results}.json and related local
sources. Do not commit generated game code, these objects, response files or
binaries. No game has run this candidate yet and no FPS benefit is established.

User has been asked to park the currently running NORMAL binary at the same
focused stationary fountain for a fresh baseline. Then a single candidate
restart/manual navigation can test the grouping against that baseline. Avoid a
full regeneration/rebuild until the targeted game experiment supports it. If
useful, implement a general generator grouping strategy with proper correctness
coverage; the generated-source experiment is not the final implementation.
No GitHub access, commits or pushes occurred.


## Guest polling and HLE lock investigation awaiting collection

Source audit links the two leads. The focused fountain CPU sample contains
`dispatch_recompiled_blocks_2448/2449` and `recomp_025E1F04`. Generated source
shows 025E1F04 drains a linked work queue under OSFastMutex_Lock/Unlock; the
025E2100 loop calls import C00047E0, confirmed as coreinit::OSYieldThread by
existing HLE-TIME logs. The loop checks object flag +0x77 and retries work.
This establishes the identity of a polling path, not that all its calls are idle
or which producer/consumer is delaying the frame.

OSYieldThread enters the shared HLE gate like every other import. Its current
no-switch fast path still calls yield_would_switch, which scans thread readiness,
affinity and priority plus pending callbacks. It correctly keeps the caller
running if no eligible peer can take its core. Scheduler selection additionally
handles pinning; do not bypass waits, change priority/fairness, or assume the
scan's cost is the cause of lock waiting. Generated native code executes outside
the gate; GX2 replay/capture is inside it. Other cores' frequent yield imports
can therefore wait behind long graphics handlers, while polling also consumes
host CPU and lock traffic.

A separate, un-applied lookup-cache prototype under /private/tmp avoids repeated
positive import/handler tree lookups within one executor slice. Six alternating
synthetic pairs (2 million cycling mutex/yield imports, 800 other imports, trivial
counting gate) measured medians 34.5175 ms original vs 24.419 ms cached, roughly
5 ns per call pair saved. It preserves 2,000,000 handler/gate entry/exit calls and
2,000,001 retired instructions/quantum result. This omits real contention and
handlers; no gameplay benefit is established. The prototype was NOT copied into
the repository or running build. Sources/binaries/results:
/private/tmp/colorsplash-executor-import-*.

Added TEMPORARY live `guest-profile` diagnostic in dispatch_profile.h/executor.cpp
and the capture controller. It runs for 120 swaps, sampling one in 1,024 native
thunk entries and one in 1,024 yield imports, while timing other import calls.
Per-worker totals count all native/import/yield entries during activation. Rows
identify guest thread, entry/import PC and caller LR, sample count, sampled wait
before HLE gate acquisition, sampled handler/native wall duration, and sampled
native retired instructions. Handler wall time may include internal gate releases
and host preemption; it is NOT exact lock ownership time. Unequal sample rates
must not be combined as a plain wall-time sum, and native sample timings are not
per-function coverage or a complete frame budget. Rows are bounded to 128 keys
plus overflow per worker. Results flush at the next slice after deactivation.

Validation: native build and five executor/machine/host-sleep/contention checks
pass. An enabled synthetic check preserves every handler call, gate entry/exit,
instruction count and quantum result; 666,667 yield calls yield 652 samples.
Disabled profiling avoids per-block TLS access, but the minimal dispatch benchmark
still measures 36.148 vs 31.243 ms original for two million pairs. Treat this as a
TEMPORARY diagnostic build, not a performance candidate; remove its hot-path hooks
after collection. Diagnostic FPS is not acceptance data. No scheduler behavior
was changed. Whitespace check passes.

Old PID 61310 exited while investigating. Its generic instruction_budget stop
records 255,192,366,422 instructions, below configured 10^15; no guest fault or
arena exhaustion is logged, and the actual exit trigger is unverified.
New diagnostic PID 62545 is open with the same muted keyboard settings in baseline
mode. Sparse frame dumps were disabled to avoid measurement interference.
User was asked to return to the fountain. Collector is prepared but NOT started:
/private/tmp/colorsplash-guest-cost-collect.py. It checks focus, selects guest-profile,
waits for worker summaries with a 30-second timeout, and restores baseline.
Current metadata/log: /private/tmp/colorsplash-current-manual.json and
/private/tmp/colorsplash-guest-cost-manual.log. No GitHub access, commits or pushes.


## Uniform reservation gameplay comparison completed

User confirmed the same focused stationary fountain camera. The live comparison
completed baseline / uniform-reserve / baseline with 20 / 20 / 19 one-second
samples: medians 14.98 / 14.99 / 15.06 flips/sec; ranges 13.51–15.49 /
14.36–15.28 / 14.73–15.98. All three windows had no focus loss or button presses,
and guest time remained 1.000x. This establishes no meaningful FPS gain from the
packing candidate. Keep it opt-in/disabled; baseline was restored in finally.
Synthetic allocation/packing savings do not establish end-to-end throughput.

Results/helper/log: `/private/tmp/colorsplash-uniform-live-results.json`,
`/private/tmp/colorsplash-uniform-live-compare.py`, and
`/private/tmp/colorsplash-uniform-live-manual.log`. Current PID 61310 remains
running with keyboard controls and dummy/muted audio in baseline mode. No restart,
code change or rebuild occurred during the comparison. No new logged guest,
arena or incomplete-index-capture fault was found. No comparison wrapper remains.
User no longer needs to hold focus for this completed measurement.

Next investigation should attribute guest native execution and shared HLE waits
in the confirmed fountain profile. Cheaper shader/vertex copying and uniform
packing have not improved sustained throughput. The sampled Executor return from
native code includes native execution; do not classify it as dispatcher overhead.
Generated shards 2448/2449 and routine 025E1F04 appear in the sample; source shows
calls/polling around 025E2100, but the import identity and its timing role have not
been established. Do not bypass guest waits, alter priorities or apply the earlier
rejected parking/yield experiments without new causal evidence. Direct GPU time
also remains unmeasured. Preserve all local work; no remote operations or commits.


## Fountain timings and uniform reservation candidate

The user-confirmed stationary focused fountain profile completed all 120 swaps
with no focus loss; collector restored baseline. Four RENDER-COST aggregates
and four CAPTURE-TIME reports are in
`/private/tmp/colorsplash-render-cost-results.json`. Per 30-swap render aggregate,
gpu_draw total is 809.5–849.6 ms (~27–28 ms/frame), nested uniform construction
88.6–95.7 ms (~3 ms/frame), nested host GPU recording/submission 314.0–333.5 ms
(~10–11 ms/frame), and scan handling 93.0–96.1 ms (~3.1–3.2 ms/frame).
Do not add nested uniform/submit time again. Capture windows attribute roughly
5–7 ms/frame to finalization, ~4.5–5 ms/frame to collection (texture/signature
nested within that), and under 1 ms/frame to preparation. Guest and render
threads overlap; these are not an additive end-to-end frame budget or GPU time.
The first window starts within a frame and has fewer draws. One swap aggregate
contains 105 ms versus ~1.7 ms in the others; a sparse frame dump occurred at
swap 8000 in that aggregate, so do not call that normal presentation overhead.

Uniform construction first allocates/copies all register words, then grows for
block refs/fetch tables and later alpha-test words. Added opt-in live controller
mode `uniform-reserve` which reserves the complete known table capacity plus one
vec4 before copying. Logical word order, zero padding, endian conversion, block
reads, out-of-range behavior and upload size remain identical. Selection travels
with each AsyncCommand to the render thread; baseline preserves the previous
allocation behavior. No uniforms are cached or skipped.

A harness extracted the actual old and new method bodies and compared output
words before timing. Six alternating pairs per layout (20,000 packs each),
0/4/64 refs, 0/1 fetch blocks: final candidate medians 1.236–22.901 ms versus
2.358–34.690 ms before, ~33–65% lower for these synthetic packing operations.
Checksums match. Real GuestMemory/RenderMemory reads are represented by a simple
reader in this benchmark; the running game adds host contention. These timings
are not gameplay FPS claims. Sources/results remain outside Git:
`/private/tmp/colorsplash-uniform-live-bench.{cpp,log}`.

Native build, four focused snapshot/lookup/uniform-reader/draw-preparation tests
and whitespace check pass. A restart was needed for the candidate: PID 61310 is
open in baseline mode, keyboard and muted, with current metadata in
`/private/tmp/colorsplash-current-manual.json` and log
`/private/tmp/colorsplash-uniform-live-manual.log`. User has been asked to return
to the fountain. The prepared comparison is
`/private/tmp/colorsplash-uniform-live-compare.py` (not started): baseline /
uniform-reserve / baseline, with focus/input checks and automatic baseline
restoration. Gameplay gain remains unmeasured. Preserve all existing changes;
no GitHub access, commits or pushes.


## Live render timing diagnostic prepared

Following the no-gain vertex comparison, added `profile` to the live controller.
It selects 120 guest swaps of existing capture-stage clocks and render-thread
clocks carried by immutable AsyncCommand timing flags. RENDER-COST reports every
30 swaps: gpu_draw total, nested gpu_uniforms and nested host GPU draw recording/
submission, plus clear/depth/scan/swap event durations. These are wall times,
not direct GPU execution. Do not add nested clocks. After the bound, clocks stop;
return the file to baseline explicitly after collection. No rendering or scheduler
policy change was made. Native build, three focused tests and diff check pass.

A restart was required. PID 60719 now uses the same muted keyboard settings in
baseline mode. User has been asked to return to the fountain; collection has not
started. Current metadata: /private/tmp/colorsplash-current-manual.json.
Log: /private/tmp/colorsplash-render-cost-manual.log. Prepared collector:
/private/tmp/colorsplash-render-cost-collect.py. It requires focus, waits for four
RENDER-COST reports (30-second timeout), records focus loss, and restores baseline.

Source/disassembly review of the fresh CPU sample identified Executor::run_slice
+3552 as the return from the generated native thunk, not pure dispatcher overhead.
+4100 follows entering the HLE gate. Native-thunk time and shared-HLE contention
remain leads; do not count all Executor observations as avoidable dispatch cost.
All prior uncommitted changes remain; no GitHub access, commit or push.


## Fountain vertex reuse comparison completed

User returned to the same stationary fountain camera after the restart and
confirmed focus. Baseline / vertex-reuse / baseline comparison completed with
20 / 20 / 19 one-second pace reports. Medians were 15.23 / 14.94 / 15.32
flips/sec; ranges 14.76–16.03 / 11.90–15.02 / 14.90–15.94. No focus losses or
button presses occurred in the measured windows. Guest time stayed 1.000x;
draw traffic remained approximately 1,451 draws/swap. This shows no FPS gain.

Median **local** snapshot traffic was 1163.6 / 559.5 / 1165.55 MB/sec. Shared
cache creation is excluded from that counter: the entire vertex-mode interval
(including ten-second warmup, not just the twenty-second measurement) logged
3,380,559 hits, 451,101 misses, 10,827,552,512 comparison-range bytes,
6,865,430,272 newly cached bytes and zero fallbacks. Do not describe the roughly
halved local traffic as halved total copying or memory bandwidth. Every reuse
still validates contents. Keep the experiment disabled; baseline was restored
and no wrapper remains running. Results/helper/log stay outside Git under
`/private/tmp/colorsplash-vertex-reuse-*`. No native source edits or rebuild
occurred during this comparison.

A fresh three-second baseline CPU sample is saved in
`/private/tmp/colorsplash-vertex-baseline-fountain-cpu.txt`. Sampling has visible
overhead; those FPS readings are excluded. It has 1,250 observations per main
thread/guest worker. Main async-service branches include 698 execution and 478
condition waits. The busiest worker has 1,167 run observations, including 506 in
one Executor dispatch branch; other workers show substantial HLE waits and timed
waits. These are inclusive samples, not additive frame budgets. Of 301 all-thread
memmove self samples, copies occur in GPU stream staging/flush, uniform packing,
replay handlers and snapshots; capture is only one source. Investigate those
costs and guest/HLE dispatch with per-frame attribution before broadening caching.
No direct GPU timestamps were collected and no single bottleneck is proven.

User separately observed about 28–30 FPS walking from hammer acquisition toward
the stairs, and about 26.5 FPS ascending the stairs. These are useful scene-specific
observations, not a matched A/B result. Fountain throughput remains about 15 FPS.
Current game PID 60047 remains open, keyboard/muted, in baseline mode. No logged
arena or guest fault was found during this test; long-run stability is still open.


## Vertex reuse candidate awaiting scene comparison

Added live `vertex-reuse` mode to the capture experiment controller. It uses a
separate guest-thread exact-content cache for full bound vertex buffers; no
vertex ranges are dropped. Cache ownership is bounded to 512 entries / 64 MiB,
with 4 MiB maximum block-aligned range; unsupported or partially mapped input
uses ordinary capture. Queued commands own immutable captures across rewrites,
mode changes and eviction. Shader capture keeps independent storage and mode.
The older used-range capture path is independent and was not enabled here.

The shared shader helper is now `SharedBufferCaptures` with configurable limits
and a `SharedShaderCaptures` alias retaining the former defaults. Added vertex
regressions for exact reuse, cross-block writes, overlapping ranges, mixed
local/shared precedence, eviction lifetime and oversized/unmapped/wrapping/
partial-block fallback, at both capture granularities. Three focused CTest checks
pass; native rebuild and whitespace check pass. No FPS benefit is claimed yet.

One restart was needed to load the new controller. Previous PID 58818 stopped
normally after SIGTERM; current PID 60047 uses the same saved manual environment
and is in baseline mode. User was asked to return to the same focused stationary
fountain scene. Audio remains muted and keyboard controls remain live.
`/private/tmp/colorsplash-current-manual.json` has current launch details.
Log: `/private/tmp/colorsplash-vertex-reuse-manual.log`. Prior metadata and binary
are preserved as `/private/tmp/colorsplash-before-vertex-reuse-manual.json` and
`/private/tmp/colorsplash-before-vertex-reuse-native`.

Prepared `/private/tmp/colorsplash-vertex-reuse-compare.py`, not started yet.
After user confirms the scene, it measures baseline / vertex-reuse / baseline,
10-second warmup and 20-second focused idle windows, rejects focus/input changes,
and restores baseline in finally. Output is a new
`/private/tmp/colorsplash-vertex-reuse-results.json`; old results are preserved.
`VERTEX-REUSE` transitions report cumulative hits/misses, compared-range bytes,
new-cache bytes and fallbacks. Include newly cached bytes as well as local
snapshot bytes when interpreting copy savings; comparisons still read contents.
All changes remain local/uncommitted; no GitHub access.


## STOP / local AI handoff — 2026-11-29

User requested wrapping up for the 5-hour usage limit. Read
**`docs/archive/handoffs/2026-11-29-continue-local-ai.md`** for the full continuation checkpoint, live process,
uncommitted changes, evidence, controls, tests and recommended next work.

Game PID 58818 is left running in the fountain with keyboard controls and muted
audio. Live control `/private/tmp/colorsplash-capture-experiment.mode` is restored
to `baseline`. The comparison wrapper was deliberately interrupted; no background
comparison remains. No new commits or GitHub operations were made.

New copied-block accounting measured vertex buffers 49.41%, uniforms 15.59%,
descriptors 15.32%, shader objects/programs 8.94%, samplers 6.16%, indices 4.57%.
There were no overlapping or unclassified blocks in the 256-draw sample.
One valid focused 20-second pair completed: baseline median 14.985 flips/sec,
shader reuse 14.97, around 1,451 draws/swap in both. Newly copied snapshot
traffic fell roughly 1,140 to 1,036 MB/sec but FPS did not improve. The planned
five-window sequence was stopped for handoff; focus-interrupted windows were
discarded. Results: `/private/tmp/colorsplash-capture-block-results-20261129.json`.

Next measured target is vertex copying/unchanged geometry. Vertex reuse is NOT
implemented. The live controller supports only baseline, measure and shader-reuse.
Do not enable shader reuse globally from this result or claim stable 30 FPS.
Native build and three focused checks pass; preserve all uncommitted work.

## Shader-read candidate: focused fountain result (2026-11-29)

User confirmed ready in the fountain with candidate PID 58003. A 15-second
focused/idle window was recorded before running the sampler: 15 pace samples,
median 15.45 flips/sec, range 13.97–16.68, all guest-time ratios 1.000. This is
still teen-rate gameplay, with no demonstrated material FPS improvement over
the baseline fountain observations. The baseline has no equivalent explicit
15-second focus window, so do not turn this into a precise A/B percentage.

Candidate CPU sample has 1,190 observations per principal thread versus 1,385
in the baseline focused sample. All-thread self counts for RenderMemory lookup
are 73 vs 125; read32 is 32 vs 55. These differently sized short samples are
consistent with lower helper cost, not a measured whole-game speedup. Memory
copying remains substantial (315 vs 373 self samples); render/guest replay,
capture and HLE waiting remain visible. Do not add inclusive stack counts or
infer GPU execution time from them. About 1,450 draws/swap and ~1 GB/sec of
reported snapshot traffic remain relevant next profiling targets.

Evidence outside Git:
`/private/tmp/colorsplash-shader-span-focused-window-20261129.json`,
`/private/tmp/colorsplash-shader-span-focused-cpu-20261129.txt`, and
`/private/tmp/colorsplash-shader-span-cpu-comparison-20261129.json`.
The idle window ends before sample invocation; its subsequent 7–11 flips/sec
samples are affected by sampling overhead and excluded. Earlier baseline
dialogue/idle samples were affected by tabbing out, per the user; preserve the
separate focused baseline sample rather than treating those lows as regressions.

The native build and equivalence/fallback tests previously passed. No new build
or code change occurred during this measurement. The candidate remains running
with keyboard controls and muted audio; no logged fault at this checkpoint.
Do not restart or claim stable 30 FPS based on this result. Handoff/TODO and
runtime changes remain uncommitted; no GitHub access.

## Fountain profile and shader-read candidate (2026-11-29)

User manually reached the fountain and finished its dialogue in baseline PID
57356. Baseline log: `/private/tmp/colorsplash-late-manual-profile-20261129-224843.log`.
Dialogue and first idle CPU samples were affected by tabbing out, per the user;
do not use their FPS as a focused baseline. After the user refocused, a fresh
3-second sample was captured in
`/private/tmp/colorsplash-fountain-focused-cpu-20261129.txt`. Sampling itself
depressed nearby pace readings, so those windows are not performance baselines.

The focused sample has 1,385 observations per principal thread. The principal
main-thread async processing branch has 821, and its principal condition wait
branch has 506. These are inclusive stack branches, not an additive CPU/GPU
budget. Snapshot lookups/read32 and ShaderMemo/fingerprint checks appear in the
rendering path; guest workers show replay/capture and shared-HLE waiting. No
direct GPU execution timestamps were collected, so do not claim the GPU has
been ruled out. Logged draw traffic is about 1,450 draws/swap. Capture reports
before the focus correction show ~2.0–2.5 GB copied per two-second window;
later ASYNC-STATS also report around 1 GB/sec. Capture timing clocks and sample
overhead preclude using these runs as uninstrumented FPS benchmarks.

Candidate: `gx2_draw_prep.h` now resolves contiguous shader descriptor/program
spans once for component hashes and fingerprints, then decodes the same words.
Missing, split, wrapped or unavailable views retain scalar reads and their fault
behavior. Hash algorithms, sample locations, same-swap memo policy and shader
invalidation are unchanged. Tests cover layouts, unaligned addresses, capped and
zero/subword sizes, unavailable spans, identical identities and program faults.
Native build and async snapshot/draw-prep/env parser checks pass.

A six-pair alternating synthetic RenderMemory snapshot benchmark has identical
checksums; scalar fingerprint checks cost ~130–157 ns/call and span checks
~33–60 ns/call. Concurrent game/build work affects these timings. This is a
microbenchmark benefit only; no gameplay FPS improvement is established.
Helper/results: `/private/tmp/colorsplash-shader-span-bench*`, outside Git.

Candidate PID 58003 was launched with keyboard controls and muted audio, with
the same environment as the baseline. Current metadata is
`/private/tmp/colorsplash-current-manual.json`; baseline metadata was preserved
in `/private/tmp/colorsplash-shader-span-baseline-manual.json`. Candidate log:
`/private/tmp/colorsplash-shader-span-manual-20261129-225951.log`. The user must
return to the same fountain camera and leave it focused/idle for comparison.
The baseline was deliberately terminated for restart, not crashed. Detailed
timings now accept `NWIIU_GRAPHICS_PROFILE_START_SWAP` (default 6000); this
manual pair sets 5500. No commit or GitHub operation occurred.

Earlier autonomous attempts were stopped: a frame at swap 8,000 exposed a dock
dialogue stall after the old script stopped A at 6,100. An extended dialogue/
hammer route was prepared under /private/tmp, but the user offered manual
navigation before it was evaluated. Do not count either attempt as a reproduced
fountain profile. Sparse captured game frames remain outside Git.

## Manual index-scratch transition passed (2026-11-29)

User confirmed that the previously failing next-scene transition loaded with
`NWIIU_DL_INDEX_SCRATCH=1`. Keyboard-only, muted run used the saved manual
settings; log `/private/tmp/colorsplash-index-scratch-manual-20261129-222735.log`
and matching JSON. The process is no longer running. No logged guest fault,
arena exhaustion or incomplete async index capture; zero missing HLE imports.
The log ends with generic `STOP instruction_budget` after 130,178,390,883
instructions, below the configured 10^15 limit. Do not call that a proven
instruction-limit stop or a crash; exit trigger was not independently recorded.

User observations: first dialogue about 25 FPS, start up to 27, walking in the
first area about 25–29. Character introductions still dip to 17–18. The next
cutscene and next-area gameplay run around 15. These are observations from this
run, not a controlled A/B proof of an allocator-caused FPS gain.

Log corroboration: approximate swaps 2,700–3,999 median 25.05 flips/sec; later
7,000–8,499 median 16.88 and 9,500–10,599 median 17.65, with final samples around
11–12. All parsed guest-time ratios in these windows are 1.000. Later scene
traffic is roughly 1,200–1,300 draws/swap versus about 600 earlier. Persistent
low throughput continues after compilation stops (no SHADER-LIVE events after
swap 8,500), so shader warmup alone cannot explain it. Identify CPU replay/
capture versus render/GPU cost in the slower scene before changing pacing.

Highest sampled persistent reservation was 51,770,480 bytes at swap 7,200, plus
16 MiB scratch. That report still has 134,205,632 tail bytes, despite fragmented
free holes. This validates the previously failing path in one manual run, not
all transitions or arbitrarily long play. Keep the candidate default off until
review; do not relocate bound descriptors or change the retirement heuristic.

Rendering issue recorded separately: the attached fountain/plaza cutscene image
shows a translucent pale-blue vertical strip through the center of the scene,
overlapping Mario. User reports flicker and similarity to the earlier central
coin artifact. A still image confirms the strip, not temporal flicker, affected
draw identity, shared cause, or whether this predates the scratch candidate.
Image stays outside Git at the user-supplied clipboard path. Rendering priority
remains after FPS and movie work; no causal fix was attempted from the image.

## Latest index-scratch experiment (2026-11-29)

Default-off `NWIIU_DL_INDEX_SCRATCH=1` separates replay indices into 16 MiB of
temporary storage in the existing arena. Persistent descriptor placement policy
and 120-swap retirement remain unchanged. Nested calls have disjoint scratch;
oversize/pressure and synchronous main-thread dispatch use persistent fallback.
Async indexed draws require a complete copied index range before queueing.

Native build, five focused checks and the GX2 suite on-flag pass, including
nested replay, immutable snapshots after reuse, oversized/shortage fallback and
synchronous-dispatch fallback. The pressure fixture replays all 257 MiB on-flag;
baseline still reports its expected arena-exhaustion fault.

Candidate run completed normally at swap 8,400, no logged guest/capture fault,
zero missing imports. No game remains running. Highest sampled reservation fell
from 156.7 MiB to 21.2 MiB persistent + 16 MiB scratch. Movement medians were
effectively unchanged (27.48 vs 27.49 flips/sec), guest time 1.000x. This is
memory-pressure evidence, not a demonstrated FPS gain or manual-transition fix;
scene equivalence/visual correctness was not independently checked.

See `docs/investigations/2026-11-30-fragmentation.md` and
`/private/tmp/colorsplash-index-scratch-summary-20261129.json`. Keep the flag
off by default until manual transition validation. Continue FPS work on measured
replay/capture costs. Changes remain uncommitted; no GitHub access occurred.

## Latest allocation-class checkpoint (2026-11-29)

The reverted arena experiment remains reverted. Opt-in
`NWIIU_DL_ARENA_CLASSES=1` diagnostics now separate host payload classes from
resident reservation bytes, with bounded size/age bins and current-bound
descriptor membership. Native rebuild and three GX2 checks pass; an extended
pressure regression also checks terminal allocation failure with the flag on/off.
See `docs/investigations/2026-11-30-fragmentation.md` for the lifetime map and validation details.

Corrected automated collection completed normally at swap 8,400, no logged
guest fault and zero missing HLE imports. No game remains running. Peak sampled
reservation use was 156.7 MiB; indices were 88.3% of resident payload bytes.
The scripted movement window (6,000–8,400) had median 27.48 flips/sec, range
20.74–28.98, guest time 1.000x. Stable 30 FPS remains unmet. These instrumented
swap windows are not independently captured matching gameplay scenes or proof
of an FPS gain. The manual transition failure was not reproduced by the script.

The first launches inherited tracing/dump flags and omitted manual performance
overrides. They are unsuitable for timing comparisons. Restarting with the saved
manual environment restored the transition by user observation. Raw evidence:
`/private/tmp/colorsplash-arena-classes-clean-{summary,env}-20261129.json` and
`/private/tmp/colorsplash-arena-classes-clean-20261129.log`. Next audit transient
index staging/capture coverage and nested replay before changing allocation;
current binding checks do not cover saved contexts. No commit or GitHub access.

## Current priorities

1. **Gameplay frame rate first:** work toward stable 30 FPS in confirmed gameplay
   scenes, measuring actual FPS separately from swap rate and game speed.
2. **Movie scenes second:** return to movie playback after gameplay frame-rate
   work has been addressed.
3. **Silhouettes and other rendering issues third:** investigate these after the
   gameplay frame-rate and movie priorities.

Updated 2026-11-28. This note records the current Color Splash rendering and
movie-transition investigations, and where the next work should resume.

## Current focus: stable gameplay FPS and timing (2026-11-28)

### Stopped for final report and Luna commit review

The user explicitly requested stopping after the cache validation. No game
remains running. Preserve the reviewed snapshot/depth diagnostics and
optimizations with their validation limits recorded below.

The cache-enabled run completed normally at swap 9,800 (exit 0), with no
missing HLE imports or logged fault. Captures at 9,000 and 9,600 confirm the
same idle dock camera and gameplay HUD as the isolated baseline. There are
no late input events. All 29 measured pace windows have guest time 1.000x.

| Measurement, swaps 9,000–9,500 | Yield baseline | Lookup cache |
| --- | --- | --- |
| All pace windows | 29 | 29 |
| All-window median FPS | 17.10 | 16.68 |
| All-window FPS range | 7.88–19.67 | 16.21–16.92 |
| Steady focused windows recorded | 10 | 29 |
| Steady focused median FPS | 16.63 | 16.68 |

The focus filter requires the preceding/current/following frontmost-app
samples to identify the game. Baseline focus logging began late, so its
focused subset only covers swaps 9,336–9,489; the cache run covers the full
window. The focused medians are effectively unchanged. Do not attribute the
tighter range to the cache from this pair: focus coverage and host conditions
differ. This result also does not negate earlier measured capture improvements.
Stable 30 FPS remains unmet in the confirmed idle scene.

The final CPU sample has 680 observations per principal thread, versus 600
in the baseline sample. Lookup self samples are 50/680 versus 51/600; the main
async-render branch is 303/680 versus 290/600, and the main condition-variable
wait branch is 303/680 versus 249/600. The busy guest replay branch is 247/680
versus 219/600. These short, inclusive stack samples do not establish a large
whole-game improvement. They still show replay/capture work and shared-HLE
waiting as worthwhile targets; avoid adding overlapping branch counts.

**Commit review:** script-only VPAD isolation is validated and useful for
reproducible testing. The new 16-entry lookup cache is still present in source
but default off; it has correctness/microbenchmark evidence and no measured
gameplay FPS benefit. Review or remove that experiment separately before
committing; no removal was performed after the user's stop request. Its flag,
CMake test, lifetime/collision tests, env documentation and benchmark evidence
are described below. Do not present it as an FPS fix. HLE parking stays off
because its comparison never reached gameplay.

Evidence: `/private/tmp/colorsplash-idle-cache-20261128.log`,
`/private/tmp/colorsplash-idle-cache-summary.json`,
`/private/tmp/colorsplash-focused-idle-comparison.json`, and the
`/private/tmp/colorsplash-idle-{yield,cache}-host-sample.txt` files. The active
build contains the opt-in cache; the preserved
`/private/tmp/colorsplash-idle-validation-native` executable predates that
experiment but includes script-only VPAD isolation. At the time of the stop,
only the checkpoint and TODO had changed since the last native build.

### Isolated Plaza idle benchmark and HLE wait control

The continuation now automates the opening dialogue, ends A presses before
swap 8,400, and measures the idle dock scene with the HP/coin HUD visible.
The first exploratory launch showed unscripted A transitions (for example at
swap 7,046, outside the script's press intervals), so it was deliberately
terminated, not crashed. Its log is preserved as
`/private/tmp/colorsplash-idle-yield-20261128.log.exploratory`.

`NWIIU_PAD_SCRIPT_ONLY=1` is a new default-off VPAD diagnostic control. It
ignores live host buttons and both sticks, preserving scripted input and
neutral input outside script intervals. This prevents window-focus/key events
from changing benchmark scenes. Normal keyboard play is unchanged when unset.
The existing Cafe runtime tests plus new active/idle script-isolation tests
pass, including a parallel run with separate temporary script files. The native
build passes. This is an automation control, not an FPS optimization.

Both new comparisons use the frozen executable
`/private/tmp/colorsplash-idle-validation-native`, launcher
`/private/tmp/colorsplash-idle-validation-run.py` (argument `0` for yield,
`1` for parking), and `/private/tmp/colorsplash-idle-validation.pad`.
Environment comparison confirms only `NWIIU_HLE_PARK` and capture-output
directories differ. Stage/replay timers are disabled; pacing, small snapshots,
surface-copy table, depth source view, and silent SDL output remain enabled.
CPU sampling is deferred to swap 9,700, after the 9,000–9,500 pace window.

The isolated yield baseline completed normally at swap 9,800, with no missing
imports or logged guest fault. Captures at 8,400, 9,000 and 9,600 show the same
idle gameplay camera/HUD; there are no input events from swap 8,400 onward.
Across 29 one-second pace samples at swaps 9,000–9,500, median was 17.10 FPS
(7.88–19.67), with guest time 1.000x. A late-started frontmost-app monitor covers
only part of that window: its 11 focused samples have a 16.59-FPS median, and
three unfocused samples are insufficient to quantify a focus penalty. These
are different subsets, not a controlled focus experiment.

The user reports about 90% of previous testing was focused and many lows
occurred during tabbing away. Preserve that context: prior capture-cost gains
remain measured improvements; do not describe focus-loss dips as regressions
or use the incomplete focus record to dismiss earlier FPS progress. New runs
record frontmost PID at roughly half-second intervals via Launch Services,
joined to pace reports in `/private/tmp/colorsplash-idle-*-focus.jsonl`.
This is sampled app foreground status, not an exact SDL focus-event trace.
No macOS background policy or global priority has been changed.

The baseline two-second CPU sample has 600 observations per principal thread.
The main thread has a 290-observation async-render branch and 249 observations
in its principal condition-variable wait branch. The busy guest worker has a
219-observation replay branch; other workers have large HLE-lock yield branches.
These are inclusive stack branches, not additive frame-time budgets. Repeated
`RenderMemory::lookup` during shader descriptor/fingerprint reads is another
measured renderer cost (51 self samples across threads), for later follow-up.
Raw evidence stays outside Git in `/private/tmp/colorsplash-idle-yield-*`.

The parking comparison completed normally at swap 9,800, but the swap-8,400
capture is black and draw traffic remains only 40 draws/swap, versus about
610 in the confirmed idle scene. Its 29.97-FPS median is not gameplay evidence.
This reproduces the invalid scene condition in the older parking logs. Keep
parking off; startup/movie progression is deferred rather than changing global
lock or scheduler policy to force this benchmark through.

The next experiment, `NWIIU_SNAPSHOT_LOOKUP_CACHE=1` (default off), adds a
16-entry captured-block cache in `RenderMemory`, retaining the existing last
block shortcut. It targets the repeated binary searches seen during shader
descriptor/fingerprint reads. Tags reset at every command bind, and uncaptured
blocks keep the same live fallback and miss reporting. Tests cover interleaved
blocks, collisions, uncaptured live holes and rebinding different snapshots at
the same guest addresses, in both capture sizes. Default/cache tests and the
cache test with fast guest memory pass; the native target builds.

Seven alternating isolated trials (3,000 command binds, 64 rounds of descriptor
reads per command) have identical checksums. Median milliseconds are:

| Interleaved captured blocks | Previous header | New cache disabled | Cache enabled |
| --- | --- | --- | --- |
| 1 | 0.476 | 0.491 | 0.519 |
| 8 | 28.801 | 23.168 | 4.503 |
| 16 | 54.419 | 45.164 | 8.379 |
| 32 (cache collisions) | 99.912 | 79.914 | 81.237 |

This synthetic access pattern shows the intended benefit and collision cost;
it is not a gameplay FPS claim. The compiler also changes the disabled-path
benchmark, so distinguish that from the cache benefit. Helpers/results are
`/private/tmp/colorsplash-lookup-benchmark*` and the before-header copy is in
`/private/tmp/colorsplash-lookup-before`. The cache-enabled gameplay validation
was run through `/private/tmp/colorsplash-idle-cache-run.py 0`, with frozen
executable `/private/tmp/colorsplash-lookup-validation-native`, log/captures
under `/private/tmp/colorsplash-idle-cache-*`, and parking disabled. Its final
scene/focus comparison and stopped state are recorded in the subsection above.
No commits, GitHub access, or game assets were added to Git.

### Resumed Plaza comparison after the model switch

The optimized comparison completed normally at swap 7,200 (exit 0), with zero
missing HLE imports. No game remains running. The launcher is
`/private/tmp/colorsplash-fps-stationary-after-run.py`, log is
`/private/tmp/colorsplash-fps-stationary-after-20261128.log`, and scene captures
are in `/private/tmp/colorsplash-fps-stationary-after-frames`. It uses the same
frozen input, diagnostic settings, silent SDL output, depth-copy view, surface
table and 256-byte captures as the preserved baseline; the executable includes
interval-union snapshots and direct async command construction. No rebuild,
source-code change, commit or remote access was needed for this comparison.

Scene verification exposed a limitation in the intended stationary test.
Both runs show the same Plaza dock camera at swaps 6,600 and 7,200, but the
baseline holds the "dry land again" dialogue while the optimized run shows
later lines and an additional character by 7,200. The input script contains
no presses after swap 5,707, and its parser returns a zero mask outside each
finite press interval; no automatic A/Start variable is set by this launcher.
The later dialogue could reflect timed progression, differing earlier entry
timing, or live keyboard input; this run did not log input events, so the cause
is unproven. Do not describe this as an identical stationary-scene comparison.

For reports whose last known swap is 6,650–7,150 (after the confirmed dock
camera and before the final capture), the measurements are:

| Measurement | Preserved baseline | Optimized |
| --- | --- | --- |
| Median flips/s | 15.41 | 16.69 |
| One-second flips/s range | 9.78–16.61 | 8.60–19.12 |
| Guest-time ratio | 1.000 | 1.000 |
| Command preparation, microseconds/draw | 1.296 | 1.007 |
| Snapshot finalization, microseconds/draw | 8.498 | 7.519 |
| Collection, microseconds/draw | 9.641 | 9.896 |
| Captured bytes/draw | 48,264 | 48,472 |

There are 33/31 pace samples and 17/16 capture windows respectively. Capture
windows cover 309,696/295,029 draws. The extracted evidence is
`/private/tmp/colorsplash-stationary-comparison-summary.json`. These wall-time
measurements support lower preparation/finalization cost, together with the
existing byte-equivalence tests and alternating microbenchmarks. The 8.3%
median FPS difference is encouraging but cannot all be attributed to the
optimizations from one pair with different dialogue states. Stable 30 FPS
remains unmet, and this dock dialogue is not a free-movement gameplay test.

Next establish a repeatable idle scene after the opening Plaza dialogue, with
input-event logging for scene validation, before making further FPS claims.
Use the existing measurements to investigate HLE-gate contention and main
renderer cost; keep guest priorities, signature coverage and interval 2.
`NWIIU_HLE_PARK` already exists as an opt-in contention control, so evaluating
it does not require a code change. All pre-existing edits remain uncommitted.

### Draw-capture breakdown and interval-union experiment

`NWIIU_CAPTURE_TIME_PROFILE=1` adds a bounded guest-side capture breakdown
for draws from swap 6,000, with at most 64 two-second reports. `prepare_ms`
covers the error check and command construction/state copy; `collect_ms`
includes requested ranges and textures; `texture_ms` is nested within collect,
and `signature_ms` is nested within texture. Finalize and enqueue timings are
separate. These are wall durations, including preemption, not pure CPU cycles.

The first capture-time run completed normally at swap 8,400 with no missing
HLE imports. A swap-7,200 image confirms Plaza dialogue. Across 26 subsequent
report windows (410,448 draw captures), preparation was 11.51 ms/s, collection
88.05 ms/s (texture handling 79.12; signatures 65.00, at 2,848 checks/s),
snapshot finalization 74.15 ms/s and enqueue/notification 10.10 ms/s. Do not add
nested texture/signature durations to collection. Log and extracted reports:
`/private/tmp/colorsplash-fps-capture-time-20261128.log` and
`/private/tmp/colorsplash-capture-time-stage-summary.json`.

Loading four signature samples ahead of the dependent hash chain passed a
serial-hash compatibility check, but showed no repeatable speed gain. That
experiment and its test changes were removed; sampling coverage is unchanged.

The retained experiment merges requested block intervals before expansion
for 256-byte snapshots. It sorts a list of ranges instead of all expanded
block numbers, then builds exactly the same sorted union used by the existing
copy/fallback path. The 4 KiB path retains its former block expansion/sort.
Tests compare bytes and block indices against serial expansion, including
reverse-order/nested requests, reuse, mapping holes and the end of 32-bit guest
memory. Default and fast-memory tests pass, and the native target builds.

Nine alternating fast-memory microbenchmark runs measured these medians for
2,000 snapshots, with the same captured byte totals before and after:

| Workload | Block size | Before | Interval union |
| --- | --- | --- | --- |
| Three broad ranges | 256 B | 10.582 ms | 8.139 ms |
| Overlapping requests | 256 B | 25.540 ms | 9.484 ms |
| Three broad ranges | 4 KiB | 8.174 ms | 8.083 ms |
| Overlapping requests | 4 KiB | 8.920 ms | 8.965 ms |

Async commands also construct their 12,504-byte `Gx2State` directly from the
source instead of default-initializing it and then assigning it. A separate
100,000-command benchmark roughly halved construction time, but preparation is
a smaller whole-game cost. Command ownership and captured contents are unchanged.

For the gameplay comparison, automated button presses now stop before the
Plaza dialogue so the scene can stay stationary. A baseline executable is
preserved outside Git at `/private/tmp/colorsplash-capture-time-baseline-native`.
The user requested stopping for a model switch before running the optimized
comparison. The baseline reached its planned swap-7,200 cutoff; check the log
tail for its exit status. No optimized stationary comparison has run, and these
operation benchmarks do not establish an FPS gain. The frozen input script is
`/private/tmp/colorsplash-fps-stationary.pad` (no presses from swap 5,800 onward).
Baseline launcher/log are `/private/tmp/colorsplash-fps-stationary-before-run.py`
and `/private/tmp/colorsplash-fps-stationary-before-20261128.log`; captures are
in `/private/tmp/colorsplash-fps-stationary-before-frames`. The swap-6,000 frame
still shows the Plaza entry camera, so confirm the later frames are the same
stationary dialogue before comparing FPS. Preserve every uncommitted change;
do not access GitHub. Raw evidence and benchmark helpers remain outside Git.

For continuation: the newly built native executable includes interval-union
capture and direct command construction. The preserved baseline executable
has capture-stage timing but neither optimization. After confirming the baseline
scene, run the new executable with the same frozen input and environment;
compare confirmed scene/stage timings, not bare swap ranges. The optimized
launcher's executable should be the active worktree build, never the older
friend checkout. Both the final native build and snapshot tests passed, in
default and fast guest memory modes. No commits or remote operations were made.

### Replay timing and depth-copy follow-up

`NWIIU_DL_TIME_PROFILE=1` enables bounded per-command wall-time attribution
inside display-list replay, beginning at swap 6,000. It reports the eight
largest self-time commands every two seconds, for at most 64 windows per host
thread. Nested replay contributes to inclusive time but is subtracted from
self time; totals must not add parent inclusive and child timings. Measurements
include host preemption and any waiting inside handlers, not just CPU cycles.
The diagnostic is off by default and does not change scheduling.

The first instrumented run ended normally at swap 8,400, with zero missing HLE
imports. Its original 32-window limit covered swaps 6,034–7,036; later the
limit was extended to cover more of confirmed gameplay. Across those original
windows, indexed draws accounted for 217.6 ms/s of self time, depth conversion
72.8 ms/s (2.279 ms/call), nested list dispatch itself 12.4 ms/s, texture binds
10.2 ms/s and color clears 7.8 ms/s. A swap-7,200 capture confirms Plaza dialogue.
These timings precede that capture and must not be called a stationary gameplay
comparison. Log: `/private/tmp/colorsplash-fps-replay-time-20261128.log`.

Two candidate changes were measured and rejected: a direct contiguous texture
hash did not consistently beat the existing chunk path; merging adjacent depth
pixels into variable-sized memcpy runs made the warm 720p copy slower (median
0.698 vs 0.486 ms). The copy-run code and gate were removed.

The retained, default-off `NWIIU_DEPTH_COPY_VIEW=1` control borrows a complete
contiguous depth source via `GuestMemory::visit_bytes`, avoiding the temporary
source allocation, zero-fill and copy. Fragmented/callback memory falls back
to the previous staging path. Destination staging and the final guest write
remain, preserving padding, write tracking and overlapping image semantics.
Nine alternating 30-copy warm 720p benchmark trials measured medians of
0.458 ms staged and 0.387 ms borrowed. This is not a gameplay FPS result.

The native build and GX2 regressions pass with table caching off, on, and with
the borrowed path in fast guest memory. The depth regression now also covers
overlapping source/destination images. Benchmark sources/results stay in
`/private/tmp`. The bounded gameplay validation log is
`/private/tmp/colorsplash-fps-depth-view-20261128.log`.

The source-view run ended normally at swap 8,400 (exit 0), with zero missing
HLE imports. The swap-7,200 capture confirms Plaza dialogue. Over early
profiling windows ending at or before swap 7,036, depth command self time
averaged 2.021 ms/call with the view versus 2.279 ms/call in the staged run.
The scenes were moving, so this is supporting evidence rather than a controlled
stationary comparison. After the confirmed Plaza frame, 83 one-second samples
had a 14.56-FPS median, range 5.53–18.49, with every guest-time ratio 1.000.
The staged diagnostic run's corresponding broad window had a 15.87-FPS median
(12.04–20.03), and the earlier non-timing run had 17.2 FPS. These are not
attributable FPS comparisons: dialogue timing differs, and the original timing
run stopped profiling before the window whereas the view run continued timing.
No whole-game FPS gain has been established. Keep the source-view option off
by default; stable 30 FPS is still unmet.

In the confirmed-Plaza portion of the view run, indexed draw self time was
218.6 ms/s and depth conversion 57.3 ms/s. The fresh CPU sample
`/private/tmp/colorsplash-fps-depth-view-host-sample-20261128.txt` still places
replay/capture and texture signatures on the busy guest worker, with other
workers waiting on the HLE gate. Next split indexed-draw capture cost into
state copying, range collection, texture validation, snapshot finalization
and queue handling. Do not change sampling coverage or guest priorities merely
to reduce those measured costs. No game remains running after this validation.

### Snapshot capture follow-up (after `b63dd38`)

Gameplay FPS work resumed with the worktree clean at `b63dd38`. Movie quality,
silhouettes and GitHub operations remain deferred. The general-tool checkout
has separate local edits; this experiment is in the Color Splash worktree.

The earlier CPU sample identifies snapshot finalization beneath display-list
replay. `RenderSnapshot::finalize` previously made one guest-memory read for
every capture block, including consecutive 256-byte blocks. The new path
copies consecutive blocks in runs of at most 1 MiB, preserving the page index
and byte layout. A run crossing an invalid mapping falls back to the old
per-block/64-byte-piece handling, so missing blocks and partly mapped blocks
retain their prior behavior. Captured ranges and capture granularity are unchanged.

Seven alternating before/after microbenchmark runs, each finalizing 2,000
snapshots of roughly 169 KB, measured these median totals:

| Memory mode | Capture block | Before | After |
| --- | --- | --- | --- |
| Sparse pages | 256 B | 18.768 ms | 11.193 ms |
| Fast guest arena | 256 B | 15.714 ms | 10.962 ms |
| Sparse pages | 4 KiB | 13.234 ms | 10.822 ms |
| Fast guest arena | 4 KiB | 13.413 ms | 8.655 ms |

These are snapshot-operation measurements, not whole-game FPS gains. The
native build succeeded. `async_render_test` passes in both default and
`NWIIU_GMEM_FAST=1` modes, including new coverage of partly mapped blocks,
holes within a bulk run, and byte identity across the 1 MiB run boundary.

The bounded automated gameplay run uses the same 30-FPS target, small capture
blocks, surface-copy table and HLE pacer-unlock settings as the previous
checkpoint. SDL's dummy audio driver silences this process without changing
guest audio production. Its log is
`/private/tmp/colorsplash-fps-coalesce-20261128.log`; launcher and microbenchmark
sources/results stay in `/private/tmp`.

The run subsequently ended normally at swap 9,000 (exit 0), without a logged
guest fault. The swap-7,200 capture confirms Plaza dialogue and swap 8,100
confirms gameplay with the HP/coin HUD. Across 101 one-second `PACE-STATS`
records after the first confirmed Plaza frame, median was **17.2 FPS**, range
**11.11–21.05 FPS**, and every guest-time ratio was **1.000**. This includes
changing Plaza dialogue/gameplay scenes, so it is not a matched-scene speedup
comparison against the previous 16.4-FPS result. Stable 30 FPS is still unmet.

A fresh 3-second sample near the swap-7,200 capture is saved as
`/private/tmp/colorsplash-fps-coalesce-host-sample-20261128.txt`. One worker's
replay branch has 505 samples; nested texture-content signature checking has
79 samples and snapshot finalization 46 samples on the largest corresponding
branches. These nested counts must not be added as independent totals.
Other guest workers have large shared-HLE-lock wait branches. This supports
profiling per-command replay/capture cost and lock hold time next; it does not
prove that changing scheduler priority or reducing texture checks is safe.
No further render or pacing behavior was changed during this run.

### Latest checkpoint — Plaza timing and CPU profile

Work is on `/private/tmp/Paper-Mario-Color-Splash-cleanbuild`, branch
`codex/pm-callback-queue-fix`, based on `5589bb8`. The user keeps the priority
on a stable 30 FPS in gameplay; movie playback and silhouettes remain deferred.
The latest automated run completed normally at swap 8,400 with no guest fault
or missing HLE imports. No game or build process remains running.

#### Guest clock behavior

Before the fix, `PACE-STATS` showed guest time advancing at about 1.4–1.6x wall
time during several Plaza windows around 12–15 FPS. `Machine::current_time_ticks`
was using a shared instruction counter that each host worker advanced, then
the pacer only moved the value forward when it was behind wall time. When
multiple guest cores were busy, that let timed gameplay run ahead.

With a started wall-clock tie, `Machine::current_time_ticks` now reads the
guest clock from the tie's wall target. Timed sleeper checks and idle-sleep
handling use the same paced clock; uncapped execution keeps its previous
instruction-based behavior. The native target rebuilt successfully in about
15 seconds. The new run reported `guest_time_ratio=1.000` through 8–23 FPS, and
the user reports that gameplay speed no longer increases unexpectedly as FPS
changes. This fixes the timing behavior, but does not by itself raise Plaza FPS.

#### Plaza FPS and rendering evidence

The clean run with the clock fix, HLE-gate release during pacer sleeps, 256-byte
snapshot blocks, and surface-copy table reached the Plaza segment. Across 23
FPS samples from swaps 6,500–8,400, median was **16.4 FPS**, mean **16.5 FPS**,
and range **9.5–20.4 FPS**. Stable 30 FPS remains unachieved. A same-window
clock-fix run without the two capture/copy options measured median **14.85 FPS**
(9.9–18.1); this suggests a gain but is not definitive because the optimized
run also enabled low-volume draw statistics.

Small blocks reduced measured Plaza snapshot traffic to about **0.31–0.47 GB/s**;
the same scene without small blocks reached about **1.2–1.8 GB/s**. Snapshot
traffic is improved but still substantial. Draw statistics during the heavy
scene counted roughly **39k–63k draws and 18k–30k display-list calls per 100
swaps**, or about 390–630 draws and 180–300 list calls per swap.

A clean Plaza CPU sample from the run without small blocks placed 973 of 1,985
samples on one guest worker inside `Gx2Runtime::replay_display_list`. Within
that work, 174 samples were in `RenderSnapshot::finalize` / `memmove`. Main
thread scan conversion and texture upload were smaller. This points to CPU
display-list replay and snapshot copying as the next optimization targets;
the sample does not isolate one HLE command as the sole cause.

An earlier instrumented comparison with small blocks measured a median of
14.2 FPS without `NWIIU_PACER_UNLOCK_HLE=1` and 18.7 FPS with it over swaps
7,200–9,900. That setting releases the shared HLE gate during a pacer sleep,
but neither run held 30 FPS and the diagnostic conditions differed. Keep it
opt-in; do not change global priority or cap the game at 15 FPS.

Logs and samples are under `/private/tmp`, including
`colorsplash-fps-clockstats-20261128.log`,
`colorsplash-fps-clockfix-20261128.log`,
`colorsplash-fps-clockfix-smallblocks-20261128.log`, and
`colorsplash-fps-clockfix-host-sample-20261128.txt`. Do not add raw logs,
game files, keys, builds or generated binaries to Git.

#### Previous optimization work retained

The current diff also contains the repeated-pattern guest fill optimization,
the indexed display-list free-block allocator, opt-in surface-copy geometry,
small snapshot blocks and borrowed snapshot spans. The fragmented allocator
microbenchmark remains **24.513 ms before / 4.275 ms after** for 6,000 small
allocations following 6,000 lists. The warm 720p depth-copy benchmark remains
**3.121 ms without / 0.560 ms with** the surface-copy table. These are isolated
operation measurements, not whole-game FPS claims. Focused tests and builds
for the earlier changes are documented in the historical sections below; no
unit tests were rerun after the paced-clock patch.

#### Next

Keep the game target at the title's `interval=2` (about 30 swaps per second).
Profile and reduce per-frame display-list replay and snapshot finalization in
the Plaza. Use scene-confirmed FPS windows; avoid fixed swap ranges when they
cross transitions. Keep movie and silhouette work deferred unless the user
changes priority.

## Earlier gameplay FPS checkpoints (2026-11-28)

The following sections record prior measurements and implementation history.
Where an older checkpoint says work was paused or a Plaza validation was
pending, the latest results above supersede that status.

#### Snapshot and depth-copy follow-up

The latest user instruction keeps this pass focused on gameplay FPS/rendering.
`NWIIU_ASYNC_CAPTURE_TRACE=1` logs the first 32 shader-pair capture layouts after
swap 6,000. In `/private/tmp/colorsplash-fps-capture-measure-20261128.log`, many
small draws captured 94–280 KB despite much smaller bound uniform/vertex data:
small objects spread across guest pages each incurred 4 KiB rounding. A local
control, `NWIIU_SNAPSHOT_SMALL_BLOCKS=1`, reduces capture blocks to 256 bytes;
the default remains 4 KiB. It captures the same requested ranges and retains
the existing live fallback for missing ranges. Missing-read logging now reports
up to 32 distinct missing blocks, rather than exhausting the log on one address.

`RenderMemory` can also lend immutable contiguous captured bytes to signature
hashing, avoiding another copy. Tests cover byte identity after later guest
writes, cross-block 16/32-bit reads, missing-block rejection, wrapping ranges,
move lifetime, live fallback, and equality with the former copied-buffer hash.
Both 4 KiB and 256-byte modes are exercised by `async_render_test`.

The small-block control (`colorsplash-fps-small-blocks-20261128.log`) reduced
matching small captures from roughly 94–106 KB to 12–14 KB. Heavy-scene snapshot
traffic fell from about 0.9–1.3 GB/s to about 0.3–0.4 GB/s. Missing-read totals
remained comparable (about 922k, with the same initial `3FF8F000` address).
The frame at swap 7,200 is a Princess Peach introduction overlay; the frame at
9,000 confirms controllable Plaza with the HP/coin HUD. The automated route's
scene/dialogue timing varies, so fixed swap windows do not establish a precise
FPS gain. This control still reported roughly 12–20 FPS in later windows and
does not establish stable 30 FPS. It was deliberately stopped with SIGTERM
after swap 9,418 and its profile/captures, not because of a guest fault.
The capture-measure baseline was also deliberately stopped after swap 8,005.

Profiles: `/private/tmp/colorsplash-plaza-capture-before-profile-20261128.txt`
and `/private/tmp/colorsplash-plaza-small-blocks-profile-20261128.txt`.
The latter also exposes the separate CPU depth-to-texture copy loop. Disassembly
of sampled handler `$_57` confirms the depth-copy surface operation, followed
by tiled address calculations and per-pixel copies. The opt-in surface-copy
table now has separate scaled-color and top-left-depth geometry plans. Both
still read fresh image bytes and preserve raw pixel bits/padding; depth copies
retain the existing crop semantics. Each mode caches two plans per caller
thread, each capped at two million pixels. New depth tests cover crop/padding,
fresh writes, layout changes, and 16/32-bit elements, with caching off and on.
The focused tests and native rebuild pass. Current control:
`/private/tmp/colorsplash-fps-small-blocks-depth-20261128.py` and matching log.

At this earlier snapshot the user had resumed local gameplay work, with
silhouettes and visual faults deferred, and no repository sync had been made.
The latest worktree and publication status are recorded at the top of this file.

The previous Plaza sample contains 99/1,128 samples on one guest worker in
`GuestMemory::fill` beneath `clear_color_surface`, while other workers wait on
the HLE gate. The old non-byte fill loop divides by the pattern length once per
destination byte. The local change seeds one period and doubles completed
periods with non-overlapping bulk copies. Range validation, write tracking,
external callbacks and aliasing behavior are retained. Sparse-page fills retain
the correct pattern phase. This changes CPU fill cost, not GX2 clear semantics.

An isolated 120-clear benchmark of a 1280x720 four-byte pixel measured 1.993 ms
per clear before and 0.201 ms after. This is a microbenchmark, not a gameplay
FPS result. New byte-for-byte tests cover periods 1, 2, 3, 4, 7 and 4,099,
unaligned starts, page crossings, short tails and surrounding-byte preservation.
The three memory modes and GX2 runtime tests pass; the native target builds.

Matched game runs use the same sanitized settings and automatic confirmations
through swap 8,000, with heavy import/thread logging removed. Local driver:
`/private/tmp/colorsplash-fps-compare-20261128.py`; results:
`/private/tmp/colorsplash-fps-compare-20261128.json`; logs:
`/private/tmp/colorsplash-fps-{baseline,fill}-20261128.log`. The baseline ended
normally at swap 8,000 without missing imports and reproduced the Plaza
slowdown. Its one capture at swap 7,600 shows several character silhouettes,
including Peach and Toad, against a textured Plaza background. The optimized
run ended normally at swap 8,000 but its corresponding capture was black and
its resource/snapshot counts show it had not reached the same scene. Its
roughly 30 FPS readings are therefore **not a gameplay improvement result**.
The comparison is invalid for FPS attribution. A diagnostic repeat extends
the run to swap 12,000 with callback counts and safe thread snapshots, using
`/private/tmp/colorsplash-fps-transition-20261128.py` and
`/private/tmp/colorsplash-fps-fill-transition-20261128.log`.

That repeat reached Plaza (capture at swap 7,200) but remained roughly
11–12 FPS in the early Plaza windows. It was deliberately stopped with SIGTERM
at swap 7,425 after the profile was obtained; its structured instruction-budget
stop is the runner's response to that signal, not a newly discovered fault.
A build started near the end, so do not use its final low FPS window as a
clean timing measurement. Callback queues were low; the prior failed transition
is not established as an effect of the fill optimization.

The post-fill profile is
`/private/tmp/colorsplash-plaza-fill-profile-20261128.txt`. The clear fill is
now a small sampled cost. Snapshot capture/copy remains substantial. An initial
attribution of another hot handler to display-list allocation was incorrect:
disassembly of handler `$_56` at its sampled offsets identified the per-pixel
CPU surface-copy loop. A size-indexed free-block allocator experiment passed
tests but did not establish a clear FPS gain and was reverted. Its local probe
(`colorsplash-fps-fill-index-20261128.log`) reached swap 9,000 normally, with
roughly 8–19 FPS across changing Plaza dialogue/camera states. Do not attribute
that range to the allocator. Neither run demonstrates stable 30 FPS.

The next opt-in control is `NWIIU_SURFACE_COPY_TABLE=1`, default off. It caches
only source/destination pixel offsets for repeated `GX2CopySurface` layouts;
each call still stages fresh source and destination pixels, validates ranges,
preserves padding and writes the destination through guest memory. The cache
key includes both dimensions, pitches, tile modes, swizzles, image sizes and
element width. It is limited to two plans per calling host thread, with at
most two million pixels per plan; larger layouts retain the original loop.
The existing surface-copy tests and a repeated-copy pixel mutation check pass
with the control off and on. The native target builds. Current local probe:
`/private/tmp/colorsplash-fps-copy-table-20261128.py`, log
`/private/tmp/colorsplash-fps-fill-copy-table-20261128.log`.
An isolated 30-copy 1280x720 linear-to-macro-tiled benchmark measured 3.685 ms
per copy without the table and 0.753 ms with a warm table. Both include fresh
guest-memory reads/writes. This does not establish a game FPS gain. The local
benchmark source is `/private/tmp/colorsplash-copy-benchmark.cpp`.

The copy-table game control ended normally at swap 9,000. Its captures at
7,200/7,800/8,400 were still black; the swap-9,000 capture confirms Plaza
dialogue. The final FPS windows are about 4–13 FPS, including the transition
and scene entry. Earlier roughly 30 FPS windows are black-screen readings.
This run does not demonstrate a matched-scene FPS gain or stable 30 FPS.
The auto-generated JSON field `fps_plaza` originally meant swaps >=7,100,
which is not a reliable scene detector; use the corrected metadata and the
captures instead. Delayed transitions occurred with the fill-only build and
with the copy-table control, but the relationship to either change is unproven.

During the delayed transition, snapshots repeatedly show the priority-30
loader (entry `02119EC8`) ready on affinity mask 2 while the priority-16 main
thread renders the black screen. `GX2WaitForVsync` currently waits on the host
before rescheduling the caller. A host wait occupies its guest core, whereas a
guest sleep would allow a lower-priority thread on that core to run. Whether
this explains loader delay needs a controlled scheduler test and a trace of
loader execution time; no scheduler/pacing change has been made in this pass.
Do not change global priority to mask it. The other measured lead is expensive
asynchronous snapshot copying (roughly 1 GB/s in Plaza). Next isolate those
costs with scene-based measurement instead of comparing a fixed swap window.
That control ended normally and no publication was made at the time. The
later gameplay runs and current publication status are recorded at the top.

### First Plaza playtest: replay arena fault

#### Follow-up: later exhaustion and keyboard movement

The split-block fix passed the original failure point but the next manual run
eventually exhausted the arena again after swap 9,600. See
`/private/tmp/colorsplash-gameplay-replayfix-20261128.log`: PC/LR remained
`C0004EB8` / `02363AA0`, scratch address `5FFFF3B0`, request 129,792 bytes.
At swap 9,600 live reservations were 233,167,792 bytes for 103,308,268 bytes of
current payload. Re-recorded display lists retained their previous peak-sized
reservation even after shrinking. The allocator now also releases unused tails
on shrink and the whole block for an empty payload. A regression failed at this
specific shrink case before the follow-up fix and now passes, including empty
re-recording, non-overlapping payloads and existing immutable-payload tests.
This is still a bounded 256 MiB arena; no arena-size increase was used.

The user also could not move with the keyboard. The input trace confirmed a
left-arrow press as D-pad LEFT (`held=00000800`) with all four stick axes zero.
The renderer only forwarded keyboard buttons, and VPADRead generated stick
values exclusively from the test script. Added live stick state and normalized
keyboard diagonals: WASD = left stick; IJKL = right stick; arrow keys retain
D-pad behavior; Enter/Space = A; Escape = B; P = PLUS/pause. Scripted stick
intervals override only the specified stick, then live input resumes. The ABI
regression covers this precedence, normalized diagonals and centering on key
release. Five focused Cafe/GX2/machine checks and the native rebuild pass.

The current validation log is
`/private/tmp/colorsplash-gameplay-keyboard-20261128.log`, with launcher
`/private/tmp/colorsplash-gameplay-keyboard-launch-20261128.sh`. It retains
normal movie shutdown, stops automated input after swap 6,308, and records
manual button/stick changes, replay-memory totals and thread/callback state.
The user later confirmed WASD movement in Plaza. The run passed both known
arena-exhaustion points and reached swap 10,162 without a logged guest fault;
longer runs and other scenes remain unverified.

**Validation checkpoint:** the user confirmed WASD movement works. PAD-EVENT
records show live cardinal and normalized diagonal stick values, then zero
on release (for example swaps 8,919–8,937). The run passed both prior arena
fault points and advanced beyond swap 10,000 with no logged guest fault.
At swap 9,900 it reserved 125,338,320 bytes for 125,338,316 bytes of current
payload, with 143,010,672 bytes free. This validates the reported repro longer
than either previous run; it does not establish all-level or indefinite stability.

The user reports **11–15 FPS in Plaza**. The logs agree and also contain lower
windows (roughly 6–15 FPS during this playtest). The user also reports choppy
Plaza audio and suspects it is related to the low frame rate. That relationship
has not been measured independently and remains a hypothesis. Do not call the
game smooth or fully playable. `/private/tmp/colorsplash-plaza-fps-sample-20261128.txt`
is a three-second host sample taken near the end of the keyboard test. The
renderer main thread is often waiting for asynchronous work, while a guest
worker spends substantial sampled time in nested GX2 display-list replay and
memory operations; other guest workers wait to enter the shared HLE gate. The
render stats show roughly 0.7–1.0 GB/s of snapshot copies in sampled windows.
These are leads for CPU-side command/snapshot cost and HLE contention, not a
precise CPU/GPU time breakdown. At the time this older playtest note was written, the user had paused FPS work
pending their five-hour limit. They later resumed gameplay profiling; the latest
status is recorded at the top of this file.
The black Toad remains visually confirmed and unresolved.

**End of keyboard playtest:** the user additionally reported graphical glitches
during coin collection and a polygon stretching toward the background on first
entering Plaza. They reported another crash after breaking three boxes. The
launcher result shows this last exit was the configured **550-second wall-time
cutoff**, not a recorded guest fault. The log advances through swap 10,162 and
contains hammer/B input and a newly compiled effect shader near swap 10,100,
with no STOP/guest-fault marker. Do not list box-breaking as a proven crash
reproducer based on this run. Test it again without a short manual-play deadline.
The graphical reports remain valid observations requiring a targeted capture.
The process has stopped; no playtest or verification job remains running.

The black Toad is visually confirmed in the single local frame
`/private/tmp/colorsplash-gameplay-replayfix-frames-20261128/present_6600.png`.
The surrounding Plaza and dialogue render; Toad is an opaque black silhouette.
Do not claim the allocator fix resolves this separate rendering issue.

The user confirmed the game reached Plaza, then reported a crash during a short
manual playtest and that Toad appeared as a black shadow. The renderer issue is
recorded separately; it has not been diagnosed or fixed.

`/private/tmp/colorsplash-gameplay-transition-20261128.log` captures a structured
guest fault, **not** the planned test cutoff or a macOS native crash:
`GX2 display list replay arena exhausted`, PC `C0004EB8` (GX2EndDisplayList),
LR `02363AA0`, scratch address `5FFFC250`, requested payload 126,576 bytes.
The last swap checkpoint was 6,914. The allocator reported 15,097 recorded
lists and 6,091 free blocks. Movie End/Close succeeded; app-callback cancellation
had zero queued entries to remove. The old null-mutex fault did not recur in
this run. This does not validate gameplay generally.

The allocator consumed an entire recycled free block for any smaller request,
including blocks merged from many retired lists. That can strand most of a
large block behind one tiny live display list. A regression first failed with
the old code: free a 64 KiB replay block, allocate a 16-byte list, then a 32 KiB
list; the second list could not use the supposedly free remainder. The narrow
fix aligns capacities to 16 bytes, selects a best-fitting free block and splits
off the requested amount, retaining the remainder. The arena was not enlarged,
and live payloads are not overwritten. Existing immutable-payload regressions
and the new recycling regression pass. Native rebuild and five related
machine/Cafe/GX2 checks pass.

`NWIIU_DL_ARENA_STATS=1` reports reserved/payload/free bytes every 300 swaps.
`NWIIU_PAD_EVENT_TRACE=1` logs up to 512 button/stick changes. The opt-in
`NWIIU_GAMEPLAY_THREAD_TRACE=1` captures gated scheduler state every two seconds
for up to 240 reports; running contexts on other host cores omit registers to
avoid reading a CPU context concurrently with execution.

The validation run is `/private/tmp/colorsplash-gameplay-replayfix-20261128.log`,
launched by `/private/tmp/colorsplash-gameplay-replayfix-launch-20261128.sh`.
Automatic A/START input ends after swap 6,308 so subsequent playtest input is
manual. A single composited capture was made at swap 6,600 for the Toad report.
The first fix's later exhaustion and subsequent validation are described above.

All new probes clear inherited `NWIIU_*` settings before invoking their explicit
launch configuration. The parent shell unexpectedly had AUTO_A, AUTO_START,
GPU_DRAW_TRACE, SHADER_DUMP and SHADER_TRACE enabled; an initial short probe was
stopped after discovering those settings. Their presence also limits comparison
with earlier movie runs. The Cemu save folder for this title exists but, like
the diagnostic save roots, contains no usable post-intro save.

The user has explicitly deferred movie-scene quality and asked to focus on
gameplay. Preserve the local movie diagnostics and leave their experimental
controls off by default. Controlled playtests are monitored in the active task;
check process state before starting another instance.

The first milestone is a reproducible transition into **Port Prisma Plaza** and
working movement/interaction. No retained log or note verifies that milestone.
The older `/private/tmp/colorsplash-gameplay-fallback-controlled.log` completed
movie shutdown, then stopped with `invalid mutex` in `OSLockMutex`, import PC
`C0004708`, LR `024353B4`, address zero. That predates the queued-callback
cancellation fix and is not proof of a current fault. The later
`/private/tmp/colorsplash-postmovie-cancel-test-20261128.log` removed 634 stale
movie audio callbacks but then stalled at approximately swap 8,360 with 1,297
other callbacks pending. Its scripted A at 10,000 was never reached. Investigate
this transition rather than continuing to tune frame cadence.

The diagnostic save roots `colorsplash-postmovie-input-save`,
`colorsplash-fresh-save` and `colorsplash-stop-context-save` exist but contain
no save files. The old gameplay input script is
`/private/tmp/colorsplash-gameplay-pad-script.txt`; its periodic START/A taps
are an attempted skip/confirm sequence, not a verified route into gameplay.
Do not reuse old launchers without replacing their executable paths: some
still point to the friend checkout instead of this active cleanbuild worktree.

Next: use a copied save root and the normal game skip/confirm path, log movie
closure and subsequent main/loader progress, and capture a host-thread-safe
guest snapshot if the transition stops. Verify movement, camera, interaction,
scene changes and rendering in the first controllable scene. The general
checkout's older handoff also notes a thread-local AXUserBegin/AXUserEnd
protection mismatch; keep it as an unproven lead if a callback/sync wait is
demonstrated. Do not assume it explains the stall without a current trace.

## Latest movie-shutdown investigation

### Movie queue sender and audio dependency (local, 2026-11-28)

Continued in the existing worktree at `c3cfc13` without applying the handoff
patch again. Preserved the previous local diagnostics. No remote operations,
commits or pushes were performed. Diagnostic boots use a copy of the existing
save root: `/private/tmp/colorsplash-message-trace-save-20261128`.

`NWIIU_MESSAGE_QUEUE_TRACE=movie` now traces queues encountered by named Mp4
threads, then matching sends/receives from any thread. `1` traces all queues;
a hexadecimal address filters one queue. Records include monotonic host time,
guest ticks, queue occupancy, flags, result/event, thread/name, import PC, LR,
four message words and four guest caller LRs. The trace stops at 100,000 records.
The initial all-queue boot was stopped early because sound queue traffic was
too noisy; use the movie filter for this investigation.

The sender is **Mp4 Core Thread**, `4D974890` in these boots, feeding video
queue `4D8A6870` and audio queue `4D8A4698`. Video receiver: `4D8A9348`.
The video send stack is `02437C88 <- 024367A8 <- 0243295C <- 0270F3D0`;
receive stack is `02437CC0 <- 02437928 <- 02437994`. Generated guest source
shows that message word 0 is worker command **1**, sent by a virtual call in
`024366F8` after preparing a shared work buffer. The receiver dispatches through
its vtable in `024378D4`. Other message words are copied from a stack slot whose
wrapper initializes only the first word; do not interpret those as proven payload.
Video work records use two shared slots of size `0x2A0`; audio uses `0x320` slots.

`/private/tmp/colorsplash-movie-queues-20261128.log` ended at swap 2,200:
555 H.264 submissions, last PTS 18,485 ms, maximum submission gap 1,927 ms.
There were 17 video queue waits above 500 ms, maximum 1,092 ms. The maximum
matching send-to-receive delay was 27 ms: messages arrive late, then are received
promptly. No missing HLE imports or guest fault was logged.

`/private/tmp/colorsplash-movie-sender-waits-20261128.log` ended at swap 1,800:
283 submissions, last PTS 9,542 ms, maximum gap 1,831 ms. Matching video messages
were received within 1 ms. The core thread repeatedly calls OSSleepTicks returning
to **02434984**, inside audio-buffer handoff function `02434904`. A 1,651 ms
gap between video work sends contains 894 core-thread sleep/wake pairs there.
The wait condition needs audio object `+0xB6 == 0`, `+0xB7 != 0`, `+0xB9 != 0`.
Audio processing at `02434E40` sets `+0xB6` and `+0xB9`; it clears `+0xB6` on
return at `024351B8`. Thus demux/video dispatch waits for the audio worker.

`NWIIU_MOVIE_AUDIO_WAIT_TRACE=1` adds at most 1,000 snapshots, at 100 ms intervals
per watched thread, of these guest wait-loop flags and the 64-slot PCM ring.
It is Color Splash-specific and does not change the wait behavior. Baseline
`/private/tmp/colorsplash-audio-buffer-waits-20261128.log` ended at swap 1,700:
274 submissions / last PTS 9,142 ms over 18,954 ms of host movie time; maximum gap
1,120 ms, 14 gaps above 500 ms. All 168 snapshots were of the core thread.
The first probe used caller addresses rather than the audio sleep helper's
return PC, so it did not capture audio-worker waits; that probe was corrected
after this run. Ring occupancy in these snapshots never exceeded 34/64. The movie
voice was stopped in 117 snapshots while the ring refilled, then restarted around
32 occupied slots. This supports insufficient audio production, not a full-ring
backpressure explanation. The audio worker is executing guest AAC routines at
`0267D184` / `0267D500`, with outputs committed by `02434CF4`.

A four-second host sample during this baseline is saved at
`/private/tmp/colorsplash-movie-audio-host-sample-20261128.txt`. Of 916 samples
on the worker for guest core 1, 390 are inside the swap pacer's host sleep under
`Executor::run_slice`'s HLE gate. The guest core 2 worker has 323 samples waiting
to enter that gate. These are sampled stacks, not precise CPU utilization.
This supplies concrete evidence for a narrow lock-release control, rather than
changing the swap rate or global guest priorities.

`NWIIU_PACER_UNLOCK_HLE=1` is a new **default-off diagnostic control**: the
existing pacer sleeps until the same deadline while releasing the host HLE gate,
then reacquires it before touching shared runtime state. Its guest context stays
running on its core. This is not yet a production pacing policy; concurrent
pacer callers and shutdown still need validation. `machine_host_sleep_test`
checks that another Cafe core can enter HLE during this sleep. It and the six
related machine/coreinit/runtime/H.264/pacer checks pass. Native rebuild passed.
Comparison boot is `/private/tmp/colorsplash-pacer-unlock-control-20261128.log`.
It reached the same swap 1,700 cutoff with 315 submissions / last PTS 10,510 ms
over 17,714 ms host movie time; maximum gap 917 ms, 14 gaps above 500 ms.
The voice was stopped in 103/169 sampled waits, maximum PCM occupancy 34/64.
The change helps progress but does **not** resolve the stalls. No guest fault
or missing import was logged. Leave the control off by default.

The launcher inherited `NWIIU_FS_TRACE=1`. `GuestMemory::init_store()` disables
inline fast page accesses whenever `trace_env_set()` sees this switch, even
though `color-splash-fast` sets `NWIIU_GMEM_FAST=1`. Host samples show expensive
slow memory access in the guest audio transform (`02680128`, `02680320`) and
final mix. A separate one-variable comparison removes FS_TRACE while keeping
the unlock control and all movie diagnostics: launcher
`/private/tmp/colorsplash-movie-fastmem-launch-20261128.sh`, log
`/private/tmp/colorsplash-no-fs-trace-control-20261128.log`.
This run reached swap 1,700 with 420 submissions / last PTS 14,046 ms over
15,847 ms host movie time; maximum gap 701 ms, eight gaps above 500 ms.
The corrected audio probe captured actual ring-full waits (64/64), while later
voice stops still occurred (64/141 total sampled waits). This improves progress
but does not establish smooth playback. The memory stress/benchmark test ran
concurrently with this last comparison, so treat it as directional evidence,
not a clean performance benchmark. Movie work was then deferred at user request.
All 11 focused checks, including memory modes and the host-sleep regression,
passed; the native target built. No missing import or guest fault was logged in
the short movie controls. They did not validate movie shutdown or gameplay.

Local helpers: `/private/tmp/colorsplash-message-trace-launch-20261128.sh`,
`/private/tmp/colorsplash-queue-metrics-20261128.py`, and
`/private/tmp/colorsplash-disasm-local.py`. Original local changes were also
snapshotted to `/private/tmp/colorsplash-before-message-trace-20261128.patch`.
Raw traces and generated guest source remain local and must not be committed.

### Paused checkpoint after publishing c3cfc13

This records the earlier movie handoff. Commit `c3cfc13` was published in the
friend's draft PR at that time; the user later requested gameplay updates only
on their own repository. Four subsequent diagnostic
files remain uncommitted: `machine.h`, `machine.cpp`, `machine_host_threads.cpp`
and `h264_runtime.cpp`. They add movie-thread sleep/block/wake tracing and
per-worker elapsed-slice reports; they do not implement a new playback fix.

The latest run, `/private/tmp/colorsplash-movie-waits-20261128.log`, ended
normally at its planned swap 2,200 cutoff with zero missing HLE imports. It
identified the submitter as `Mp4 Video Thread`, guest thread `4D8A9148`, priority
16, affinity mask 4. An 876 ms decode submission gap contains an 875 ms block
at guest import `C0004728`, waiting on `4D8A6670`; another 636 ms gap includes
635 ms waiting on that same object. The import manifest identifies C0004728
as **coreinit::OSReceiveMessage**, not OSLockMutex or OSWaitCond. The wait object
is therefore a guest message queue. Do not treat its absence of messages as
proof of a broken queue implementation.

Next identify the guest call site receiving from this queue, the sender thread
and message meaning, and what delays the sender. Trace OSReceiveMessage /
OSSendMessage for this queue with PC/LR, thread, flags and monotonic host time.
The video thread also has short OSSleepTicks calls (C0004798), returning to
02436130. Correlate those sleeps separately from the long receive waits.
Elapsed slice reports include host scheduling and HLE lock waits, not pure CPU
time. Avoid changing queue or scheduler behavior before the sender is known.

### Review snapshot scope

The review update includes the pending movie/audio work from this cleanbuild
checkout: relative content paths now resolve against each FS client's working
directory, audio tracing is opt-in, and audio frame production accounts for
the GX2 swap interval. These supporting edits were already present during the
movie investigations below. The decoder PTS propagation and distinct callback
argument slots are included with the newer ordering/continuation work, so the
review snapshot contains their dependencies rather than only the last patch.
Experimental callback scheduling and synchronous H.264 switches remain off by
default. No game data, generated code, local traces or built app is included.

### Synchronous movie callback control

`NWIIU_H264_SYNC_CALLBACKS=1` now runs delivered H.264 output callbacks as a
guest continuation on the calling decode thread. The HLE suspends its return,
saves CPU state, lets callbacks execute in ordinary scheduler slices, and
restores the caller's registers, stack, LR, return PC and result after the
batch. Instruction accounting is preserved. End's buffered tail is one batch.
Borrowed asynchronous callbacks can interrupt this continuation; nesting depth
distinguishes their returns. No recursive guest execution occurs under the
HLE gate. The switch is OFF by default pending game validation.

The new machine regression checks same-thread execution, batch completion,
register/stack restoration and instruction accounting. A separate
`h264_sync_callback_test` verifies actual decoder output completes before
Execute resumes and does not enter the external callback queue. All four
focused tests (machine, Cafe runtime, H.264, synchronous H.264) passed.

At swap 2,800, `/private/tmp/colorsplash-h264-sync-control-20261128.log`
delivered 985 frames (last PTS 32,899 ms), no guest fault. Both sync mode and
the prior callback scheduling control were enabled. This did not improve
decode progress over the earlier scheduling-only run (1,045 frames); do not
claim it fixed motion. User reports audio sounds good while video moves, but
both still advance in bursts associated with the WINDOW TITLE refresh.

That clarification prompted a separate main-thread event-loop investigation:
`async_service()` consumes render commands but does not pump SDL/macOS events;
the outer runner pumps only when Machine::run returns. The title changes every
second. `NWIIU_EVENT_PUMP_TRACE=1` logs outer event-pump gaps over 100 ms.
A temporary `NWIIU_ASYNC_EVENT_PUMP=1` control pumped SDL events after every
asynchronous swap. At swap 2,800 it delivered 909 frames (last PTS 30,363 ms)
without a guest fault. The user explicitly confirmed it still paused/jumped.
The event-pump control was removed; do not pursue it as a supported fix based
on the window-title correlation alone. The trace remains available.

Next diagnostic: `NWIIU_MOVIE_UPLOAD_TRACE=1` logs movie luma texture serial,
PTS and monotonic host time whenever a texture is created/refreshed. H264-FRAME
also logs monotonic host time. Compare decode/output cadence with texture
upload cadence in
`/private/tmp/colorsplash-movie-delivery-upload-20261128.log` before changing
texture caching or presentation. The cutoff is swap 2,200; this is not a
full-movie/End validation run.

That upload trace ended normally at swap 2,200. It logged 580 decoded output
frames: median gap 2 ms, maximum 1,204 ms, with 27 gaps over 500 ms. Luma texture
updates carrying a changed PTS had median gap 33 ms, maximum 1,320 ms, with 18
gaps over 500 ms. The last upload carried PTS 18,584 ms, while the last decoded
output carried 19,385 ms (normal decode-ahead remains). Upload PTS did not go
backwards. This confirms bursty frame availability upstream of upload; it does
not prove the renderer has no other issue.

`NWIIU_THREAD_SLICE_PROFILE=1` adds an opt-in, per-worker guest profile at slice
boundaries, reporting retired instructions attributed to each slice ENTRY PC
and guest thread. These counts are sampled work, not function coverage, wall
time attribution, or a complete execution trace. The run in
`/private/tmp/colorsplash-movie-thread-profile-20261128.log` also ended normally
at swap 2,200. Frequent entries are the final mix filter loop at
`025BD28C..025BD320` and resource-decompression loops at `0233C794` /
`0233CA14`, alongside synchronization/wait code. No evidence yet identifies
which producer thread accounts for each one-second decode gap. Next correlate
the movie decode caller's thread identity and blocked/running state with these
gaps, and measure per-thread elapsed slice time. Do not rewrite VideoToolbox or
optimize the decompressor without proving its ABI and timing contribution.

### Callback backlog and silent-audio follow-up

The user reports that the ordering fix still looks choppy and movie audio is
absent. `NWIIU_CALLBACK_STATS=1` now reports pending callbacks grouped by
function, oldest enqueue age, and the active callback's borrowed thread state.
It is opt-in and does not change scheduling. The replay in
`/private/tmp/colorsplash-callback-stats-20261128.log` reached its planned swap
3,500 cutoff without a guest fault. At swap 1,648 it had 3,533 pending callbacks:
1,170 app movie callbacks (`02435D74`), 1,169 each of the two final mix callbacks
(`025BD190` and `025BD464`), and 25 movie output callbacks (`024375BC`). The
oldest movie output callback was 3,317 ms old. Window FPS near 30 does not prove
movie content is progressing at 30 fps. Audio captures also overrun the 16-frame
output ring and include long runs of zero samples.

Source comparison identified another concrete AX bug: registering the movie's
app-frame callback overwrote the earlier sound-engine registration
(`026E96E0`). Cemu `snd_core/ax_ist.cpp` and `ax.h` keep 64 independent app
registrations and a separate frame callback. The local runtime now follows
that model, preserves the other registrations on deregistration, returns the
previous frame callback, and uses Cemu's null/full/not-found error values.
Registration no longer synthesizes an immediate audio tick. Duplicate app
registrations occupy separate slots, as in Cemu. Queued cancellation occurs
only when no registration of that function remains. The machine, Cafe runtime
and H.264 tests all passed, including a new multi-registration regression.

The rebuilt comparison run
`/private/tmp/colorsplash-audio-multicallback-verified-20261128.log` ended at the
planned swap 2,800 cutoff with 638 movie frames, maximum sampled queue 5,143,
and maximum reported oldest wait 3,871 ms. The final-mix callback was often
READY at borrowed priorities 16 or 30, rather than blocked on a mutex.

Diagnostic control `NWIIU_CALLBACK_RUN_TO_RETURN=1` makes the host scheduler
prefer an active, ready borrowed callback on its eligible core, respecting
affinity and pinning. It is OFF by default and is not a production scheduling
policy. At the same swap 2,800 cutoff,
`/private/tmp/colorsplash-callback-priority-control-20261128.log` delivered
1,045 frames, with maximum sampled queue 53 and oldest reported wait 57 ms.
Both runs ended normally without guest faults. These are log samples and
movie decode progress, not measurements of distinct frames displayed.

The user observed video and audio still advancing in roughly one-second
bursts during the control run. Smooth playback is NOT fixed. The next concrete
ABI mismatch is H.264 output callback timing: Cemu's `H264Dec.cpp` calls
`H264DoFrameOutputCallback` / `PPCCoreCallback` as part of Execute before
returning to the decode thread, whereas our `deliver()` queues external
callbacks to execute later on unrelated borrowed threads. Investigate a
synchronous guest callback continuation with preserved CPU context and
scheduler-safe blocking; do not recursively run guest code while holding the
host HLE gate. Preserve the buffered five-frame ordering and End flush.

Cemu also executes audio on a dedicated driver thread and uses a bounded
16-message audio frame queue; our generic callback deque is unbounded and
callbacks borrow arbitrary guest threads. A proper audio callback execution
context remains preferable to enabling the diagnostic priority control by
default. Do not truncate movie callbacks or change global guest fairness.

### Video ordering follow-up (2026-11-28, local changes)

The actual opening MP4 is 2,500 frames / 83.416667 seconds, approximately
29.97 fps, H.264 High profile with B-frame reorder depth reported as 2 by
ffprobe. A temporary AVAssetReader harness fed its access units through the
existing VideoToolbox decode path: all 2,500 decoded, but 833 output timestamps
went backwards. Mean decode time was 0.97 ms (p95 1.52 ms); synchronous decode
alone therefore does not explain the very slow playback observed in game.

`H264DECExecute` now honors buffered mode (`OUTPUT_PER_FRAME == 0`) by retaining
five decoded frames and delivering the earliest presentation timestamp first.
End flushes all remaining frames; immediate per-frame mode stays immediate.
Cemu's `H264Dec.cpp` documents the five-frame buffered behavior. This avoids
publishing B-frames to the game's presentation queue in decode order. No
asynchronous VideoToolbox work has been enabled.

An isolated real-movie HLE replay then produced 2,500 callback result blocks
with zero backward timestamps, including the final tail. Mean Execute time was
0.79 ms (p95 1.28 ms); this is a separate sample, not a controlled speedup
claim. The decoder regression test passes, including checks for five withheld
frames, ascending timestamps, output-buffer identity and End flush. The test
fixture now maps its main stack and executes imports directly so pending
callbacks cannot replace the requested import during test setup.

The rebuilt live-game run is logged at
`/private/tmp/colorsplash-video-order-test-20261128.log`; it ended normally at the configured swap 4,500 cutoff. It delivered 988 movie
frames with zero backward callback timestamps, no H264-ERROR and no guest
fault. This covers about 33 seconds of movie content; it is not a complete
playback or shutdown run. Visual smoothness, gameplay, audio synchronization
and the earlier shutdown stall remain unverified.

The native target rebuilt successfully with a targeted fix in
`Machine::cancel_pending_callbacks()`: `AXDeregisterAppFrameCallback` now
removes waiting instances of the callback being deregistered. A diagnostic
replay decoded all 2,500 movie frames and reached `H264DECClose`; the callback
at guest address `0x02435D74` was deregistered with **634 queued instances
removed**, **1,297 other callbacks still queued**, and **no active instance**
at that moment. This supports the stale-callback explanation for the earlier
null-mutex guest fault, but does not prove it fixed the transition.

The run stopped advancing swaps at 8,360 after movie shutdown, while the host
process remained CPU-busy. It did not reach the scripted second A press at swap
10,000, so this run neither confirmed nor disproved the post-movie fault. The
guest-thread signal dump did not produce a dump in host-thread mode. Next, add
a compact per-function summary of the 1,297 remaining callbacks and capture a
host-thread-aware guest thread snapshot at the stall before changing more
runtime behavior. The latest run log is
`/private/tmp/colorsplash-postmovie-cancel-test-20261128.log` on the test Mac.

The module compatibility alias is working: `snd_core` handlers are mirrored
to `sndcore2`, and the guest's deregistration import reaches the handler. The
remaining callback queue may include H.264 frame callbacks and audio mix
callbacks; identify which entries remain before canceling other callback types.

The pasted H.264 notes also match the implementation: macOS already uses a
persistent VideoToolbox session, but each decode call uses synchronous flags
and waits for asynchronous frames before returning. That is a strong
movie-latency lead, separate from the callback/mutex fault. Apple documents
the synchronous behavior when asynchronous decode is not requested, and
Cemu's release notes describe reducing H.264 latency through asynchronous
decoding: [VideoToolbox API](https://developer.apple.com/documentation/videotoolbox/vtdecompressionsessiondecodeframe%28_%3Asamplebuffer%3Aflags%3Ainfoflagsout%3Aoutputhandler%3A%29?changes=_2_1),
[Cemu releases](https://github.com/cemu-project/Cemu/releases/). Investigate
async decoding only after the queue stall is understood; do not bypass guest
frame delivery or guest memory yet.

## Current state

The game reaches its title screen and renders coherent title art. After input,
the movie/transition rendering path still falls back to the software renderer
with an `unbound GX2 uniform block` error. The latest diagnostic run ended at
its configured 10-billion-instruction budget without a guest memory fault.
The observed draw range is around draw 53,501.

## Evidence collected

- Pixel shader `0x6001EA20` is a 232-byte synthetic object generated for a raw
  PM4 shader display list. Its mode field is zero, its uniform-block count is
  zero, and its uniform-block metadata pointer is null. The actual shader
  program is carried separately in the display-list context registers.
- The shader translation reaches pixel uniform bank 0, vector 0 (`b[0].x`).
  The current renderer indexes `pixel_uniform_blocks` directly by that bank,
  but the diagnostic has no valid slot-0 binding at the failing draw.
- `GX2SetPixelUniformBlock` traces show regular writes to slots 7, 8, and 9,
  but none to slot 0 in the captured run.
- `GX2SetShaderModeEx` records the guest setting mode 1, followed by the
  synthesized fake shader object's mode 0 when the PM4 shader list rebinds it.
  This may be wrong state for the raw-PM4 path; verify how mode is meant to
  persist before changing it.
- `apply_patched_shader_list` in `nWiiURuntime/src/gx2_runtime.cpp` parses
  type-3 `IT_SET_CONTEXT_REG` packets to reconstruct shader objects. It does
  not currently decode type-3 `IT_SET_RESOURCE` packets or carry their
  resource descriptors into GX2 state.
- Cemu's official implementation of `GX2SetPixelUniformBlock` emits an
  `IT_SET_RESOURCE` packet at `registerBase + index * 7`, with the physical
  address, size-minus-one, and resource flags. This makes PM4 resource-state
  loss a strong lead, not yet a proven root cause: the captured trace has not
  established whether the failing list actually contains the needed slot-0
  descriptor.

## Next diagnostic, before a fix

1. Add a narrow PM4 trace for `IT_SET_RESOURCE` in patched display lists.
   Decode the register base and each 7-register resource descriptor using
   Cemu's register definitions; print only pixel uniform-block registers and
   their address/size words.
2. Determine whether the target list contains a descriptor for slot 0 and
   whether its address maps to the expected guest memory. Compare it with
   neighboring slot 7/8/9 descriptors and the `GX2SetPixelUniformBlock` HLE
   calls.
3. Trace the active uniform mode at the exact draw, not only at shader-bind
   calls. Establish whether the synthetic object's mode 0 is incorrectly
   overwriting a guest-set mode 1.
4. Only after those checks, implement the smallest state update needed for the
   demonstrated descriptor/mode mismatch; rebuild and do one targeted log
   run. Screenshots are not the priority for this diagnostic.

## Relevant source and docs

- Cemu GX2 implementation: [`GX2_shader_legacy.cpp`](https://github.com/cemu-project/Cemu/blob/main/src/Cafe/OS/libs/gx2/GX2_shader_legacy.cpp), especially `_GX2SubmitUniformBlock` and `GX2SetPixelUniformBlock`.
- The same source shows shader program state is submitted as PM4 context-register packets, separate from uniform resources.
- Local parser and synthetic shader construction: `nWiiURuntime/src/gx2_runtime.cpp`, `apply_patched_shader_list`.
- Uniform-bank decode and GLSL constant access: `nWiiURuntime/src/latte_shader.cpp`.
- Renderer uniform block lookup and fallback detail: `nWiiURuntime/include/runtime/wwhd_renderer.h`.
- Diagnostic log: `/tmp/colorsplash-uniform-block-diagnostic.log`.
- Captured synthetic shader object: `/tmp/colorsplash-uniform-shaders/ps_object_6001EA20.bin`.

## Important caveats

Do not conclude yet that the guest block was corrupted or that increasing
memory fixes this rendering issue. The log points to missing GPU resource
state or incorrect mode propagation. Also do not assume that every PM4 shader
display list owns its uniform bindings; GX2 HLE API calls and display-list
state may both contribute. Preserve the existing broad diagnostics and limit
the next game run to the first failing draw window.

### Local performance follow-up, 2026-11-29

Retained handoff branch executable ac47510. Normal paced startup with cooperative
scheduling (`NWIIU_HOST_THREADS=0`), async rendering, FPS cap 30, small snapshots,
surface-copy table, shared vertex views, fast texture signatures and depth-copy
view measured 21.4 FPS median after the movie (swaps 2700–3691). This is an
early post-movie scene, not validation of a full Plaza walk. Guest clock 1.000x.
Adding lazy guest scan copies did not reach 30 FPS either. No launcher defaults
were changed. Startup-skip trials were excluded from normal-play conclusions
because unpaced skipped startup produced audio lag and capture misses.
A three-second paced CPU sample records memory-copy, texture-signature and
RenderMemory lookup work. CPU sample and trial logs remain in /private/tmp under
colorsplash-perf-* and colorsplash-paced-cpu.txt. Stable 30 FPS remains unmet.

### Explicit FPS-cap correction, 2026-11-29

The optional FPS cap used future scheduled flip time as its spacing origin,
adding avoidable delay. It now spaces actual presentations using last_present_ns.
Added an interval-2 / explicit 30 FPS fake-clock regression, including minimum
present spacing. Rebuilt the native runner. Normal paced startup validation
keeps FPS_CAP=30 and guest time at 1.000x. Gameplay remains below 30 FPS, so this
fix alone does not resolve the original slowdown (earlier low-FPS runs had no
explicit cap). Final run /private/tmp/colorsplash-pacer-fixed.log, CPU sample
/private/tmp/colorsplash-pacer-fixed-cpu.txt. No startup skipping in this run.

### Contiguous snapshot bulk reads, 2026-11-29

RenderMemory::read_bytes now uses the existing validated snapshot flat_span
when the whole request is captured contiguously, copying once instead of
performing lookup/copy for each 256-byte block. Requests crossing uncaptured
holes retain the previous path. Added a bulk-read regression spanning capture
blocks after live guest memory mutation. Both async_render tests pass.
Native runner rebuilt. Same normal-start capped configuration as the previous
run measured 23.4 FPS median in early post-movie swaps 2700–3650 versus 22.7
before (9 versus 8 FPS reports). Ranges overlap and scenes are matched only
by swap window, so the single pair does not establish a whole-game speedup.
Stable 30 FPS and a full Plaza walk remain unverified. Raw run log is
/private/tmp/colorsplash-span-fixed.log. No accelerated/hidden startup used.

### Persistent shader prewarming, 2026-11-29

The macOS launcher now defaults to ~/Library/Caches/nWiiURecomp/color-splash/shaders
and explicitly enables startup prewarming/hold. User overrides remain supported.
Previously temporary-cache cleanup made repeated trials cold. The cold normal
startup run recorded 78 compile stalls totaling 4837 ms and created about 20 MB
of cache. A brief follow-up checks SHADER-PREWARM entries/built/failed.
Shader cache test passes and launcher shell syntax passes. Keep the persistent
cache across runs. This addresses first-encounter compile stutters, while
sustained gameplay throughput remains below 30 FPS.

### Completed-command reuse experiment, 2026-11-29

Tested a mutex-protected pool of up to 16 completed async commands, excluding
snapshot capacities above 1 MiB, retaining capture buffers between commands.
Snapshots were recycled only after rendering/unbinding; per-command refresh,
audio and invalidation state was reset. Both async tests passed. Normal paced
startup with persistent shader cache measured median 22.2 FPS after swap 2700
versus 23.2 FPS in the preceding unpooled run. Different cache warmth and host
conditions limit this pair. No demonstrated gameplay benefit, so the pool and
buffer-retention experiment were fully reverted and native runner rebuilt.
Both async tests pass again. Existing bulk-read optimization remains.
Raw experimental log /private/tmp/colorsplash-pool.log. Persistent shader cache
was preserved. Stable 30 FPS is still unmet.

### Depth conversion CPU optimization, 2026-11-29

Temporarily moved opt-in replay/capture timers from swap 6000 to 2700 for
short normal-start instrumented comparisons, then restored their thresholds.
Depth conversion was second to indexed draws in measured replay self time.
Non-scaling surface-copy plans now sort validated pixel mappings by destination
and merge adjacent source/destination spans into bulk memcpy runs. Only copied
pixels are included; destination padding retains its original bytes. Staged
source semantics preserve overlap behavior. Scaling copies keep their path.
Matched swaps 2800–3650: baseline median 22.9 FPS, bulk runs 24.0 FPS (7 FPS
reports each). Depth median cost per call fell 1.211 to 0.697 ms (~42%).
Ranges overlap and these short dialogue/camera windows do not prove stable
Plaza walking performance. Follow-up staging-buffer reuse measured 21.85 FPS
and 0.724 ms/call, so that addition was reverted. Native runner rebuilt with
only the bulk-plan optimization retained. Final selected runtime, surface-copy,
depth-view, async and pacing tests pass. Persistent cache preserved.
Logs: /private/tmp/colorsplash-{stage-profile,depth-runs,depth-stage}.log.
Stable 30 FPS remains unmet. Largest remaining capture-stage timings include
texture content signatures (~134 ms/2s) and snapshot finalization (~129 ms/2s).

### Texture-signature and snapshot allocation comparison, 2026-11-29

Texture signatures now select a contiguous source once, calling the existing
contiguous hashing implementation directly; split-page input retains its path.
The same bytes, sampling positions and hash algorithm are preserved. Existing
texture signature tests cover split/contiguous equivalence and sampled mutation.
Also tested a default-initializing allocator for snapshot bytes to avoid zeroing
immediately before capture. Partial capture zeros were preserved and tests
passed, but finalization cost increased, so that allocator was fully removed.
Normal paced startup, warm persistent cache, instrumented swaps 2800–3650:
previous depth-copy build median signature cost 14.33 us/check, combined trial
10.40, signature-only 10.85 (~24% reduction). Snapshot finalization 4.45 us/draw
baseline, 4.99 with allocator, 4.48 after removal. Whole-scene FPS medians were
24.0 / 23.3 / 22.45, so this pair does not demonstrate an FPS gain; do not call
it a stable-30 fix. Host/scene variability remains a limitation. Final native
binary retains only hashing specialization and all previous accepted fixes.
Diagnostic timer thresholds restored; persistent shader cache retained.
Logs /private/tmp/colorsplash-{memory-optimized,signature-only}.log.

### Used vertex-buffer capture, 2026-11-29

Added opt-in NWIIU_CAPTURE_VTX_RANGE=1. Guest capture parses fetch inputs with
the same semantic filter as translation, caches parsed layouts with exact
program/register revalidation, computes used indices and captures stream_span
ranges including interleaved signature bytes. Preserves full capture on
unsupported layouts, extreme/empty ranges and vertex diagnostics. First-buffer
stride 8/32 is retained in full for the software renderer fallback. Indices,
uniforms, shader data and textures retain existing capture behavior.
New regression tests capture used stream spans, mutate live memory, verify
attribute/interleaved hashes and assert no live fallback for stride 0/16/32.
Both async tests and draw-preparation tests pass. Normal paced startup with
warm persistent cache, matched swaps 2800–3650, seven FPS samples per run:
baseline median 22.6 FPS vs narrowed 23.0, snapshot traffic 27.23 vs 25.94
MB/frame (~4.8% reduction). Difference is too small to establish a whole-game
FPS gain from one pair. Capture misses remain constant after scene loading in
both runs. Keep opt-in; launcher defaults were not changed. No complete Plaza
walk validation. Logs /private/tmp/colorsplash-vtx-{baseline,capture}.log.

### Shared shader capture experiment, 2026-11-29

Added opt-in NWIIU_SHARED_SHADER_CAPTURE=1. Shader descriptor/program captures
share immutable block-aligned snapshots after exact byte comparison each use.
Cache is guest-thread only, bounded to 128 entries / 16 MiB; queued draws retain
references across rewrites/eviction. Local snapshots take priority, including
mixed local/shared bulk reads. Unmapped/partial source ranges fall back to
ordinary capture. Constant descriptors/programs only; uniforms remain local.
Tests cover unchanged reuse, same-address rewrite, cross-block reads, local
precedence, mixed spans, unmapped fallback and eviction lifetime, in both
async test variants. Final native build and selected tests pass.
Normal-start warm-cache pair, both with used-vertex capture enabled, matched
swaps 2800–3650, seven FPS samples each: prior 23.0 FPS vs shared 22.7 FPS.
Newly copied snapshot MB/frame 25.94 vs 23.42 (~9.7% reduction). This excludes
shared-content validation reads and first shared-cache allocations. No
demonstrated FPS gain. Capture misses stop growing after scene loading.
Keep opt-in; launcher defaults unchanged. Stable 30 FPS remains unmet.
Log /private/tmp/colorsplash-shared-shader.log, env inherited from
/private/tmp/colorsplash-shared-shader.py. Persistent shader cache retained.


### Texture validation investigation, 2026-11-29

Continued in the Downloads playtest checkout on `wiiu/pm-handoff-2026-11-28`.
Do not resume the older movie-only task from the historical sections above.
Native scalar stores in `memory.h` write directly through flat/fast mappings;
`mark_written` only establishes page residency, not a generation counter.
Atomic compare-exchange, bulk writes, writable checked spans, HLE/DMA copies
and external host writes also need coverage before dirty tracking can safely
skip content validation. GX2 range invalidation alone is not sufficient.
No guest-memory store path, ABI, scheduler or generator was changed.

An opt-in `NWIIU_TEX_SAMPLE_CACHE=1` experiment instead compares every word and
trailing byte used by the existing signature before reusing its hash. It uses
the existing validated contiguous `visit_bytes` path; split-page input retains
the existing hash path. The cache is guest-thread owned and bounded to 128
textures / at most 8 MiB sample storage. Size changes or different samples
recompute the original hash. Existing once-per-swap and same-swap invalidate
rules are preserved. This retains sampled coverage; it does not upgrade the
existing sampled signature into full-image validation.

Focused tests cover size changes, repeated use, first/strided/final sample and
tail writes, unsampled-byte compatibility, and forced revalidation in the same
swap. The texture-signature, async-render, lookup-cache and draw-preparation
tests pass; the native target builds. The isolated 1 MiB unchanged-sample
benchmark preserves the reference hash and is faster, but does not establish
whole-game improvement. Raw benchmark helper/results are under
`/private/tmp/colorsplash-sample-cache-bench*`.

A matched normal-start pair is being recorded by
`/private/tmp/colorsplash-texture-validation-pair.py`. Both runs use cooperative
scheduling, Metal, async rendering, explicit 30 FPS cap, persistent warm shader
cache, small snapshots, surface/depth copy options, fast signatures and lazy
scan copies. Vertex-range and shared-shader capture experiments are off. The
input script ends all presses at swap 6100; both stop at 7400, capture swap
7200, and sample host stacks after swap 7100. Compare windows after 6500 and
before 7100 only after inspecting the scene captures. Logs, environment JSON,
CPU samples and frames are `/private/tmp/colorsplash-texture-{reference,sample-cache}*`.
The 440-second watchdog terminates and then kills/reaps if needed. Keep the
new experiment disabled by default until the comparison is evaluated.


The user requested shorter testing, so the extended pair was stopped. The
reference reached its planned swap-7400 exit with zero missing imports. The
candidate was deliberately terminated around startup swap 127; no candidate
scene comparison or gameplay FPS gain is established. No game remains running.
The reference's 15 capture windows at swaps 6500–7100 contain 128,663 checks
and 378,422 draws: 11.47 microseconds/check, or about 2.39 ms per 612-draw frame.
These are instrumented wall durations, not pure CPU or an additive frame budget.
The available FRAME_DUMP BMPs show movie imagery rather than the intended
swap-7200 gameplay capture, so scene identity remains unverified. Do not label
this a confirmed stationary Plaza benchmark. The reference host sample is
preserved, but no matching candidate sample exists.

Future verification should use short targeted tests and bounded comparisons
rather than repeating full startup-to-Plaza runs. Keep the texture sample cache
opt-in; there is only correctness/microbenchmark evidence so far. The remaining
baseline/profile outputs and summary are under `/private/tmp/colorsplash-texture-*`.


### Snapshot metadata allocation reduction, 2026-11-29

Used the existing host profile; no additional game boot. Snapshot finalization
was a measured replay/capture cost. It allocated a second block-number vector
and copied successful entries into it. It now compacts the request vector in
place and transfers ownership to `pages`. Runs after omitted mapping holes use
`memmove` because source and destination metadata may overlap. Bytes, sorting,
partial-block padding and live fallback behavior remain unchanged. Small-block
interval collection also reserves 32 entries at its first nonempty request,
avoiding repeated tiny vector growth during ordinary draw capture. Empty
commands allocate no interval storage. This is separate from the previously
reverted completed-command pool and uninitialized snapshot-byte allocator.

Seven alternating isolated runs, 4,000 fresh snapshots each, fast guest memory:

| Workload | Block size | Before median ms | After median ms |
| --- | --- | --- | --- |
| Three scattered ranges | 256 B | 4.554 | 4.274 |
| 48 overlapping requests | 256 B | 6.528 | 6.034 |
| Two broad ranges | 256 B | 24.181 | 23.560 |
| Three scattered ranges | 4 KiB | 5.077 | 4.894 |
| 48 overlapping requests | 4 KiB | 11.861 | 11.498 |
| Two broad ranges | 4 KiB | 22.681 | 22.099 |

Checksums and captured sizes match for all runs. Improvements are operation
measurements, not whole-game FPS. New regressions exercise overlapping metadata
compaction after a mapping hole and empty snapshot reuse, for both block sizes.
Existing snapshot tests check captured bytes, partial maps, rebind lifetime,
shared captures and the guest address-space boundary. Benchmark helpers and
results remain outside Git at `/private/tmp/colorsplash-block-list-*`.
No remote checks, commits or pushes. Keep future checks short per user request.

Final validation: native target builds; snapshot/lookup/signature tests pass,
including both snapshot tests rerun with fast guest memory. Diff whitespace
check passes. No game was launched for this follow-up.


### Display-list replay investigation and GX2 word reads, 2026-11-29

Investigated replay setup, payload staging, nested replay, uniforms and texture
bindings using existing CPU/DL profiles and short actual HLE replay benchmarks.
Precomputed offsets/argument routing and exact comparison before payload copies
showed no worthwhile uniform-replay benefit. Those experiments were removed,
including their fields and gates. Existing payload copying/ownership, arena
allocation, nesting and command-prefix semantics are unchanged.

Retained two improvements in `gx2_runtime.cpp`:

- `read_be32` tries the existing big-endian GuestMemory word API, avoiding four
  byte accesses for ordinary buffers. It falls back to the original four byte
  reads on GuestFault. This fallback is necessary: the existing stack-argument
  regression spans contiguous read-only mappings accepted by byte accesses but
  rejected by the word API. A first attempt without fallback failed that test;
  the final code preserves its behavior and original byte fault location.
- `set_uniform_registers` retains its full range validation, then borrows a
  checked contiguous read span when available and decodes its big-endian words
  directly. This removes per-word mapping dispatch and permits vectorization.
  Sparse/callback-backed memory retains the checked scalar path. There are no
  guest pointers retained beyond the synchronous upload and no cache to stale.

Five alternating actual HLE replay benchmarks, fast guest memory, 10,000 list
calls with 64 commands each, final medians:

| Workload | Before ms | Final ms |
| --- | --- | --- |
| Texture descriptor bindings | 12.559 | 12.349 |
| 256-word uniform updates | 310.202 | 30.389 |

Checksums match. Uniform-heavy replay is about 90% cheaper in this operation
benchmark; this is not whole-game FPS or a representative frame-time saving.
Original-byte-helper baseline binary, benchmark source and results are under
`/private/tmp/colorsplash-replay-*`. No game boot or full-scene comparison was
run. Real frame impact depends on uniform traffic; indexed draw capture remains
the larger workload in prior game profiles.

A new regression covers unaligned uniforms across a page boundary, bit-exact
values, and invalid input faulting before any partial register update. All nine
focused memory/GX2 runtime, surface/depth-copy, scan, uniform, state and format
checks pass in about one second, plus GX2 runtime with fast memory. The existing
stack-mapping regression passes with the fallback. The broad `memory_fast_test`
was manually stopped after 49 seconds to honor the short-test request; no result
is claimed for it. Future CTest invocations use a 15-second per-test limit.
Native runner rebuilt successfully; whitespace diff check passes. No remote
access, commit or push. All pre-existing uncommitted changes are preserved.
Next measure accumulated changes during a short confirmed gameplay window;
do not infer an FPS gain from these operation benchmarks.


### Short FPS run after GX2 word/uniform optimization, 2026-11-29

User requested an actual run with prior benchmark settings. Used the previous
cooperative `colorsplash-vtx-baseline.py` environment, warm persistent shader
cache, explicit 30 FPS cap, unchanged scripted input and 120-second watchdog.
Vertex-range, shared-shader and texture-sample caches remain off. Log/script/env:
`/private/tmp/colorsplash-gx2-word-fps*`. All 139 prewarm entries built, none failed.
Movie windows held 30 FPS. Common early rendered-scene window swaps 2800–3150:
current samples 23.6/24.0/23.8 FPS (median 23.8), prior baseline 21.9/23.6/22.6
(median 22.6). This is about 5% higher, but only three reports per run and an
historical baseline; scene progression, shader warmth and host conditions can
vary. It does not isolate the uniform fix or prove a steady gameplay gain.
Guest time ratio stayed 1.000. Zero missing imports and no logged guest fault.
The watchdog deliberately ended the run; the wrapper returned 0 and the game
process is confirmed stopped. This is not a full Plaza walk validation.
One composited frame was captured at swap 2800, but image viewing returned a
tool output-limit error; no new visual scene confirmation is claimed. Capture:
`/private/tmp/colorsplash-gx2-word-fps-frames/present_2800.bmp` (PNG conversion
`/private/tmp/colorsplash-gx2-word-scene.png`). Stable 30 FPS remains unmet.


### Borrow contiguous draw decode inputs, 2026-11-29

Existing profiles show indexed draw preparation and copies on the render thread.
`read_indices` and uncached `decode_vertices` previously always copied their input
into scratch even if RenderMemory already exposed the same captured contiguous
bytes. They now borrow a bounded span for synchronous decoding through the same
BulkView implementation. No pointer is retained. Missing/mixed snapshot spans,
unsupported memory, faults, wrapping ranges and oversize requests keep the
existing bulk-copy or scalar path. Caps and decoding coverage are unchanged.
This does not enable narrower capture or any of the opt-in caches.

New tests cover unaligned indices, all index endian families, offset wrapping,
vertex equivalence, unavailable spans retaining bulk copy and range guards.
Existing format, malformed-input and snapshot lifetime checks remain. Draw and
snapshot tests pass both normally and with fast guest memory (three each), and
the native runner rebuilds. Five alternating isolated trials, 3,000 decodes per
case: 16,384-index median 44.856 ms copied / 43.078 borrowed; 4,096-vertex median
16.621 / 13.765 ms. Checksums match. These are operation costs, not FPS claims.
Evidence: `/private/tmp/colorsplash-borrow-decode-bench.cpp` and
`/private/tmp/colorsplash-borrow-decode-results.log`. A 120-second matching game
run uses `/private/tmp/colorsplash-borrow-decode-fps.py`; settings match the prior
23.8-FPS run, with redundant single-frame dumping removed. Results follow below.

Borrowed-decode run ended at the watchdog without faults, but early rendered
samples were 23.5/21.8/22.2 FPS versus 23.6/24.0/23.8 previously. No confirmed
scene match, so this is not proof of a regression; the decode changes and their
new tests were nevertheless removed conservatively. Native target is being
rebuilt to the prior implementation. The user noticed the long initial title
wait and requested earlier input so more of each short run reaches gameplay.
User then specified 15 seconds: future scripts should press first A at swap 450
(~15 seconds), rather than 950
(~32 seconds); this timing change requires a new baseline. Preserve normal
paced startup and shader cache. Do not compare new swap windows to the old ones.


### Earlier title input and cache control, 2026-11-29

User asked for the first A press around 15 seconds and for continued optimization
while runs proceed. A single guest-swap-450 press did not reliably leave the
title by the window's swap 1000. Window/present counters and VPAD's GX2 swap
counter differ; swap scheduling is not an exact wall-clock timer. The revised
external pad script retries A for 8 swaps every 30 guest swaps from 450 through
1080, then retains the prior dialogue/walking sequence. PAD_TRACE confirms held
A at 450, 480, 510, etc., and movie playback now begins earlier. Input file:
`/private/tmp/colorsplash-early-title.pad`. Runtime/default user controls unchanged.

Matched 120-second runs with these retries and PAD_TRACE compare the existing
opt-in texture sample cache against disabled control. Post-movie window
present swaps 2700–3300: control samples 24.0/22.3/23.6/21.3/22.8 (median 22.8),
cache 24.0/21.7/19.9/23.0/23.6 (median 23.0). No convincing FPS benefit; keep
`NWIIU_TEX_SAMPLE_CACHE` disabled. Scene confirmation remains limited and no
stable 30 FPS or full walk is demonstrated. Input timing differs from the
historical 23.8 run, so these cannot establish a code regression or speedup.
Logs/scripts/env: `/private/tmp/colorsplash-texture-{control,cache}-fps*`.

Next control changes only HOST_THREADS from 0 to 3 (the official launcher
setting), using `/private/tmp/colorsplash-host3-fps.py`. Do not attribute any
resulting difference to code edits. The borrowed draw decode experiment remains
removed; its negative game comparison was documented above. No new source
optimization was retained in this continuation, and no remote operation occurred.


The HOST_THREADS=3 run completed its deliberate watchdog cutoff. Post-movie
present swaps 2700–3300 samples: 23.6/23.6/23.0/24.0/23.6, median 23.6 FPS,
versus cooperative control median 22.8. This short historical pair suggests a
small gain, not stable 30 FPS; scene/counter offsets differ with threading.
Guest time stayed 1.000, with zero missing imports and no logged guest fault.
All test game processes are confirmed stopped. Keep the normal launcher's three
threads; leave the inconclusive capture/sample-cache experiments disabled.
Further progress needs fresh post-movie CPU/frame-stage attribution in this
three-thread configuration. Capture that during the next useful playtest rather
than adding another full startup solely for a short sample. This continuation
added no retained runtime code changes beyond the earlier validated uniform fix;
unhelpful borrowed decoding was reverted and all pre-existing work preserved.


### Fresh three-thread post-movie CPU sample, 2026-11-29

One bounded normal-start run, same warm-cache three-thread settings and title
retries. At presented swap 3000, captured three seconds with macOS sample.
The 480-pixel scene capture was inspected: Port Prisma dock dialogue with Peach,
Mario and Toad, text "We...have come to the right place, haven't we? Port Prisma?".
This is confirmed rendered post-movie dialogue, not a full free-movement walk.
The run ended normally at EXIT-SWAP 3500 with zero missing imports; no game
process remains. No runtime edits or compilation occurred in this step.

Evidence: `/private/tmp/colorsplash-host3-profile.py`, `*-env.json`, `.log`,
`-cpu.txt`, and `-scene.jpg` / `-frames/present_3000.bmp`.
Do not overwrite these when following up. The sample has 1149 observations per
principal thread. Main async_service has a 629-observation wait branch and a
475-observation execution branch: presentation is not continuously GPU/render
thread busy. One guest worker has a 1062-observation run branch containing
substantial native/executor work and HLE GX2 replay (279 inclusive observations,
166 nested replay). Within that branch snapshot finalization/copying and texture
signatures remain visible. Another worker has substantial HLE-lock/scheduler
contention; a third is largely waiting. Top-of-stack collapsed entries include
memmove 268, SpinThenBlockMutex::lock 151, Executor::run_slice 144, RenderMemory
lookup 72, texture signatures 56, select_for_core 53, yield_would_switch 46.
These counts overlap across branches/threads and must not be added into a
frame budget or interpreted as recoverable time. FPS during sampling includes
profiler overhead and must not be advertised as a new performance comparison.

Source review: host HLE gate spins then yields; parking control was already
rejected after black-screen comparisons, so keep it off. select_for_core checks
pinned-thread availability during candidate selection, and yield_would_switch
scans ready priorities. Preserve strict priority, affinity and pinning in any
future optimization. Lock waits alone do not prove lock implementation is the
root cause: long graphics replay/capture under the shared gate can cause them.
The async render consumer also waits when no command is queued. Next useful
work is attribute shared-gate hold time to specific HLE calls and scheduler
selection separately, using bounded in-process timers, before changing global
scheduling or adding another unproven copy/cache optimization. Stable 30 FPS
remains unmet. No GitHub check, commit or push was performed.


### HLE ownership attribution and equal-size color copies, 2026-11-29

Added opt-in `NWIIU_HLE_TIME_PROFILE` / `NWIIU_HLE_TIME_START_MS`. Instrumentation
is confined to executor.cpp, machine_host_threads.cpp and new helper
`runtime/hle_time_profile.h`; no executor/public ABI or generated shards changed.
The shared gate's lock/unlock/try-lock paths maintain a thread-local ownership
clock. Import scopes measure entry wait, handler wall time, and ownership-clock
delta, excluding deliberate gate releases such as sleep_host_until. Reporting
is after unlock, per host worker (the printed guest thread is the last caller),
bounded to 32 top-12 reports at two-second intervals. Worker collection starts
at its first profiled call, then honors the configured delay. Enabled clocks and
reporting perturb throughput: never treat diagnostic-run FPS as an acceptance
measurement or sum nested/overlapping sample branches into a frame budget.

Executor/machine/host-sleep tests pass normally, and executor/host-sleep tests
pass with profiling enabled. A real run with delay 70 seconds reached post-movie
rendering and stopped at its bounded watchdog. Evidence:
`/private/tmp/colorsplash-hle-timing*`. Reported rows associated with presented
swaps 2700–3700 show substantial GX2DirectCallDisplayList ownership (~8.9 s
across ~40 s of reported worker windows), plus CopySurface (~2.1 s), EndDisplayList
(~1.4 s across ~80 s of multi-worker windows), CopyColorBufferToScanBuffer (~1 s).
There are also ~54 million OSYieldThread calls across ~80 s of reported worker
windows, ~1.9 s holding and ~10.2 s waiting. These are sums of reported top rows,
not complete per-frame budgets. Millions of calls are consistent with the fresh
sample's lock contention, but waiting time alone does not prove a lock bug.

Tested a default-off 25-us host pause for no-op yields, with the HLE gate released
and the current guest context retained; it activated only after 70 seconds.
Scheduler/host contention/sleep regressions passed. The actual game median at
present swaps 2700–3300 was 20.7 FPS, below the earlier 23.6 baseline. Removed the
entire pause implementation afterward; no pause flag remains in runtime code.
Do not restore it based only on the polling count. Raw scripts/logs remain under
`/private/tmp/colorsplash-yield-pause-fps*`.

CopySurface falls back to CPU staging in async mode, making it a measurable gate
holder. Equal-size color copies were using the scaled table's per-pixel copy
loop even though coordinates are unchanged. They now use the existing sorted,
coalesced runs already validated for depth copies; resized color copies keep
their former offset loop. Staged source/destination ownership remains intact.
No pixels, padding or invalidation checks are skipped. Existing surface tests
verify linear/micro/macro layouts, 16/32-bit formats, rewritten source pixels,
and layout changes into scaled copies; all three runtime/table/depth variants
pass. Native build succeeds.

Three alternating warm 720p-copy trials, 100 copies each, same current sources
except the coalescing condition (baseline compiled as a temporary replacement
object): linear equal-size 56.740 -> 42.410 ms; tiled equal-size 53.175 -> 43.284;
resized control 54.196 -> 57.142. Matching checksums; resized control is unchanged
algorithmically and its timing variation is not a speedup. Helpers/results:
`/private/tmp/colorsplash-copy-plan-*`. Initial benchmark used unsupported tile
mode 0 and aborted; fixed harness to valid linear-special mode 16 before these
measurements. Game validation now runs with clocks/pause disabled via
`/private/tmp/colorsplash-color-copy-fps.py`; results follow below.

Final color-copy game result, presented swaps 2700–3300: {'fps': [23.9, 24.3, 22.6, 24.0], 'median': 23.95} versus earlier {'fps': [23.6, 23.6, 23.0, 24.0, 23.6], 'median': 23.6}. Short historical comparison only: no claim of stable 30 FPS or isolated causality. No logged guest fault, zero missing imports, paced guest time remains 1.000; watchdog deliberately ended the run and process is stopped. Retain the validated equal-size copy optimization; no extra cache or yield pause enabled. New HLE timers remain opt-in. Further work should focus on graphics replay/capture within GX2DirectCallDisplayList and copying; the lock-wait totals are symptoms as well as possible overhead.


### Manual full gameplay report and transition fault, 2026-11-29 18:30–18:36

User playtest ran the latest native binary with three host threads, keyboard
input (no script/automatic presses), 30 FPS cap, persistent shader cache and the
same small-snapshot/surface-copy/depth-view settings as benchmarks. No watchdog
or practical instruction limit was active. Metadata/log:
`/private/tmp/colorsplash-current-manual.json` and
`/private/tmp/colorsplash-manual-20261129-183044.{json,log}`. Preserve these.

User reported: small audio glitches at first A; severe slowdown/audio glitches
in Mario and Peach introduction animations; stationary initial scene ~22–25 FPS;
less demanding areas approach/reach 30; next scene exits ~2 seconds into loading.
Screenshots confirm Mario card 18.5 FPS at swap 4350 and 15.7 at 4366; later
actual movement/interactions show 28.5 at 6359, 28.6 at 6568 and 30 at 6792.
Files are the five Desktop screenshots at 18:33:27/28 and 18:34:57/18:35:04/13.
This is now user-confirmed free movement and interaction, beyond automated dock
dialogue tests. It is still not a complete-area/transition stability validation.

The log confirms sustained intro slowdown (~15 FPS PACE windows near 4366, also
FPS 12.3 at 4559 and 15.4 at 5334). No SHADER-LIVE entries occur at the first
Mario intro window, so shader compilation alone does not explain it. Audio
production/queue tracing was not enabled: audio causes remain unverified.
The later new-scene transition does compile new shaders/pipelines (one 403-ms
pipeline), with 38 stalls totaling 2990 ms across the run. Preserve the cache;
this explains part of transition stutter, not the fatal exit or all intro lows.

The actual exit is a structured guest fault, not a macOS crash or harness cutoff:
`GX2 display list replay arena exhausted`, at PC C0004EB8, LR 02363AA0,
address 5FFBF650, required 413744 bytes (~404 KiB), near presented swap 8520.
Allocator logged 27921 lists and 8345 free blocks. Zero missing imports. The
arena is the runtime's private 256 MiB range [50000000,60000000). Existing GC
retires old lists after 120 swaps and merges/splits free blocks, but was not
sufficient for this transition. Free-block count alone cannot distinguish
fragmentation from live-capacity pressure. Do not claim corrupt dump or system
RAM exhaustion, lower the retirement age blindly, or discard potentially live
lists as a fix. Bound descriptors/queued snapshots may outlive an individual call.

Added failure-only accounting before the existing throw: live capacity, host
payload bytes, total/largest free block, bump remainder, resident-list count,
oldest resident age and guest swap. Excludes the current list's retired old
allocation, whose map entry is replaced only on successful commit. This has no
normal-frame accounting cost and does not fix the allocator. Three GX2 runtime/
table/depth regression variants pass; native binary rebuilt with the diagnostic.
No new game launch was performed. No remote checks, commits or pushes.

Priority now: (1) reproduce/resolve arena exhaustion at the next area transition;
(2) profile the character-card animation windows and correlate audio production;
(3) continue scene-specific FPS work and first-A audio. Keep user-reported audio
separate from verified timing evidence until instrumented. All processes stopped.


### Deferred display-list replay reservations, 2026-11-29

Implemented a candidate for the manual next-area arena fault. Previously
GX2EndDisplayList reserved guest replay capacity for every recorded payload,
although captured command bytes already exist in host vectors and the guest
reservation is only populated when replayed. Recording many distinct lists in
one swap can exhaust 256 MiB before any draw. Move the existing allocator to
reserve_display_list_replay, called before replay. End computes/validates payload
size once, preserves existing reservations for re-recorded lists, and defers
new reservations until first use. Existing splitting and shrink-tail release
remain. Stale recorded lists now expire periodically using the same 120-swap
age rule, including never-replayed records that have no arena block; if the
arena fills first, the same expiry runs before free-block coalescing. This
prevents deferred records from accumulating indefinitely in host memory. Fault
diagnostics and captured-byte ownership remain in place. No arena expansion or
more aggressive age threshold was introduced.

A new regression records 257 distinct 1-MiB payloads without a swap, rewrites
the original guest input, and replays the first list from captured bytes.
Against the previous allocator this fails at End with 255 MiB live, zero free
blocks and a 1-MiB request. With deferred reservation it passes, including the
captured-byte assertion. Existing replay reuse, shrink, independent payload,
nested-list and uniform checks also pass in the three GX2 test variants.
The native target rebuilt. Baseline reproduction helper/object/executable and
build logs are outside Git under /private/tmp/colorsplash-arena-*.

This fixes a reproduced premature-reservation exhaustion path. The actual
manual swap-8520 transition has NOT been replayed yet; it is not proven fixed.
If all lists at that transition are actually replayed, resident fragmentation
or pressure may still exhaust the arena. Failure accounting remains enabled on
that path. Next: repeat the same manual movement/interaction and cross the next
area, inspect the resulting log, and only then mark the transition resolved.
No further game boot or GitHub publication in this follow-up.


### Deferred-arena manual retest: fragmentation confirmed, 2026-11-29

Manual run /private/tmp/colorsplash-arena-manual-20261129-190801.log used the
rebuilt deferred-reservation allocator, three host threads and prior manual
settings plus NWIIU_DL_ARENA_STATS. User reports improved first dialogue
24–25 FPS, subsequent 26–29 and 30 in light/cached areas (right pier); this is
observational evidence, not a matched performance comparison. User reached
roughly ten seconds into the next cutscene before exiting. Log also contains
later cutscene windows at 15–20 FPS and eight shader stalls totaling 1220 ms.

The transition remains broken: at guest swap 7147, required=375904 bytes,
live=178102832, free=90150480, largest_free=300320, bump_remaining=178048,
resident=33923, oldest_age=120, lists=34338, free_blocks=17036. Thus this failure
is external fragmentation: about 86 MiB is free in aggregate, but neither the
largest merged hole nor the arena tail can satisfy a ~367-KiB allocation.
STOP guest_fault: GX2 display list GX2CallDisplayList: GX2 display list replay
arena exhausted, PC C0004E98, LR 02384C9C. Zero missing HLE imports.
Swap numbers differ with manual pacing/actions; do not infer earlier/later
scene progress merely by comparing 7147 to the previous run's 8520.

Deferred reservations fix the demonstrated never-replayed-list pressure path,
but do NOT fix this actual transition. Next investigate a fragmentation-safe
allocation strategy or relocation with explicit handling of bound descriptor
addresses, nested active replay lists and pending async captures. Do not simply
compact live bytes without updating all references, lower the retirement age,
or present the previous candidate as a confirmed crash fix.

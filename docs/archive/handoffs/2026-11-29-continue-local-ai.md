> Archived continuation checkpoint dated 2026-11-29. Process IDs, branch state and priorities below are historical; read [the current handoff](../../handoffs/current.md).

# Local AI continuation checkpoint — 2026-11-29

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

The earlier checkpoint below is historical where superseded above.

## Task and user constraints

Continue Paper Mario: Color Splash native macOS gameplay performance work in
the local Paper Mario: Color Splash playtest checkout.
Read `AGENTS.md`, this note, `TODO.md`, `docs/archive/handoffs/2026-11-30-rendering-history.md` and
`docs/investigations/2026-11-30-fragmentation.md`. Preserve **all uncommitted changes**. Branch:
`wiiu/pm-handoff-2026-11-28`, locally ahead by two existing commits.

Priority: stable 30 gameplay FPS first; movie scenes second; silhouettes and
other rendering problems third. Do substantial work blocks, not repeated small
status/final replies. Keep meaningful updates brief. Do not fetch, commit, push
or change GitHub without a new explicit request. Do not commit/upload game files,
keys, generated game code, builds, frame captures or raw traces. No new commits
or remote operations were made in this work block.

User requested wrapping up because of the 5-hour usage limit and transferring to
another local AI. Stop the old comparison wrapper before continuing (done).

## Live state at handoff

- Game PID **58818**, left running in the fountain scene with keyboard controls,
  muted via `SDL_AUDIO_DRIVER=dummy`, no macro or automatic exit cutoff.
- Current configuration/process/log: `/private/tmp/colorsplash-current-manual.json`.
- Log: `/private/tmp/colorsplash-capture-block-manual-20261129-231956.log`.
- Live experiment file: `/private/tmp/colorsplash-capture-experiment.mode`.
  It has been restored to **`baseline`**. Confirm file contents and process before
  using them; /private/tmp files can disappear. Game focus may be lost while the
  user reads this chat. Do not treat tabbed-out lows as regressions.
- Comparison Python PID 59084 was deliberately interrupted with SIGINT. Its
  finally block restored baseline. Exit 130/KeyboardInterrupt is the wrapper's
  intentional handoff interruption, not a game crash.
- The native executable is `build/color-splash/paper-mario-color-splash-native`.
  Game dump: the user-provided Paper Mario: Color Splash game dump directory.
- No logged guest fault, index-capture failure or arena exhaustion at wrap-up.

## What the previous work achieved

1. `NWIIU_DL_INDEX_SCRATCH=1` (default off) stages replay indices in 16 MiB inside
   the existing mapped arena. Nested replays get separate ranges; oversized or
   unavailable scratch and synchronous main-thread dispatch use persistent
   fallback. Descriptors retain persistent reservations. Async indexed draws
   require a complete immutable capture. Native/tests pass. The user manually
   passed the previously crashing next-scene transition. Longer stability and
   remaining descriptor fragmentation are not proven fixed.
2. Shader descriptor/program reads now borrow contiguous captured spans for
   hashing/fingerprints, keeping scalar fallback and identical hash inputs.
   Equivalence/boundary/fault tests and native build pass. Microbenchmarks
   improve, but focused fountain gameplay remained about 15 FPS. No material
   whole-game FPS gain is established.
3. Focus matters. The earlier baseline dialogue/idle samples were tabbed out.
   A separate focused sample exists; sampler overhead itself causes temporary
   dips, so FPS windows must be recorded before/after sampling, never during it.

## This block's measured result: copy traffic breakdown

Added `SnapshotTraffic` in `async_render.h` and request tagging in the renderer.
It measures actual finalized local snapshot blocks, not sums of overlapping raw
requests. Cross-class overlap and unclassified blocks have separate counters.
In the latest 256-draw fountain sample, copied total was **13,961,216 bytes**:

| Class | Exclusive copied bytes | Share |
| --- | ---: | ---: |
| Vertex buffers | 6,897,920 | 49.41% |
| Uniform blocks | 2,176,768 | 15.59% |
| Descriptors | 2,139,392 | 15.32% |
| Shader objects/programs | 1,248,256 | 8.94% |
| Samplers | 860,416 | 6.16% |
| Indices | 638,464 | 4.57% |
| Texture pixels | 0 | 0% |

Overlap and unknown were zero; exclusive classes sum exactly to copied bytes.
Raw `requested` counters include duplicates and are not copied traffic.
This identifies **vertex buffers**, not shaders, as the largest copying target.

## Live controlled shader-reuse experiment

`NWIIU_CAPTURE_EXPERIMENT_FILE` is opt-in. The first word of the file is read
once per guest swap. Supported modes in the **running build** are ONLY:

- `baseline`: original capture, unless the independent old
  `NWIIU_SHARED_SHADER_CAPTURE` launch flag was set (it was NOT set here).
- `measure`: samples 256 draws, every 61st draw, prints `CAPTURE-BYTES` and seven
  `CAPTURE-CLASS` lines. Exclude this phase from FPS comparisons.
- `shader-reuse`: existing exact-validated immutable shared shader captures.

Unknown/missing mode selects baseline. Replace the mode file atomically. Queued
commands keep their immutable data across mode changes. Mode transitions log
cache hits, misses, newly copied bytes and comparison ranges. `compared` is the
size offered to memcmp, not hardware-measured memory bandwidth.
`CAPTURE-FOCUS` logs actual SDL input-focus transitions while the controller is
enabled. Timing profilers are OFF for this live comparison.

One valid focused 20-second window of each mode completed before handoff:

| Mode | Median flips/sec | Range | Samples | Reported snapshot MB/sec |
| --- | ---: | --- | ---: | --- |
| Baseline | 14.985 | 14.56–15.41 | 20 | about 1,136–1,151 |
| Shader reuse | 14.97 | 13.71–15.05 | 20 | about 1,024–1,043 |

Draw traffic was approximately 1,451 draws/swap in both. Both valid windows had
no focus loss or button presses, and guest pacing stayed 1.000x. A shader-reuse
window affected by focus loss was discarded and retried. An earlier rejected
baseline window is saved separately. The planned five-window sequence was
interrupted at user request, so this is one pair, not a completed multi-cycle
experiment. **Less newly copied shader storage did not improve FPS in this pair.**
Do not enable shader reuse globally or claim a gameplay speedup from it.

At reuse exit, cumulative counters were 7,003,716 hits, 2,648,022 misses,
7,409,149,440 compared-range bytes and 1,008,997,376 newly cached bytes. These
include warmup and an interrupted attempt, not just the valid 20-second window.

## Evidence and helper locations (outside Git)

- `/private/tmp/colorsplash-capture-block-results-20261129.json`: partial result,
  marked `stopped_for_handoff`, `complete=false`, with the two valid phases,
  discarded phase and mode-transition counters.
- `/private/tmp/colorsplash-capture-block-compare.py`: automated control/analysis
  helper; waits for focus, measures traffic, warms each mode for 12 seconds,
  then records 20-second windows. Retries interrupted windows up to three times;
  finally restores baseline. It originally had a class-parser evaluation-order
  bug; that was fixed. Current script is usable but rerunning it starts a fresh
  sequence and overwrites its results path—preserve the old JSON first.
- `/private/tmp/colorsplash-capture-block-discarded-window-20261129.json`.
- `/private/tmp/colorsplash-capture-block-frames/present_<swap>.bmp`: sparse game
  frames (every 1,000 swaps between 6,000 and 20,000) for scene/camera checks.
- `/private/tmp/colorsplash-capture-experiment-{native,tests}-build.log`.
- Prior focused samples and shader-span measurements are listed in the main
  rendering handoff. No direct GPU execution timestamps were collected.

## Validation and current source changes

Native build passed. `async_render_test`, `async_render_lookup_cache_test` and
`gx2_draw_prep_test` passed. New tests cover attribution with 256/4096-byte
blocks, duplicated same-class requests, cross-class overlap, missing mappings,
unclassified blocks and exact total reconciliation. Shared-cache tests verify
unchanged reuse, same-address edits, queued immutability, local/shared
precedence, fallback, eviction lifetime and copy/validation counters.
`git diff --check` passed. Preserve the existing unrelated/failure diagnostics.

Files modified in this block: `async_render.h`, `wwhd_renderer.h`,
`async_render_test.cpp`, `docs/env.md`, plus handoff/TODO updates. Other dirty
files contain previous validated index-scratch/shader-read work: do not reset
them or apply an old patch over them.

## Recommended next substantial block

1. Confirm live PID/mode/log and preserve results. Finish more shader-reuse
   repetitions only if needed; current evidence makes it a low-priority target.
2. Investigate why vertex requests dominate: full bound buffers versus used
   ranges, repeated unchanged geometry, stale unused attribute slots. The
   existing `NWIIU_CAPTURE_VTX_RANGE=1` was tried in an earlier first-area scene
   (~4.8% fewer copied bytes, no proven FPS gain); don't present it as a new fix.
3. If justified, prototype exact-validated immutable **vertex** capture reuse
   with bounded storage, ownership preserved across queued commands, and
   fallback for unsupported/partial ranges. Reuse the shared-capture mechanism
   only after testing changes/eviction/mixed-page precedence. Do NOT skip dirty
   validation based solely on GX2Invalidate: native guest stores bypass it.
4. **Vertex reuse is NOT implemented** in the current controller. The prior AI
   considered it but made no such edits before the user's stop request. Add any
   new modes/tests before rebuilding; then one manual navigation can support
   multiple live A/B phases without repeated restarts.
5. User offered to navigate manually. Old macros stalled on dock dialogue and
   failed to reliably reach this scene. Avoid spending another block inventing
   a macro. Coordinate a single restart when a concrete candidate is built.
6. Compare stationary, same-camera focused windows with expensive timers off.
   Preserve snapshot contents and fallback behavior, report copied versus
   validated bytes separately, and make no 30-FPS claim without evidence.

The blue flickering strip in the fountain, old central coin artifact, 17–18 FPS
character-introduction dips and ~15 FPS later scene are documented separately.
Their root causes and relation to each other are unconfirmed. Continue FPS
first; do not pivot back to movie work or silhouettes.

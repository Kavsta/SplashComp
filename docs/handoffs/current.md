# Current Color Splash handoff

Updated 2026-12-02. This is the current engineering snapshot; archived reports
are listed in [the documentation index](../README.md).

For the complete integration-to-current change scope, provenance, verification
ledger and safe publishing destination, read the
[2026-12-02 publication handoff](2026-12-02-publication.md).
The integration, local work and documentation are included in this handoff
revision for Kavsta's main branch. See its Git commit for publication identity.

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

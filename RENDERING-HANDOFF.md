# Rendering investigation handoff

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

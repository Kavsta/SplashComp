# Rendering investigation handoff

Updated 2026-11-28. This note records the current Color Splash rendering and
movie-transition investigations, and where the next work should resume.

## Current focus: first controllable gameplay (2026-11-28)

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
precise CPU/GPU time breakdown. The user has paused FPS work until their
five-hour limit is available again. Resume profiling only when requested.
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

The user requested a handoff to another account. No game process remains.
Commit `c3cfc13` is published in friend draft PR #1. Four subsequent diagnostic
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

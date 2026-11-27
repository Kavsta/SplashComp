# Rendering investigation handoff

Updated 2026-11-28. This note records the current Color Splash rendering and
movie-transition investigations, and where the next work should resume.

## Latest movie-shutdown investigation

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

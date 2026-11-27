# Color Splash native handoff

Updated 2026-11-27. This records the latest controlled macOS run and the next
diagnostic for the Color Splash native build.

## Progress since taking the friend's integrated line

- The integrated source line from the friend repository is at commit
  f202a32 before the local changes in this handoff.
- The local changes carried into this handoff add guest presentation timestamps
  for VideoToolbox, distinct storage for queued movie callback arguments,
  relative content paths based on each filesystem client's working directory,
  and startup, input, audio, H.264, and callback diagnostics.
- Earlier work documented in the README reached the title screen, opening
  movie, and a controllable Port Prisma scene in a separate run.
- The latest controlled run visibly rendered the H.264 movie through the
  game's texture path. It produced 2,500 frames at 1280x720, reaching timestamp
  83.416 seconds. H264DECEnd and H264DECClose both returned success.
- The latest run reported zero missing HLE imports. The UI swap loop held about
  30 fps until the guest stopped.

## Current stop after the movie

Immediately after the final movie frames and decoder shutdown, the guest
stopped with:

- PC 0xC0004708, which the RPX import table maps to coreinit.OSLockMutex.
- LR 0x024353B4, returning to code at 0x024353B4.
- Fault address 0x00000000, width 44, read access.
- The call at 0x024353B0 in recomp_02435358 copies r31 into r3 and calls
  OSLockMutex, so the mutex argument was null.
- The same guest routine calls sndcore2.AXUserIsProtected earlier. The current
  HLE handler reports whether the runtime-wide audio_protect_depth_ is positive.
- At the last movie callback enqueue, the trace reported a pending callback
  queue depth of 1,855. This may contribute to the state at transition, but the
  trace does not yet identify which callback owns the null mutex.

This is a guest synchronization fault after the video, not a renderer crash or
a missing import. The exact reason the guest passes a null mutex is not yet
proved. Check AXUserBegin/AXUserEnd balance and whether the protection state is
being observed on the intended guest thread before changing mutex behavior.
Do not make OSLockMutex accept address zero.

## What went backwards, and what is known

Compared with the earlier controllable Port Prisma milestone, the latest
controlled run gets less far: it reaches the title and plays the opening movie,
but stops at the movie boundary before a new gameplay scene appears. That is a
real backward step in the currently demonstrated milestone, regardless of its
cause.

The available runs do not establish that the friend-branch changes caused a
code regression. The Port Prisma result came from a separate earlier run, and
the latest comparison changed movie mode and input. The run details below show
why a same-build, same-input comparison is still needed before blaming a
specific code change.

## Run differences that limit the comparison

The earlier run used direct movie presentation (NWIIU_NATIVE_MOVIE=2) and had
automatic input inherited by the app. It left the last movie image displayed
while the swap counter continued, and the guest spent time in a repeated update
loop. The “instruction budget exhausted” line there was a normal instruction
slice result; it was not a guest fault.

The controlled comparison used NWIIU_NATIVE_MOVIE=1, cleared inherited
NWIIU_AUTO_START and NWIIU_AUTO_A, removed the timed pad script, and pressed
Return once on the title screen. It completed the movie and exposed the
OSLockMutex(0) fault. It reached farther through movie decoding, but stopped
before gameplay. Neither run is a valid regression comparison against the
earlier Port Prisma run because the build and test conditions were not held
constant.

## Reproduction evidence

- The movie opened from /vol/content/movie/gojika_op.mp4.
- Final logged frame: timestamp 83,416 ms, slot 2,499.
- Decoder end and close completed before the guest fault.
- There were no missing HLE imports.
- The trace and frame screenshots remain outside the repository under
  /private/tmp. Game files, generated output, and logs are not checked in.
- The test used the already-built native runner; it did not run a fresh build or
  the CTest suite.

The most useful log is
/private/tmp/colorsplash-gameplay-fallback-controlled.log. The RPX manifest
used to map import 0xC0004708 is
/private/tmp/colorsplash-fallback-manifest.json. These are local diagnostics,
not handoff dependencies.

## 2026-11-27 follow-up: audio and plaza attempt

- The user reported that the earlier local build had much better audio on the
  first button press. The direct audio timing change in `a33bece` is in
  `CafeRuntime::service_audio_frame()`: it advances `audio_sample_phase_` by
  `800 * clamp(swap_interval, 1, 4)` instead of a fixed 800. Color Splash uses
  swap interval 2, so this advances 1,600 samples per 30 Hz frame. That is the
  strongest code-level explanation for the reported improvement, though no
  isolated A/B run proved causality. The restored friend baseline `f202a32`
  uses the fixed 800-sample increment, so it does not include this change.
- This audio improvement did not translate into a clear movie-scene
  improvement. The latest retained candidate run produced 2,500 decoded
  1280x720 frames through 83.416 seconds, but 833 of 2,499 adjacent frame
  timestamps moved backwards. Its callback queue peaked at 7,164 entries.
  H264DECEnd and H264DECClose returned success, but the user still observed
  choppy movie video and no substantial improvement in movie audio.
- The plaza transition is still not verified. In the earlier controlled run,
  the guest faulted on `OSLockMutex(0)` at PC `0xC0004708`, LR `0x024353B4`,
  address 0, width 44, immediately after movie decoder shutdown. In the later
  retained-candidate run, the log instead ended at the instruction budget at
  PC `0x025E2104`; it did not contain the null-mutex fault, and the app process
  was still present when checked. The user reported that the friend's build
  also crashed on this Mac, but no matching friend-build log is available to
  establish that it hit the same fault. Treat the comparison as a shared
  failure symptom, not proof that the null-mutex stop is an anomaly.
- There is no confirmed playable plaza scene from either run. The local work
  is ahead in the specific first-button audio cadence and diagnostics, but
  these results do not show an overall gameplay or movie-rendering lead over
  the friend's build.

## Next steps

1. Reproduce with the same controlled input and movie setting. Enable
   NWIIU_CALLBACK_QUEUE_TRACE and NWIIU_STOP_CONTEXT to capture queue growth
   and guest thread state around the stop.
2. Add a conditional trace for AXUserBegin, AXUserEnd, and AXUserIsProtected
   that records the depth, guest thread, and PC. Verify whether the state is
   balanced and whether the null argument is expected at this call site.
3. Inspect the 30 fps audio callback cadence and the pending callback queue.
   The recent service_audio_frame change advances 800 samples times the GX2
   swap interval; verify that this matches the game’s callback contract.
4. Make the smallest fix supported by those traces. Keep a null mutex as a
   fault until the guest-side caller contract is understood.
5. Run the same movie-to-gameplay route again. Confirm a fresh post-movie
   scene, then validate audio and playable input.
6. Run the focused runtime tests and the full CTest suite after the fix.

## Older rendering lead

An earlier build's movie shader path fell back with an unbound pixel uniform
block for synthetic shader 0x6001EA20. The trace saw binds for slots 7 through
9 but no slot 0, and the shader read b[0].x. Cemu's GX2 implementation showed
that uniform blocks are submitted with PM4 IT_SET_RESOURCE packets. This was a
useful lead for the earlier black movie image; the current run now displays
movie frames through the game texture path. Keep the old PM4 work as historical
context, not as the current post-movie failure.

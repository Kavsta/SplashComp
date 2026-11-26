# Project backlog

Updated 2026-11-26. Work from the Color Splash native status in
RENDERING-HANDOFF.md.

## Highest priority

- [ ] Diagnose the post-movie guest fault. The controlled native run completed
  H.264 playback and decoder shutdown, then called coreinit.OSLockMutex at
  0xC0004708 with a null mutex argument. The return address is 0x024353B4;
  code at 0x024353B0 in guest routine 0x02435358 passes r31 as the argument.
  The routine also checks sndcore2.AXUserIsProtected. Trace its AXUserBegin,
  AXUserEnd, and AXUserIsProtected calls, including guest thread and PC, before
  changing mutex handling.
- [ ] Check the callback backlog at the movie boundary. The final logged H.264
  callback enqueue reported pending depth 1,855. Use NWIIU_CALLBACK_QUEUE_TRACE
  to identify which callback producers contribute and whether the relevant
  guest thread drains them.
- [ ] Verify the 30 fps audio callback cadence. The current runtime advances
  audio by 800 samples times the GX2 swap interval. Compare that behavior and
  AX protection state with the callback contract before changing it.

## Rendering, audio, and gameplay

- [ ] Re-run the same title-to-movie-to-gameplay route after the mutex fix,
  with automatic input disabled. Confirm a fresh scene after the movie and
  playable controller input.
- [ ] Confirm audible output and check clipping and pacing during the movie and
  post-movie scene. The latest trace showed decoder shutdown succeeding, but
  did not establish audible output.
- [ ] Compare the mode-1 guest texture path with mode-2 direct presentation
  using identical input. Mode 2 previously left the movie's final frame on
  screen while swaps continued; the controlled mode-1 run reached the end of
  the movie and then hit the mutex fault. These runs are not an apples-to-apples
  comparison yet.
- [ ] Recheck title and scene rendering at later gameplay points. Earlier work
  documented controllable Mario in Port Prisma; the latest controlled run did
  not reach gameplay.
- [ ] Keep the older PM4 IT_SET_RESOURCE / pixel-uniform-block investigation
  available as historical context. The latest test displayed movie frames
  through the game's texture path, so this is not the current stop.

## Runtime quality and tools

- [ ] Run focused runtime tests and the full CTest suite after the post-movie
  fix. The current handoff did not run CTest or a fresh build.
- [ ] Audit HLE stubs as the game reaches more code. The latest run reported
  zero missing HLE imports; this does not verify every HLE implementation's
  behavior.
- [ ] Build a native controller configuration interface with device
  selection, button mapping, and saved profiles comparable to Dolphin or Cemu.
- [ ] After Color Splash is stable enough to serve as a baseline, extract the
  title-independent runtime pieces into the general Wii U macOS recomp tool.

## Verified in the latest controlled run

- [x] Title screen input opened /vol/content/movie/gojika_op.mp4.
- [x] VideoToolbox delivered 2,500 frames at 1280x720 through timestamp
  83.416 seconds; H264DECEnd and H264DECClose returned success.
- [x] The run reported zero missing HLE imports.
- [ ] The game did not reach a verified post-movie scene in this run; it stopped
  with invalid mutex at address 0. See RENDERING-HANDOFF.md for the trace.

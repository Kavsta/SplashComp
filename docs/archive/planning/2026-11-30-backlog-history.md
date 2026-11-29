> Archived backlog snapshot dated 2026-11-30. Use the [active TODO](../../../TODO.md) for current priorities.

# Project backlog

## Current priorities — paused for handoff

- [x] Complete final focused baseline upload measurement: 6.02 MB/frame repeated
  immutable vertices out of 38.04 MB total staging (15.8% opportunity; zero saved
  bytes in baseline). Read docs/handoffs/current.md first for current state and scope.
- [x] Restore baseline and stop comparison work; normal PID 64929 stays open.
- [ ] After user resumes engineering: matched baseline / stage-reuse / baseline
  gameplay comparison, then actual savings/correctness checks if useful.
- [ ] Identify heavy fragment shader IDs and attachment dependencies. Five-color-
  target metadata is a lead, not a demonstrated defect.

### Earlier investigation checklist (historical state superseded above)

- [x] Trace actual fountain GPU activity with xctrace. Regular-frame median
  active union ~52.67 ms, fragment ~41.02 ms (overlapping channels; do not add).
  Two fragment passes and an upload/blit pass stand out. Evidence in latest handoff.
- [ ] Measure/test GPU immutable vertex staging reuse in live PID 64929 at the
  fountain. New opt-in controller modes and bounded batch/pass counters are built;
  five focused checks pass. Upload opportunity measured; gameplay A/B pending. No FPS gain measured yet.

- [x] Record focused normal fountain baseline: 20 samples, 15.265 FPS median,
  time 1.000x and no input/focus interruptions, ~1452 draws/swap.
- [x] Measure separate dispatch-grouping candidate at focused fountain: 14.935
  FPS vs normal 15.265, matching draw traffic and pacing. No gameplay gain;
  leave generator and normal project build unchanged. Temporary candidate PID 63589 was stopped; normal PID 64929 replaced it.
- [ ] Stable fountain/second-area 30 FPS remains unresolved. Avoid adopting
  copy/allocation/grouping experiments solely from isolated operation gains.
- [x] Collect focused guest trace: ~115.3M native entries and ~22.3M yields in
  8.07 s, DirectCallDisplayList ~16 ms handler wall/frame. Ranking is incomplete
  because of row overflow and deterministic sampling; do not infer exact waits.
- [x] Remove temporary guest-cost hot-path hooks/header/mode, restore executor
  source, rebuild native and pass five focused checks. Normal build reopened.

- [x] Link native work-queue loop 025E1F04/025E2100 to OSYieldThread import
  C00047E0 and shared HLE gate. Lookup-cache prototype stays outside repo:
  ~5 ns/call pair saved synthetically, no demonstrated gameplay benefit.

- [x] Compare live uniform reservation at the focused fountain: baseline
  14.98 / candidate 14.99 / baseline 15.06 FPS. No meaningful gameplay gain.
  Keep opt-in/disabled; baseline restored, PID 61310 remains running.
- [ ] Attribute native guest execution and shared HLE waits at the confirmed
  fountain scene before another throughput change. Executor samples include
  time inside native callees; direct GPU execution time remains unmeasured.
- [x] Collect 120 focused fountain swaps: ~27–28 ms/frame total host GPU draw
  preparation, including ~3 ms uniforms and ~10–11 ms host submission; snapshot
  finalization ~5–7 ms/frame on the guest side. Timings overlap; no direct GPU
  timestamps or single dominant bottleneck established. Baseline restored.


- [x] Compare live vertex reuse at the focused fountain: baseline 15.23 /
  vertex reuse 14.94 / baseline 15.32 FPS. Local copies fell but new cache copies
  and comparisons still cost work; no gameplay gain. Baseline restored, PID
  60047 remains running. Fresh CPU sample and results in latest handoff.
- [ ] Attribute GPU stream staging/uniform packing, replay/capture and guest/HLE
  dispatch costs per frame before another caching change; fresh sample includes
  all of these and substantial waits. Direct GPU execution time is unmeasured.

- **Handoff:** user stopped for usage limit. Read `docs/archive/handoffs/2026-11-29-continue-local-ai.md` first.
  PID 58818 remains running, muted/keyboard; capture mode restored to baseline.
- [x] Break down actual copied snapshot blocks: vertices 49.41%, uniforms
  15.59%, descriptors 15.32%, shaders 8.94%, samplers 6.16%, indices 4.57%.
  Exact class totals reconcile; overlap/unknown zero in the fountain sample.
- [x] Compare shader reuse in the same live fountain scene. One valid focused
  20-second pair: 14.985 baseline vs 14.97 reuse flips/sec; lower new-copy traffic
  but no FPS gain. Five-window sequence interrupted at user request; invalid
  focus windows discarded. Baseline restored, wrapper stopped, game left open.
- [ ] Investigate dominant vertex-buffer copying: unchanged ranges, unused bound
  slots and exact-validated immutable reuse. No vertex-reuse mode exists yet.
  See handoff for earlier used-range experiments and dirty-tracking limitations.

- [x] Collect fountain CPU samples, including a fresh user-confirmed focused
  sample after the tabbed-out samples. Record the focus/sampling caveats; no
  direct GPU execution timing or definitive single bottleneck is established.
- [x] Build/test contiguous shader descriptor/program reads with identical hash
  inputs and scalar fallback. Snapshot microbenchmarks improve; gameplay FPS
  remains unvalidated. Native and three focused checks pass.
- [x] Measure the shader-read candidate at the user-confirmed focused/idle
  fountain: 15-second median 15.45 flips/sec (13.97–16.68), guest time 1.000x.
  CPU helper samples are lower but no material gameplay FPS gain is established.
  The baseline lacks an equivalent explicit steady window; no A/B percentage.
- [ ] Target remaining replay/capture/rendering costs in this scene: ~1,450
  draws/swap, ~1 GB/sec reported snapshot traffic and substantial copying/HLE
  waiting. Separate copy attribution and GPU submission cost before another
  change. Candidate PID 58003 is still running with keyboard and muted audio.

- [x] Manual keyboard test of the original next-scene transition with index
  scratch: user confirms it loaded; no logged arena/capture fault. One successful
  transition does not establish long-play stability; candidate remains opt-in.
- [ ] Profile the now-reachable slower area: user reports about 15 FPS, logs
  show roughly 1,200–1,300 draws/swap versus about 600 earlier, and teen rates
  persist after shader compilation ends. Separate CPU replay/capture, renderer
  and GPU costs. Character introductions still dip to 17–18 by user observation.
- [ ] Rendering backlog: translucent central blue strip in fountain cutscene;
  user reports flicker and resemblance to earlier central coin artifact. Draw
  identity/cause and relationship to the earlier artifact remain unproven.

- [x] Implement/test default-off `NWIIU_DL_INDEX_SCRATCH=1`: disjoint nested
  replay ranges, immutable async index snapshots and persistent fallback.
  Candidate exits normally at swap 8,400; peak sampled reservation is 21.2 MiB
  persistent + 16 MiB scratch versus 156.7 MiB previously. Movement rate is
  effectively unchanged (27.48 vs 27.49 flips/sec); do not call it an FPS fix.
- [ ] Review index scratch after the successful manual transition before
  enabling it by default. Descriptor fragmentation, longer transitions and visual
  correctness still need validation. Continue measured cost work for stable 30 FPS.

- [x] Measure arena payload classes with opt-in bounded reports. Corrected
  scripted run exited normally at swap 8,400; highest sampled resident payload
  was 88.3% indices. Native build, GX2 checks and terminal pressure regression
  pass. Preserve manual launch overrides and clear inherited tracing flags.
- [ ] Audit separate transient index staging: synchronous consumption, async
  index snapshot completeness and nested replay. Keep retained descriptors at
  stable addresses. Reproduce the manual transition failure and compare confirmed
  gameplay scenes before claiming a fragmentation fix or FPS gain. Corrected
  scripted movement median was 27.48 flips/sec, guest time 1.000x; 30 is unmet.

- [ ] **Transition blocker from manual playtest:** replay arena exhaustion near
  swap 8520, requested 413744 bytes, 27921 lists / 8345 free blocks. Failure-only
  live/free/largest-block accounting is built. A deferred-reservation fix now
  passes a pressure regression that exhausts the previous allocator; native
  rebuilt. Manual retest still fails: fragmentation confirmed at swap 7147,
  ~86 MiB free but largest hole 300320 bytes versus 375904 required. Resolve
  fragmentation while preserving bound descriptors and pending replay lifetimes.
- [ ] Diagnose Mario/Peach character-introduction slowdowns and severe audio
  glitches. Screenshots/logs confirm ~15–18 FPS in the Mario window without
  shader compilation at that point. Also investigate first-A audio separately.
- [x] Manual test confirms free movement, interactions and 28–30 FPS in lighter
  parts of the initial area; initial busy scene remains about 22–25 FPS.


- [x] Capture a fresh three-host-thread CPU sample in confirmed rendered
  post-movie Port Prisma dialogue. Main rendering has substantial queue waits;
  guest execution, GX2 replay/capture and shared HLE contention remain visible.
- [x] Attribute shared HLE-gate hold duration by import with bounded opt-in
  clocks. Direct display-list replay and surface copying are large holders;
  millions of no-op yield imports also contend. A 25-us yield pause worsened FPS
  and was removed. Equal-size color copies now use coalesced runs; focused
  tests and native build pass. See latest handoff for game/operation results.
- [ ] Continue reducing graphics replay/capture cost within direct display-list
  calls. Preserve scheduling, affinities, pinning and source snapshot semantics;
  lock waiting alone does not justify changing priorities or enabling parking.


1. **Gameplay frame rate first:** work toward stable 30 FPS in confirmed gameplay
   scenes, measuring actual FPS separately from swap rate and game speed.
2. **Movie scenes second:** return to movie playback after gameplay frame-rate
   work has been addressed.
3. **Silhouettes and other rendering issues third:** investigate these after the
   gameplay frame-rate and movie priorities.

- [x] Finish the interrupted interval-union/direct-command Plaza comparison.
  The optimized run exited normally at swap 7,200 with guest time at 1.000x.
  Preparation/finalization wall time per draw fell from 1.296/8.498 to
  1.007/7.519 microseconds. Dock-camera medians were 15.41/16.69 FPS, but
  dialogue states differ, so this does not prove an attributable FPS gain.
  See the newest handoff subsection for evidence and limitations.
- [x] Establish an isolated idle scene after Plaza dialogue. The new opt-in
  `NWIIU_PAD_SCRIPT_ONLY=1` prevents live keys from advancing the benchmark;
  active/idle input regressions and the normal Cafe suite pass. Captures show
  the HP/coin HUD and idle dock scene with no late input events. Record focus
  status alongside FPS: the user reports most tests were focused, and many lows
  occurred while tabbing away. Baseline median is 17.10 FPS across the full
  measurement window, with guest time at 1.000x; focus-filtered data is partial.
- [x] Evaluate `NWIIU_HLE_PARK=1` with the current setup. It ends normally but
  stays on a black scene with low draw traffic, so its 30 FPS is not gameplay.
  Keep it off and defer the startup/movie path.
- [x] Finish `NWIIU_SNAPSHOT_LOOKUP_CACHE=1` gameplay validation. The run ended
  normally at swap 9,800 with matching idle gameplay captures and guest time
  1.000x. Focused medians were effectively unchanged (16.63 baseline subset,
  16.68 candidate); isolated lookup benchmarks improve but no gameplay FPS
  benefit is established. Keep the candidate default off.
- [x] Review and publish the gameplay follow-up to the user's private Color
  Splash repository. The default-off lookup cache remains an opt-in experiment:
  correctness and synthetic lookup tests pass, while matched gameplay FPS is
  unchanged. The script-only VPAD option is validated for repeatable tests.
  See the newest handoff subsection for the results and remaining FPS work.
- [x] Finish bounded gameplay validation of `NWIIU_DEPTH_COPY_VIEW=1`. The source-view
  path reduces the isolated warm depth-copy median from 0.458 to 0.387 ms;
  focused regressions and native build pass. Per-command replay timers identify
  indexed draw/capture work as the larger remaining cost. It ended normally at
  swap 8,400 with guest time at 1.000x, but the diagnostic gameplay window was
  still 14.56 FPS median. Whole-game improvement is not established; keep the
  option off by default. See the latest handoff subsection.
- [x] Split indexed-draw capture wall time into state copy, range collection,
  texture signature validation, snapshot finalization and enqueue costs. In
  confirmed Plaza, draw replay accounted for 218.6 ms/s versus 57.3 ms/s for
  depth conversion. Preserve captured data and guest scheduling semantics.
- [x] Finish bounded Plaza validation of coalesced snapshot reads. Adjacent capture
  blocks now copy together in bounded runs; mapping-hole and partial-block
  tests pass in sparse/fast memory modes, and the native target builds.
  The isolated capture benchmark improves; the game ended normally at swap
  9,000. Confirmed Plaza windows measured 17.2 FPS median (11.11–21.05),
  with guest time at 1.000x. Whole-game FPS benefit remains unproven because
  the scenes vary; stable 30 FPS remains the priority.
  See the latest handoff subsection and `colorsplash-fps-coalesce-20261128.log`.
- [x] Investigate display-list replay setup/payload copying. Drop the inconclusive
  payload comparison/setup experiments. Use checked word reads with a byte
  fallback for split mappings; decode validated contiguous uniforms in bulk.
  Correctness regressions and native build pass; uniform-heavy replay operation
  benchmarks improve about 90%, while actual gameplay FPS remains unmeasured.
- [x] Reduce per-draw snapshot metadata allocations: compact the request list
  in place and reserve the small interval list once. Short alternating operation
  benchmarks improve with matching captures; full-game FPS benefit is unverified.
- [x] Short game comparison of `NWIIU_TEX_SAMPLE_CACHE=1`: median 23.0 FPS
  versus 22.8 control; no demonstrated benefit. Keep disabled. A borrowed decode
  experiment also showed no game benefit and was removed. Three host threads
  measured 23.6 FPS median in the early rendered scene; stable 30 remains unmet.
- [ ] **Current priority: stable 30 FPS in Plaza/gameplay.** The latest paced
  Plaza run without replay timing measured 17.2 FPS median (11.11–21.05 across
  changing Plaza scenes).
  Small snapshot blocks and the surface-copy table reduced capture traffic,
  but stable 30 FPS is not achieved. Profile guest display-list replay and
  snapshot finalization next. See the latest handoff section.
- [x] Correct paced guest-time drift under multicore load. While `NWIIU_SWAP_PACE`
  is active, guest clock reads and timed wakeups now follow wall time.
  `PACE-STATS` held `guest_time_ratio=1.000` at Plaza rates of about 12–20 FPS;
  the user reports gameplay speed no longer rises unexpectedly with FPS.
- [x] Validate the indexed display-list allocator through a Plaza gameplay run.
  It reached swap 8,400 without an arena fault; its effect on FPS remains
  unproven.
- [x] Reach Plaza and verify live keyboard movement. The user confirmed WASD
  works; input logs show cardinal/diagonal axes and centering on release. Movie
  playback quality remains deferred at the user's request.
- [ ] Diagnose graphical glitches in Plaza: opaque black Toad, coin-collection
  effects, and a polygon stretching into the background on scene entry. Capture
  the relevant draws/vertex data and bindings, with bounded diagnostics.
  The latest reported exit after three broken boxes was the 550-second harness
  cutoff (last swap 10,162, no logged guest fault), so box-breaking is not yet
  a proven crash trigger. Use an explicit manual end to the next user playtest.
- [ ] **Profile and optimize Plaza rendering CPU cost.** A clean host sample
  placed 973/1,985 samples on one guest worker in `replay_display_list`, with
  174 nested samples in `RenderSnapshot::finalize` / `memmove`; main-thread scan
  conversion and texture upload were smaller. The heavy scene issues roughly
  390–630 draws and 180–300 display-list calls per swap. Snapshot traffic with
  256-byte blocks was about 0.31–0.47 GB/s, down from about 1.2–1.8 GB/s with
  4 KiB blocks, while FPS stayed below target. Keep the 30 FPS request and
  `interval=2`; a 15 FPS cap would reduce the target. The user earlier reported
  choppy Plaza audio and suspects low FPS is related; that has not been
  independently measured. Logs and CPU samples remain in `/private/tmp`.
- [x] Fix the observed replay-arena exhaustion in Plaza. Two regressions first
  failed against the old allocator and pass with best-fit splitting plus tail
  release when lists shrink or become empty. Focused tests and a native build
  pass. The latest manual run reached swap 10,162 without another logged guest
  fault. This does not establish long-run or all-scene stability; keep that
  validation open during later playtests.
- [ ] Resolve movie audio production stalls upstream of video dispatch. New
  queue traces identify **Mp4 Core Thread** as the video sender; receives follow
  sends within 1–31 ms in the focused runs. Long gaps occur while the core thread
  sleeps at `02434984`, waiting for the audio worker to finish. Baseline PCM
  snapshots show repeated voice stops/refills and at most 34/64 occupied slots.
  A host sample shows swap pacing sleeping under the shared HLE gate while
  another core waits to enter HLE. The default-off `NWIIU_PACER_UNLOCK_HLE=1`
  control helped progress; removing inherited FS_TRACE helped further and
  allowed the ring to fill, but long gaps remain. Defer further experiments
  while gameplay is the priority. Eleven focused checks pass, including
  `machine_host_sleep_test`. See the handoff for measurements, the last run's
  concurrent memory benchmark limitation, and remaining validation.
- [ ] Evaluate the synchronous H.264 and event-pump controls. Synchronous guest
  callback continuation is implemented under `NWIIU_H264_SYNC_CALLBACKS=1`;
  focused tests pass, but the initial game run did not improve decode progress
  and user still sees audio/video bursts tied to window-title updates.
  The temporary per-swap event-pump control did not improve motion by user
  observation and was removed. Compare H264-FRAME host timestamps against
  MOVIE-UPLOAD logs (`NWIIU_MOVIE_UPLOAD_TRACE=1`) to locate the remaining
  batching. Synchronous callback and callback-priority controls remain
  disabled by default. See the latest section in `docs/archive/handoffs/2026-11-30-rendering-history.md`.
  The output/upload trace confirms one-second gaps already exist between
  decode submissions (median output gap 2 ms, maximum 1,204 ms); texture
  uploads otherwise change around every 33 ms. Correlate guest movie-thread
  waits with audio filter and resource-unpacking work from the opt-in
  `NWIIU_THREAD_SLICE_PROFILE` report. Slice entry instruction counts are not
  a wall-time profile or proof of the blocking cause.
- [ ] Verify AX multi-registration fix and resolve callback backlog. The movie
  used to replace the sound-engine app callback. The runtime now keeps 64 app
  slots and a separate frame callback, matching Cemu; focused tests pass.
  The prior trace showed 3,533 queued callbacks and 3.3-second-old movie output
  callbacks, despite a near-30 FPS present loop. Inspect
  `colorsplash-audio-multicallback-verified-20261128.log` and the active final
  mix callback wait state. Investigate dedicated audio callback dispatch and
  bounded AX frame scheduling; do not discard pending movie frame callbacks.
  The diagnostic `NWIIU_CALLBACK_RUN_TO_RETURN=1` (default off) reduced maximum
  sampled pending callbacks from 5,143 to 53 and oldest wait from 3,871 to 57 ms
  at the same cutoff, delivering 1,045 rather than 638 decoded movie frames.
  User still observes roughly one-second video/audio bursts. Synchronous H.264
  callback continuation now exists and passes focused tests, but did not improve
  decode progress in its first game comparison. Preserve CPU context,
  buffering and End flush in further work.
- [ ] Validate the buffered H.264 presentation-order fix visually and measure
  live playback timing/audio. The real opening movie contains B-frames; the
  old immediate output path produced 833 backward timestamps over 2,500
  frames. Buffered mode now retains five frames, emits them by PTS, and flushes
  the tail at End. An isolated full-movie HLE replay delivered all 2,500
  callbacks in order, and decoder regressions pass. Live-game delivery also
  advances in timestamp order; visual smoothness is not yet confirmed. The
  isolated decoder takes about 1 ms/frame, so investigate callback delivery,
  movie scheduling and audio rather than assuming decode throughput is slow.
- [ ] Verify the post-movie callback cancellation and diagnose the remaining
  stall. `AXDeregisterAppFrameCallback` is now wired to remove queued instances
  of the matching guest callback. The rebuilt native target decoded all 2,500
  movie frames; deregistering guest callback `0x02435D74` removed 634 queued
  instances, with no active copy at that instant. The process then stopped
  presenting swaps at 8,360 while still CPU-busy, before the scripted A press
  at swap 10,000. The guest fault has not been shown fixed. Next summarize the
  1,297 remaining queued callbacks by function and add a guest-thread snapshot
  path that works with `NWIIU_HOST_THREADS=3`; do not cancel H.264 or mix
  callbacks until their remaining counts and roles are known. The same run
  confirms macOS VideoToolbox decodes all movie frames, but the current path
  waits synchronously for each decode. Test asynchronous decode separately
  after resolving the transition stall. Details are in
  `docs/archive/handoffs/2026-11-30-rendering-history.md`.
- [ ] Finish H.264 playback integration. The macOS VideoToolbox backend in
  `nWiiURuntime/src/h264_runtime.cpp` now decodes Annex B access units to NV12
  and queues guest frame callbacks. A synthetic 32x32 red-frame check decoded
  successfully (Y=81, output pitch=256); a game run decoded 607 1280x720 frames
  and ended normally at 10 billion instructions. Visible playback is still
  unverified: movie draws using VS `6001E700` / PS `6001EA20` fall back with
  `unbound GX2 uniform block`. The diagnostic now reports shader stage, block
  index, vector, validity, address and size, and pixel block binds can be
  traced with `NWIIU_UNIFORM_TRACE`. The captured fragment shader reads only
  `b[0].x`; the vertex shader has no uniform reads, pointing to fragment
  uniform state rather than vertex fetch or movie texture setup. The focused
  trace now shows the failing synthetic PS object has zero uniform-block
  metadata, while the shader-mode HLE toggles register mode (1) and then
  overwrites it with block mode (0) when the fake shader object is rebound.
  `GX2SetPixelUniformBlock` is observed for slots 7–9, but never slot 0. Cemu's
  implementation shows uniform blocks are PM4 `IT_SET_RESOURCE` packets;
  `apply_patched_shader_list` currently parses context-register packets only.
  This makes lost/reconstructed PM4 resource state the leading hypothesis, but
  the run has not yet proved that the relevant display list contains a slot-0
  descriptor. See `docs/archive/handoffs/2026-11-30-rendering-history.md` for evidence and the next diagnostic.
  Seek/rebegin behavior,
  callback timing, cropping and buffered output still need validation.
  The implementation uses VideoToolbox on Apple platforms; other hosts still
  return a decoder error. Background evidence from the earlier stub run:
  A targeted
  Color Splash run pressed A at swaps 950–957, opened
  `/vol/content/movie/gojika_op.mp4`, then called `H264DECInitParam` once and
  `H264DECSetBitstream`/`H264DECExecute` 45 times each. Those functions
  currently return `INVALID_PARAM` without decoding or invoking an output
  callback. The scan output was black during this period. This strongly
  identifies missing movie decoding as a cause of the black movie, but does
  not establish why the game did not progress beyond it within the budget.
  The captured import/file trace is `/tmp/colorsplash-import-investigation.log`.
  Cemu's `h264_avc/H264Dec.cpp` and `H264DecBackendAVC.cpp` describe the guest
  ABI, frame output callback and decoding backend. Implement those semantics
  using an available host decoder; do not treat a successful return as a
  substitute for delivering decoded frames.
- [ ] Add a native controller configuration interface with device selection,
  button mapping, and saved profiles, with usability comparable to Dolphin or
  Cemu. Feed the selected controller into the native runtime's VPAD input.
- [ ] Resolve the Color Splash rendering chain. A caller turns an absent
  optional `+0x24` texture pointer into address `0x4`; `GX2InitTextureRegs`
  previously wrote into reserved low guest memory, enabling the later
  `0xFFE80000` read fault. The HLE now rejects the observed null-derived
  texture pointer `0x4`;
  a 1-billion-instruction headless run reached its budget without that fault.
  The run still shows repeated null transform writes to addresses `0x0`–`0x2C`,
  but a later windowed run displayed coherent Color Splash title-screen art;
  its log reached 108 presented frames with 378 draws and no guest fault. An
  earlier autoshot showed malformed graphics. Inspect later frames and gameplay
  before calling rendering stable.
  New trace shows the source resource object is non-null, but its length at
  `+0x14` is zero; guest code passes that zero length into the parser, which
  still constructs the empty `0x5C` object. `0x000CC270` is a separate guest
  address; this run did not hit the existing read probe there.
  The EU and USA `data_btl.elf.lz` and `data_btl_map.elf.lz` files have matching
  SHA-256 hashes, so a region-only asset difference is ruled out for this path.
  Filesystem handling now distinguishes the two access patterns: explicit
  `.bfres.lz` `FSReadFileWithPos` reads stay raw for the guest LZ decoder, while
  a localized alias request without `.lz` is host-decoded when it resolves to
  a `.bfres.lz` file. The `BootBg.EUR_` alias was verified to return the full
  991,232-byte decoded BFRES and the parser saw `FRES` magic. Startup advanced
  beyond the prior `Mask_HP` and `BootBg` faults. The latest run still presents
  frames, but then faults at `0x026A4DB8` reading halfword from `0xA2A9A764`.
  Registers show the parser's current candidate pointer at `0xA2A9A740`,
  outside the runtime's configured MEM1/MEM2/framebuffer guest mappings. This
  is a separate bad-pointer/data-structure problem, not an absent MEM2 mapping.
  The faulting candidate is formed by adding the row's stored relative offset
  `0x68000300` to `0x3AA9A440`. The enclosing resource is the explicitly read
  `Effect/Common.bfres.lz`: its PMCS header and LZ stream independently decode
  to a 25,843,200-byte `FRES` file, matching the guest's requested body size.
  That row value is not a valid relative offset. A focused write trace then
  proved the cause: the guest LZ routine writes expanded output over unread
  compressed input because both occupy overlapping ranges in the same buffer.
  A diagnostic build stages the 12,845,009-byte compressed stream in guest
  scratch memory for this one asset; the same parser then walks all 86 rows
  with valid offsets and advances past the previous fault without crashing.
  This is a confirmed decoder-buffer overlap issue, not bad table metadata or
  missing MEM2. The title scene is coherent through swap 89; the font-atlas
  corruption and large triangle first appear at swap 90 with auto-button input
  disabled. The suspicious draw is GX2 primitive mode `0x13` (RECTS), count
  208, using the font atlas. Cemu's Metal path confirms that this mode consumes
  three indices per rectangle and synthesizes the fourth corner. A targeted
  constant-indexed shader path now expands the draw into 69 quads, and the
  triangle-list renderer submits them as two triangles each. The run still
  shows atlas/line corruption, so this is not yet a rendering fix; next trace
  the generated corner ordering, shader uniform mapping, and sampled texture
  state against Cemu. The RGBA8 `GX2CopySurface` format (`0x16`) is now accepted;
  the latest observed run passes that call and stops later in a display list
  at `GX2ClearColor: unsupported GX2 color clear surface` (PC `0xC0004E98`, LR
  `0x02384C9C`). Investigate that clear-surface descriptor before another
  visual run. WWHD Recomp documents RECT primitives as an unimplemented gap
  because WWHD does not use them, so it has no drop-in fix for this title;
  Cemu's Metal implementation remains the relevant reference.
- [ ] Implement the Paper Mario HLE imports currently reported missing (82
  import slots, 81 unique symbols). Static analysis found 372 direct call
  sites. Start with coreinit allocation/thread/file APIs, then LZMA, audio,
  GX2/DMAE, and finally BOSS/sysapp/H.264; check runtime reachability and
  expected ABI behavior before registering each implementation.

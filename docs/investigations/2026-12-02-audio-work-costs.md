# Guest audio attribution and host-buffer experiment

Continuation of the [focused fountain comparison](2026-12-02-audio-fps-comparison.md),
2026-12-02. Source remains `ed6b645` plus preserved local music work. This block
addresses the requested final-filter, suspected codec and host-mixer steps.
No decoder replacement, guest arithmetic shortcut or scheduler change was made.

## Scene and controls

The test app reuses existing generated objects and current runtime/canonical
main, with four temporary diagnostic shard wrappers. Original guest bodies,
patch guards and registration sizes remain intact. Only `profile` mode enables
native-batch timers; all FPS measurements have these timers and callback
profiling disabled. Wrapper branches remain present in both FPS controls.

Metal, `color-splash-fast`, shader optimization, a warm held prewarm, 30 FPS cap,
real SDL output, host-clock audio, cooperative guest execution and synchronous
rendering/shaders match the preceding lean setup. Mute changes host gain only;
the complete audio work remains active in every scalar/bulk window.

The copied post-fountain seed loads beside the colored save block, verified
visually. Startup A holds are swaps 450/600/750/900 for four swaps each. Native
keyboard input then holds S for 1.33 seconds and D for two seconds **once**,
releases, and waits for the transition. The fountain entrance view is verified
visually before measurement, with Mario idle on the left steps. No second Right
press was sent. This is a confirmed fountain scene; its camera is not established
as pixel-identical to the earlier user-positioned comparison, so do not interpret
cross-run FPS differences as optimization gains or regressions.

## 1. Final callback/filter attribution

Opt-in `AUDIO-CALL-COST` records cumulative calls, borrowed-thread guest
instructions and begin-to-return monotonic elapsed time. Collection resets on
enable; at most 64 functions and 32 two-second reports are retained/collected.
Elapsed callback time includes scheduling, waits and profiling overhead. It is
**inclusive callback latency, not exclusive CPU time**.

The final complete callback report contains:

| Guest callback | Calls | Guest instructions/call | Mean inclusive latency |
| --- | ---: | ---: | ---: |
| `0x025BD190`, DRC final mix | 7,394 | 103,666 | 910 us |
| `0x025BD464`, TV final mix | 7,394 | 2,805 | 3.95 us |
| `0x026DB378`, auxiliary effect | 29,576 | 11,094 | 66.0 us |
| `0x026E96E0`, frame callback | 7,394 | 9,480 | 124 us |

Registration code at `0x025BD7BC..0x025BD7E4` passes device 1 with `0x025BD190`
and device 0 with `0x025BD464`. The heavy callback reads the sample count from
the final-mix metadata, iterates six channel pointers and four filter sections,
then processes sample history, floating-point coefficients and clamps/stores.
The inner path starts at `0x025BD28C`; history updates continue through
`0x025BD330`. The full callback's work is now directly attributed rather than
inferred solely from a file-level sample.

Native-batch entry snapshots put much of shard 2385's time in batches beginning
at `0x025BD2FC` and `0x025BD28C`, returning through LR `0x025BD1FC`. These are
batch entry sites, not individual instruction timings. The native shard total
is 782.7 million guest instructions and 641.5 ms across 118,840 batches in its
last report; entry snapshots were emitted earlier and must not be added to it.
Nor should callback latency be added to native-batch time.

No filtering is skipped, including silent DRC channels: filter histories are
guest-visible state. Replacing this with generic host floating-point math would
need differential checks for all registers, FPSCR/CR, memory, exceptions and
instruction budgets. Earlier connected-region experiments already failed to
demonstrate a gameplay gain; this block does not repeat them or claim a filter
optimization merely from coverage.

## 2. Suspected codec attribution

Temporary wrappers around shards 2734–2736 measure the original native batches
and record entry PC/LR. They are local build artifacts, not generated source to
commit. Last cumulative totals:

| Shard range | Batches | Guest instructions | Timed batch elapsed |
| --- | ---: | ---: | ---: |
| `0x0267F1A4..0x0267FC00` | 1,233,200 | 199.3 million | 123.3 ms |
| `0x0267FC04..0x026807CC` | 2,195,851 | 778.5 million | 511.4 ms |
| `0x026807D0..0x026810F4` | 1,090,910 | 169.7 million | 110.8 ms |

These fine timers perturb execution heavily: millions of recorder operations
occur outside the timed body. Treat totals as scope attribution, not a clean
CPU budget, recoverable FPS or exclusive decoder cost. OS preemption can also
affect elapsed times.

Dynamic PC/LR evidence agrees with direct guest calls:

- `0x02680B90` calls table-driven `0x0267FE4C` and returns at `0x02680BA8`.
- `0x02680BA8` calls `0x0268079C`, returning at `0x02680BC4`.
- `0x02680B7C` calls `0x0267FB10`, returning at `0x02680B90`.
- Parent `0x02680AF4` is called by `0x02680E0C` / `0x02680FE0` within
  `0x02680DB8`; the latter is called at `0x0267EF8C`.

Hot batch entries include `0x0267FB20`, `0x0267FC04`, and
`0x026807D0/0x026807D8` with those matching return addresses. Source shows
integer transform/butterfly arithmetic and tables, not a blocking HLE audio
call. Exact codec symbol/algorithm and its end-to-end thread/asset lineage
remain unproven. No blind AAC replacement or arithmetic rewrite was justified.

## 3. Host-buffer candidate and correctness

Audio planes are fixed runtime-owned 144-element signed 32-bit buffers. The
candidate stages each plane locally, hoists repeated metadata/plane reads out
of interpolation loops and optionally replaces per-sample checked reads/writes
with checked `read_bytes`/`write_bytes` plus explicit endian conversion.
Guest layout, integer mixing/clamping, interpolation and callback cadence stay
the same. No unchecked guest pointer or movable buffer is introduced.

Both new modes share staging/metadata hoisting; `host-bulk` isolates bulk memory
access from the scalar helper. Comparing this binary with the older app is not
a controlled measurement of the shared staging change.

Twenty existing pipeline scenarios now run through scalar and bulk paths and
compare every captured sample plus guest-visible final/auxiliary buffers and
metadata byte-for-byte. Coverage includes clipping, negative PCM, all output
devices, aux return gains/mute, callback ABI/order, reset/unregister, queued
frames, both rates/upsampling stages and injected host-clock cases. Callback
profiling is also enabled in the bulk test path to guard preserved behavior.
Focused CafeRuntime and Machine tests pass. This proves equality for the
covered cases; it does not resolve the user's remaining low notes/glitches.

The live comparison uses audio / host-bulk / audio / host-bulk / audio, eight
seconds warmup and 20 seconds measured per mode. All five windows passed checks
for input, focus changes, compilation, mode changes and logged faults.

| Mode, in order | Median presented FPS | Range of one-second reports |
| --- | ---: | ---: |
| Scalar audio | 17.160 | 16.02–17.88 |
| Bulk audio | 17.420 | 16.48–17.99 |
| Scalar audio | 17.370 | 15.14–17.68 |
| Bulk audio | 17.430 | 16.98–17.97 |
| Scalar audio | 17.610 | 16.14–18.29 |

Bulk results overlap the scalar controls, and the final scalar control exceeds
both bulk medians. **No repeatable FPS gain is established.** Keep bulk access
off by default. This is not a 30 FPS fix.

Separate three-second CPU samples in scalar / bulk / scalar order assign
23/1,496 (1.54%), 11/1,739 (0.63%), and 21/1,777 (1.18%) exclusive main-thread
observations to host mix/finalize/capture ancestry. This is consistent with less
host buffer overhead, but a small sampled share and not recoverable frame
milliseconds. No focus/input changes were recorded during these profiles.
Instrumented frame-rate readings are excluded from the clean FPS table.

## Checkpoint and live state

The final runtime and focused tests were rebuilt after adding explicit profiler
collection limits; both CafeRuntime and Machine tests pass, and `git diff
--check` passes. A preserved final app is at
`build/color-splash/Color Splash Audio Work.app`. It reuses existing generated
objects: no full guest-shard rebuild was needed. The measured app predates only
the profiler collection-limit guard; the guard changes no normal audio behavior.
The preserved final app was linked, but was not relaunched for a second gameplay
validation. Exact hashes/commands are in the local final-build manifest.

Game PID **37798** remains running in the measured app, keyboard controls,
no timeout, mode restored to `audio`, profilers off. The host mute button was
observed displaying Unmute; guest audio work continues. No fault or arena
exhaustion is logged through completion of this block. Older PID 36769 was
stopped normally (exit 0) before this test.

Persistent reproduction/evidence copies are under
`~/Library/Application Support/nWiiURecomp/playtests/audio-work-2026-12-02/`.
Use its launcher only for a new run; it uses a copied save and rewrites the
startup pad script. Confirm the save-block view before the one Down/Right route.
Do not start a second instance while the current process is active.

## Remaining work

Keep bulk access experimental unless a repeatable scene benefit is measured.
Proper real-time sound remains active; silence and underfeeding are not valid
performance fixes. Stable 30 FPS and clean music quality remain unresolved.
For another guest optimization, first prove the numerical path bit-for-bit
and measure it in the same confirmed view. Exact decoder algorithm/lineage
still needs separate evidence.

Local raw artifacts, saves, launch/build scripts and temporary wrappers are in
`/private/tmp/colorsplash-audio-work-20261202/`, with persistent evidence copies
as above. Nothing from either directory is to be committed. No commit, GitHub
access, fetch, merge or push occurred.

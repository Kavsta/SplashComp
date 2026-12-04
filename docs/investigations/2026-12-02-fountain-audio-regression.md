# Fountain regression after restoring audio

2026-12-02. Source `ed6b645` plus the existing uncommitted music/mute/stream
work. This investigation makes no runtime behavior change or new build.

## Finding

Follow-up: [DRC filter proofs and the zero-cycle experiment](2026-12-02-audio-filter-cycles.md)
find a small preliminary FPS improvement while retaining full audio; the
original real-time-audio cost below is not fully recovered.

The pre-audio GPU-optimized app was taken **into the fountain**, rather than
measured at title. It holds a median **19.97 FPS**. The repaired-audio app in
the same visible view measures **18.635 / 18.700 FPS** with full-rate audio.
Changing only that process's audio supply to the old swap clock recovers
**19.97 FPS**. Returning to full audio reproduces the lower rate.

This establishes a repeatable **1.27–1.335 FPS** throughput cost from supplying
audio at its correct real-time cadence in this view. It does not explain every
historical observation of 20 → 17.5 FPS (or the earlier 13 FPS report). The latest
stream-base repair is not itself shown to add another regression. Keep the
correct sound and optimize its work; underfeeding audio is a diagnostic control,
not a playable fix.

## Protocol and provenance

Recovered earlier work retained in this same chat, its local handoffs, launchers
and logs. This is not unrestricted access to a different account's history.
The earlier `preaudio1` process stopped at title when the prior turn was
interrupted; it contains **no accepted gameplay comparison**. `before2` was also
abandoned before measurement. Neither is counted as evidence.

Both new controls use Metal, `color-splash-fast`, `NWIIU_SHADER_OPTIMIZE=1`,
30 FPS cap, held warm shader prewarm, synchronous shaders/rendering and
cooperative guest execution. Real SDL output is active. Heavy music/PCM tracing,
audio profiling, native-batch profiling, screenshots and CPU sampling are absent
from accepted FPS windows. The existing graphics experiment controller is
`baseline`, identically enabled in preaudio2/fixed2 for focus logging. No reduced
rendering, residency, CPU-region or prepared-command option was enabled.

Each run receives a copy of the same post-fountain save seed. Title/map inputs
load Port Prisma. The colored save-block start is verified visually, then S is
held 1,330 ms and D 2,000 ms **once**. Both runs visibly reach Mario idle on the
left fountain entrance steps, by the tree and flattened Toad, HP 50 / coins 5.
There is no further movement. These screenshots confirm scene/camera; they are
not frame-time measurements or proof of pixel-identical animation state.

Each accepted window follows eight seconds of settling and measures twenty
seconds of `PACE-STATS`. Reject focus changes, input, compilation, capture,
fault, arena exhaustion and mode changes during the measurement. Failed attempts
remain in JSON and are not averaged into accepted results. Presented/swap FPS is
the measured quantity; GPU completion rate and animation speed are not separately
established by this counter.

| Run / mode | Median FPS | One-second reports, range |
| --- | ---: | --- |
| preaudio2, original pre-audio app | 19.970 | 19, 18.92–20.05 |
| fixed2, full audio first | 18.635 | 20, 17.00–19.28 |
| fixed2, swap-clock | 19.970 | 19, 19.30–20.03 |
| fixed2, full audio return | 18.700 | 20, 17.96–19.62 |
| fixed2, no auxiliary callbacks | 19.340 | 19, 18.42–19.92 |
| fixed2, full audio final return | 18.680 | 19, 17.44–20.00 |

The one-second reports are correlated observations, not independent benchmark
trials or statistical confidence intervals. Full-audio first and return each
rejected an earlier attempt with focus changes; only their clean retries appear
above. Pre-audio and swap-clock clean windows had no such changes.

Preserved executable hashes:

- Pre-audio app: `89fb754cb19513c505c179545c50258e557d62a4e817a2e683a96b4bf5db76d4`.
- Immediately before stream fix: `20c6568bd2ffb2903b2f76f0045c8609fde839ef7e5834c0ee6598bfafa8afae`.
- Repaired stream app: `842210c60e6e6bfd954359932d48d7a73cbe66cdcd69d38ab390bb41d7cfbe28`.

## Why the clock changes cost

`CafeRuntime::service_audio_frame()` supplies `800 * swap_interval` host samples
per rendered swap. Color Splash uses interval 2: at 19.97 FPS that is about
31,952 samples/second, only **66.6%** of the required 48,000. It schedules about
**221.9** 144-sample quanta per host second. The original pre-audio source already
uses this interval multiplier; this is not a newly found missing factor of two.

`service_audio_clock()` instead supplies samples from monotonic elapsed host
time (with a 100 ms catch-up cap). At ordinary steady playback this schedules
about **333.3** quanta/second. `queue_audio_samples()` schedules the frame
callback, begin/mix, four registered auxiliary callbacks and TV/DRC finals for
each quantum. The guest processing borrows the cooperatively executed guest
thread; it competes with game/render preparation in this setup. Correct audio
therefore runs more callback/decoder/filter work per host second when graphics
cannot sustain 30 FPS. This is different from the original missing-music routing
bug and from the later incorrect loop-buffer-base bug.

The source-derived 221.9/333.3 rates are nominal supply calculations, not a new
live callback-count or underrun measurement. Earlier supply traces independently
recorded only 7.56 seconds of audio over 12.001 host seconds with the swap clock,
versus 11.88 / 12.001 with the real-time clock; see the earlier audio report.

The live control retains the repaired routing, stream bases and mute button;
only its clock changes. Its recovery to the old app's throughput is stronger
causal evidence than comparing title performance or two unrelated gameplay runs.
It does not prove zero cost for every other music change at a fixed throughput
ceiling, nor that the whole historical difference has one cause.

An additional full-clock `no-aux` control measured **19.34 FPS**, bracketed by
full audio **18.70 / 18.68**. This points to a contribution from auxiliary guest
work in the current build, but the earlier pre-stream-fix no-aux comparison was
nearly neutral. Do not generalize a precise auxiliary cost from this single
window or call omitted music/effects an optimization. Returning to `audio`
restores all callbacks.

## CPU attribution

Separate three-second `sample` captures were taken after the clean FPS windows,
with profiling/capture modes off. These are exclusive main-thread observations
grouped by named ancestry. They are short sample shares, **not exclusive frame
milliseconds**, and the graphics bucket is selective.

| Scope | Pre-audio | Fixed / swap clock | Fixed / real-time audio |
| --- | ---: | ---: | ---: |
| Host mix/finalize/capture | 0.20% | 0.51% | 0.92% |
| Suspected codec shards 2735/2736 | 3.17% | 2.19% | 3.95% |
| Selected graphics scopes | 38.10% | 37.88% | 34.97% |

The largest nearest-generated-scope increase between the live modes is shard
2385 (0.965% → 3.148%); the known DRC-filter inner routine `0x025BD28C` also rises
(0.386% → 0.973%). These are disjoint nearest-scope entries, while the broader
ancestry grouping can include descendants: do not add overlapping tables.
Earlier instruction/registration evidence attributes the heavy DRC final
callback `0x025BD190` to about 103,666 guest instructions per call, versus 2,805
for TV. Its six channels/four sections/sample-history loop is real guest work.
The exact codec symbol/algorithm and end-to-end asset lineage remain unproven.

Host mixing alone is a small sampled scope. The next optimization should target
measured guest filter/decoder or callback execution cost while preserving all
registers, memory, filter histories, arithmetic and callback cadence. Earlier
host-bulk and broader dispatch-region experiments did not establish FPS gains;
repeat them only with a new specific hypothesis. Skipping silent DRC channels
without preserving their state is unsafe.

## Separate latest-fix check

Before the current pre-audio control, accepted matched-scene windows compared
the immediately pre-stream-fix full-audio build against repaired full audio:

| Scene | Before stream fix | Stream fix |
| --- | ---: | ---: |
| Port Prisma map, idle | 24.695 | 25.440 FPS |
| Fountain entrance, idle | 17.650 | 18.080 FPS |

This single ordered comparison does not establish an optimization gain, but
shows no observed additional drop from the stream-base fix. Neither control is
the original pre-audio app. The newer fixed2 full-audio rates vary from fixed1;
do not call that variation a newly implemented improvement. Map/gameplay music
has reached these scenes, but its sample-level quality/underruns have not been
revalidated here; title's excellent PCM result does not close that work.

## Artifacts and continuation

Raw evidence, copied saves, scripts and CPU samples stay outside Git under
`/private/tmp/colorsplash-map-gameplay-regression-20261202/`, with a persistent
copy in `~/Library/Application Support/nWiiURecomp/playtests/map-gameplay-regression-2026-12-02/`.
The accepted JSON records byte offsets, wall times, raw FPS, exclusions and
interval histograms; executable/flags are recorded in each live manifest.
No fetch, merge, commit, push or GitHub operation was performed. Existing dirty
source edits are preserved. No runtime implementation tests were repeated
because this block changes only documentation and external playtest scripts.

At the user’s departure checkpoint, **no game is running**. Repaired-stream app
PID **41820** stopped normally on requested SIGTERM, exit **0**. Its last scene
was the confirmed fountain entrance, keyboard control, audio restored, with no
future scripted input or heavy capture/profile mode. Earlier comparison games
are also stopped. The persistent evidence copy has `checkpoint.json`,
`source-uncommitted.patch`, `CONTINUE.md` and `RESUME-PROMPT.md`. A new run can use
`python3 run.py fixed3 fixed` from that persistent folder if the temporary root
is gone; use a fresh unique run name. Verify the colored save-block starting
position and fountain camera again. No stable-30-FPS or whole-game audio-quality
completion is claimed.

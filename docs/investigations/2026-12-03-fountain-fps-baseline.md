# Fountain FPS baseline and next matched test

## Retained code and settings

Use Metal, `color-splash-fast`, `NWIIU_SHADER_OPTIMIZE=1`,
`NWIIU_TEX_SIG_FAST=1`, `NWIIU_AUDIO_WALL_CLOCK=1`, host threads 0,
synchronous rendering, normal 128-record batching and a 30 FPS cap.
Retain repaired music, independent stream bases and Mute/Unmute.
The [audio report](2026-12-02-title-music-stream-handoff.md) records the
title music verification and remaining map/gameplay acceptance.

The exact Metal vertex-register specialization applies to IDs `e88edb54`,
`ca1e7d00` and `d43292a4` when one of two tested converted source fingerprints
matches. Use `NWIIU_MSL_STATIC_VS_REGS=0` to restore the original path.
The differential test matched all 31 float4 output fields for 73,764 vertices.
In the private same-camera A/B, the original windows ran 18.02–18.80 FPS
with p95 of 60.61–69.20 ms. The specialized windows ran 19.70–19.95 FPS
with p95 of 52.13–55.81 ms. A later build of the integrated implementation
confirmed all three paths activated and completed the scripted route.

## Measured baseline

The kept-shader control used full audio and stayed focused through all
three spans. The title bar is a coarse indicator. These rates and timings
come from flip intervals.

| Verified scene | FPS | p95 interval |
| --- | ---: | ---: |
| Fountain entrance | 19.48 | 58.76 ms |
| Scripted walk | 17.43 | 67.97 ms |
| Waterfront stop | 21.40 | 52.51 ms |

A separate profiled walk matched all 18 relative input transitions. Median
scope times per flip were 6.78/8.35 ms for draw preparation, 5.65/7.15 ms for
staging, encoding and submission, and 2.18/3.26 ms for GX2 replay excluding
timed descendants, at the fountain/on the walk respectively. Texture setup
was about 1.67/1.97 ms and uniform setup 1.10/1.34 ms, included in draw
preparation. Earlier pipeline lookup measured about 0.095 ms. CPU scope
times can include GPU waits. At roughly 50 ms per flip, the fountain needs
about 17 ms of savings on the critical path to reach a 33.3 ms interval.

The probe observed 9.69 FPS before the stationary comparison and 9.57 FPS
during a walking CPU sample. Other focused walking reports of 10.61 and
10.85 FPS were outside CPU sampling. Those same spans held about 18.31 and
16.89 FPS in the earlier control. A separate hitch around walk offset 677
recurred at 277.73 and 281.69 ms. The profiled walk also reached 29.87 FPS
over a short window.

## Completed comparisons

- Vblank-wait and 2× MetalFX bypass controls stayed close to 20 FPS. The
  baseline keeps its original pacing and presentation.
- A 1,024-record batch improved the verified waterfront stop from roughly
  20 to 24 FPS. The fountain had no repeatable gain. Direct upload showed
  inconsistent walk frame times and stays experimental.
- Executor diagnostic changes, a three-shard indexed PC lookup, individual
  guest-register lowering, the DRC filter specialization and the integer
  transform at `0x0267FE4C` gave no repeatable fountain FPS gain.
- Earlier exact-index geometry reuse and the extra texture-signature cache
  were neutral or slower. Keep existing direct texture signatures for the
  benchmark. See [renderer preparation](2026-12-03-render-preparation.md).

## Next matched test

Choose one texture or uniform reuse change by verified repeated cost. For
textures, keep validation for changing guest memory and render targets. For
uniforms, prove equivalence to normal packing and binding. Record hits,
misses, invalidation coverage and time saved. Use remaining profiling time
to rank the larger remaining frame costs. Movie work remains deferred.

On the development Mac, the launchers and local evidence are in
`~/Library/Application Support/nWiiURecomp/playtests/three-targets-2026-12-03/`.
Start from `big-targets/FINDINGS.md` and use the kept control manifest
`build-kept.json`. The private launcher copies the save, scripts the input
and starts the FPS watcher. Review the game view at both route endpoints.
Use one game process and alternate mode order across repeats.

Use `route-results.py` for scene comparisons and `fps_watch.py` for the
rolling audit and matched 20-flip walk bins. The watcher emits approximate
one-second windows every 250 ms and flags individual intervals of at least
100 ms. Report averages, p95/p99, the worst interval, short improvements
and regressions, and any overlapping focus loss or CPU profiling. The
implementation, build and first matched setup-reuse run are still pending.

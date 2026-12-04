# Fountain benchmark and slow gameplay attribution

2026-12-04, Apple M4. This investigation used the current XXH3, resident
geometry, deferred MetalFX, 4 ms grace, wall-clock audio and validated shader
configuration. The original fountain save, the completed save and the shader
cache were copied for testing. The existing private route-profile binary was
used for attribution. For promotion decisions, collect another pair with
sampling, per-command timers and Metal signposts off.

## What changes from the fountain to the slow part of the plaza

The scripted run began near the left fountain entrance and passed the
flowerbed beside Peach and Toad before reaching the waterfront. These views
were confirmed on screen at swaps 2198, 3137 and 4629. The 120-frame slow
plaza segment is inside the existing 700-frame walk segment.

| Window | Swaps | Clean FPS | Clean mean / p95 ms | Budget to 33.33 ms |
| --- | --- | ---: | ---: | ---: |
| Fountain, fixed camera | 2125–2624 | 24.63 | 40.60 / 46.14 | 7.27 ms |
| Plaza walk | 2801–3500 | 20.62 | 48.50 / 51.85 | 15.17 ms |
| Slowest 120 frames of the clean plaza walk | 3041–3160 | 19.62 | 50.96 / 58.80 | 17.63 ms |
| Waterfront | 4400–4699 | 29.94 | 33.40 / 33.54 | At the cap |

The clean figures are from the prior index-hash build. A new separate run
captured the workload with timers on. Metal aggregates cover the portion of
each window outside the corresponding process stack sampling interval.

| Diagnostic measure | Fountain | Plaza walk | Waterfront |
| --- | ---: | ---: | ---: |
| Displayed interval, mean ms | 41.10 | 48.80 | 33.58 |
| Metal on-GPU work per drawable, mean ms | 12.73 | 14.84 | 10.95 |
| Metal on-GPU work, p95 ms | 17.15 | 19.02 | 15.86 |
| Metal drawable wait, mean ms | 0.0067 | 0.0069 | 0.0070 |
| Associated command buffers per drawable | 13.00 | 15.19 | 10.00 |
| Renderer draws per frame | 1,201 | 1,483 | 879 |
| Renderer draw scope, ms/frame | 11.14 | 12.17 | 8.18 |
| Graphics share of sampled main-thread weight | 42.1% | 44.4% | 41.9% |
| Generated guest code and executor share | 52.8% | 50.8% | 52.5% |

The clean slow segment is about 11 ms slower than the entrance. Its
diagnostic draw count reaches about 1,582/frame over the complete measured
blocks. The larger GPU workload matters, and the on-GPU work remains well
below the displayed interval. These overlapping scopes and sampled shares
cannot be combined into a time budget. The main-thread capture supports
CPU-side work first. It leaves room for a separate effects-heavy scene to
behave differently.

The profiling run was focused throughout and exited normally. The process
sampling probes perturbed frame times. Timing within the sample windows,
including a 454 ms frame during fountain attachment, is preserved in the raw
log and excluded from the clean comparison. No live shader pipeline
compilation was logged on this replay. The Metal series used 397, 613 and
171 drawables after excluding the sampling intervals.

## Ruddy Road cross-check

The completed-save replay reached the visually confirmed entrance at swap
2464. It held the left stick to the right over the recorded interval from the
prior bridge crossing (swaps 2664–2746). Frame scoring uses
the 2791–3190 window after the recorded input release at swap 2747. The
post-crossing view is identified by the script and approximately 984 draws
per frame, close to the prior visually confirmed view's 988 draws per frame.

| Diagnostic measure | Entrance | After bridge crossing |
| --- | ---: | ---: |
| Displayed interval, mean ms | 37.58 | 38.52 |
| Metal on-GPU work, mean ms | 9.05 | 10.05 |
| Metal on-GPU work, p95 ms | 13.50 | 14.80 |
| Renderer draws/frame | 876 | 984 |
| Renderer draw scope, ms/frame | 7.91 | 8.63 |

At the bridge, generated guest code and executor account for **59.8%** of
main-thread sample weight and graphics accounts for **34.6%**. The same
texture signatures, shader synthesis and checked reads recur. The relative
CPU shares differ from Port Prisma. Optimizing the fountain's draw path
should be tested here before assuming a portable FPS gain. The GPU and swap
metrics outside stack sampling agree with the prior roughly 26 FPS bridge
result. A clean before/after run remains the acceptance measure.

In the latest launch the crossing itself peaked at 54.33 ms, with the shader
journal already informed by earlier visits. The earlier initial crossing
peaked at 645.73 ms, dominated by pipeline handling. Both are diagnostic
observations. The warm steady-state gap persists.

## World-map frame rate

The completed-save map with Ruddy Road selected averaged **27.23 FPS**
(36.73 ms mean, 42.53 ms p95) in the earlier focused diagnostic pass and
**27.52 FPS** (36.34 ms mean, 41.89 ms p95) in the fresh pass. The new
focused slice is swaps 1225–1374, before the focus change at swap 1400.
The two runs used the same diagnostic binary and different cache coverage.
They reproduce sub-30 map performance. A matching profilers-off comparison
with the earlier player build is needed to quantify a regression. Record a
fixed map node and zoom level, then a repeatable pan between nodes.

The new cache copy had 493 journaled pipelines versus 423 on the earlier
launch. The first map render took 389 ms in the newer run, with 0.1 ms in
pipeline handling. The earlier run took 2,584 ms, including 2,036 ms in
pipeline handling. This is an observed repeat launch with a more populated
cache. A controlled cache A/B is still pending. The separate 1.44 s
map-transition stall reproduced within 1.1 ms with negligible pipeline cost
in both runs. The new trace records around 1.37 s in the main guest thread's
inclusive scheduler scope, with 38 ms in file reads. Scope the load and
initialization path around swaps 699–700 before assigning a cause.

## GX2 replay and larger drops

At swap 3094, arena retirement spent 4.98 ms scanning and retiring lists.
Pressure release spent another 4.08 ms returning 35,371 reservations. The
next frame interval was 69.05 ms. This repeats the clean route's pressure
event immediately before a roughly 69 ms frame. On the same diagnostic walk,
retirement took 17.54 ms just before a 77.03 ms frame and 20.74 ms before a
77.60 ms frame. Each of these followed the sampling interval. A 44.75 ms
retirement during process sampling is recorded with its measurement caveat.
The total recorded arena time on the 700-frame walk is 143 ms, equivalent to
about 0.20 ms/frame when spread across the window. Arena work is primarily
a high-percentile target.

Start by measuring scan, stable sort, list destruction, and free-block
coalescing separately. The current pressure scope excludes coalescing.
Retirement costs can rise when the host payload budget requires erasing
thousands of lists. If scan dominates, hoist the bound texture and colour
spans once per sweep, retain the current half-open overlap test, and exclude
active lists. If sorting or destruction dominates, bound background cleanup
work with a synchronous fallback for actual pressure. Preserve replay
ordering, bound payload lifetime, the budget and admission behavior.

## Sustained FPS experiments in priority order

1. **Cut repeated texture and shader preparation.** Texture content
   signatures, checked descriptor reads and the synthetic shader lookup
   appear in both the fountain and moving-plaza samples. The route repeated
   around 2,865 pixel-texture commands per fountain frame and 3,628 on the
   walk. The setter itself used about 0.28 ms/frame in each view. Start
   inside the renderer's texture/descriptor work and the snapshot/hash path
   in shader synthesis, with per-scope counters. Reuse parsed draw inputs
   within a draw first. Across draws, preserve descriptor and program writes,
   render-target dependencies, mip levels, sampler bias and fault behavior.
   Existing high geometry reuse and the flat narrower-key trial make another
   broad geometry-cache change a weaker candidate.
2. **Scale past individually small renderer savings.** Try a retained
   binding and shader preparation recipe with complete lifetime and
   invalidation checks. The current renderer draw scope is about 11 ms at the
   fountain and 12 ms on the walk and includes indispensable work. The plaza
   needs more than 15 ms. Profile matching guest code in the heavy scenes
   before picking a narrowly bounded guest-state lowering trial. Similar
   guest/executor shares suggest an opportunity across views, while prior
   dispatch and single-kernel trials give no basis for assuming a large gain.
3. **Validate first-use pipeline stalls independently.** With the completed
   save, compare route-trained and prior shader journals with the same startup
   settings and record boot-to-play, worst first-visit frames, and warm
   replays. The warm plaza pass completed without a live pipeline build.
   Preserve full draw output and rendering correctness in each variant.

## Acceptance

First, use the visually confirmed fountain for bracketed and reversed clean
comparisons. Require a repeatable improvement in mean frame time with
comparable or better p95 and p99. Re-run the entire plaza walk, warm Ruddy
Road crossing, and a late-game scene or effects-heavy encounter from the
completed save. Include the warm world map and navigation between nodes.
Record slow-frame percentages and retain real stalls for analysis. Use
waterfront and the warm Crimson Tower gate as capped
regression controls. Judge a first-use or arena fix by its corresponding
stall measure as well as by sustained timing. Require normal speed, audio,
visual parity and normal save and transition behavior.

Evidence is under the renderer replay research playtests directory,
`heavy-route/fountain-plaza-attribution/` and
`heavy-route/ruddy-road-attribution/`. They contain frame logs, CPU stack
samples and summaries, `attribution-summary.json`, `metal-summary.json`,
launch settings and exit receipts. Both test games exited with status 0.
The scripts in `heavy-route/` reproduce the capture and scoring.

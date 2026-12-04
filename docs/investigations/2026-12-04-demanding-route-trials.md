# Color Splash renderer, replay and demanding-route trials

The clean reference is the signed XXH3 index-hash build under
`renderer-replay-research-2026-12-04/hash-release/`. The fountain entrance,
plaza route, and completed-save routes use independent save copies. The
shader-cache comparison uses two copies with 2,273 identical non-journal
files. Launch manifests include executable SHA-256, run settings and paths.

## Renderer preparation

Two private variants isolate descriptor reuse and shader input reads.
The first reuses decoded color targets within the synchronous draw and
collects sample tags when the visual trace can consume them. The second
reads a range-checked direct span on synthesis cache hits and keeps the
owned snapshot for synthesis on a miss. Cache keys, shader extent handling
and invalidation are the same as the reference. Startup verification
compared 1,173,453 primary target resolutions and 1,089,814 shader byte
spans, with zero mismatches.

| Variant | Fountain FPS | Mean ms | Mean change vs adjacent controls |
| --- | ---: | ---: | ---: |
| Descriptor reuse | 24.84 | 40.25 | −0.74 ms |
| Direct shader view | 24.55 | 40.73 | −0.52 ms |
| Combined, first window | 24.61 | 40.63 | +0.04 ms |
| Combined, second window | 25.15 | 39.77 | −0.55 ms |

Nine focused 210-frame windows at the verified fountain were taken in
control/descriptor/control/shader/control/combined/control/combined/control
order. Controls ranged from 23.84 to 25.00 FPS. The combined variant was
flat in one bracket and had a small signal in the other. The initial trials
stay private pending reversed comparisons. Preserve the full control tails.

The reversed run reached **25.41 / 25.37 / 25.30 FPS** in its first
three focused 220-frame windows (combined / control / combined), with
mean times of 39.35 / 39.41 / 39.52 ms and p99 of 47.98 / 52.13 / 47.23 ms.
The next control lost focus at swap 3085 and the usage pause ended the run
at swap 3319. The valid windows show essentially flat throughput. Keep
both changes private. The reversed run needs a complete focused bracket
before drawing a conclusion about its p99 signal.

## Shared guest CPU candidate

Earlier route samples identified generated shard 2735 on the fountain,
plaza and Ruddy Road. The first live guest trial bypassed the mode wrapper
because the symbol rename also changed the shard's dispatch registration.
Its windows cannot measure the candidate. The corrected signed build
preserves the registration reference to the wrapper and renames only the
baseline declaration and definition. Its live verification and comparison
were queued when the usage pause took effect. Require live region coverage
and admitted differential cases before interpreting its FPS.

## Clean world-map benchmark and shader journals

The protected build with the completed save held **27.88 FPS** at the
fixed Ruddy Road map node (300 frames, 35.87 ms mean, 41.55 ms p95 and
43.02 ms p99). The four-leg scripted navigation returned **28.28 FPS**
(479 frames, 35.36 ms mean, 41.74 ms p95 and 44.85 ms p99). Both windows
were focused. The fixed node and zoom were verified visually. This
establishes a clean sub-30 baseline for future map comparisons.

With identical shader-cache blobs, the 493-entry journal moved work
into an approximately 12.4 s startup hold. With an empty journal, a 2.15 s
frame before the map transition and 2.40 s at the first map render accounted
for major live stalls. The full journal reduced first map rendering to
368 ms. The separate loading frame at swap 700 was **1.45 s with the
journal** and **1.48 s with an empty journal**. Estimated process startup to
swap 750 was 40.84 s with full prewarm and 36.40 s with the empty journal.
Journal replay improves pacing on first use at the cost of startup time.
These two launches ran in full-journal then empty-journal order.

A third launch used only the **115 records learned through swap 810**
on the empty-journal map run and the same input cache blobs. Its prewarm
hold took 1.80 s and the first map render took 362 ms. Estimated startup
to swap 750 fell to 32.27 s, 8.57 s earlier than full replay and 4.13 s
earlier than empty replay in this sequence. The separate transition still
took 1.45 s. The smaller journal is staged privately for a reversed
comparison and gameplay coverage before any default change.

The load-attribution run sampled guest PC and LR every 500 µs during
startup. In the long map-loading frame, the three most sampled leading
locations were `0243D21C<02212A80` (2,043), `0243D288<02224058`
(1,172), and `0243D40C<02224058` (703). The generated code connects
these to the byte-scanning and comparison logic reached from
`0x0243D100`. It tests byte markers and compares byte ranges using a
CTR loop. The exact resource and number of calls remain unverified.
The sampler increased the frame to 2.73 s. Use the clean 1.45–1.48 s
figures for user-visible timing. The next diagnostic can count calls and
bytes at the two observed callers and time their exclusive intervals.

## Display-list retirement under plaza pressure

The new phase profile reproduced the scripted plaza traversal.
The 700-frame window averaged 21.06 FPS with 51.58 ms p95 and 61.21 ms
p99. The 120-frame slower slice averaged 19.89 FPS. The timings below
come from the same focused run and include the pressure path.

| Swap and operation | Scan ms | Planning ms | Erase ms | Total ms |
| --- | ---: | ---: | ---: | ---: |
| 2880 retirement, 5,146 erased | 1.28 | 1.70 | 19.60 | 22.72 |
| 3000 retirement, 7,704 erased | 1.65 | 1.23 | 32.95 | 36.41 |
| 3075 retirement, 7,588 erased | 1.89 | 1.11 | 20.54 | 24.27 |
| 3075 coalescing, 84,513 free blocks | | | | 7.88 |
| 3098 pressure release, 37,857 blocks | 1.40 | 0.08 | | 3.73 |

Erasure dominates the long sweeps. Coalescing also accounts for a material
part of the pressure path. Scan optimization alone can recover only the
measured scan time. Test changing the interval between crowded sweeps while
keeping the existing 120-swap idle threshold, budget, bound-span test,
and synchronous pressure path.

The sorted descriptor-span lookup passed at least 224,534 live checks
against the existing overlap predicate before the timed route. The median
plaza retirement scan fell from 1.77 to 1.25 ms. Full-route mean changed
from 47.48 to 48.23 ms, p95 from 51.58 to 52.74 ms and frames above
50 ms from 26.7% to 30.7%. The candidate had a 174 ms spike at swap
2905 outside a recorded arena event. Its smaller 3041–3160 slice improved,
while more pressure work occurred earlier. Keep the sorted-span variant
private based on the full route.

The 30-swap crowded retirement interval reduced the maximum retirement
sweep from 36.41 to 14.09 ms. It ran 26 sweeps within the 700-frame window
versus eight control sweeps, with total arena time 169.70 versus 179.87 ms.
The route averaged 22.30 FPS with 13.29% of frames over 50 ms versus
21.06 FPS and 26.71% in the instrumented control. The candidate loaded
the waterfront earlier, lowering the average draws in the full window.
The common early slice (2801–3400) measured 21.89 versus 20.80 FPS and
p99 56.04 versus 61.21 ms, with a 197.51 ms maximum on the candidate.
The full candidate window also contains a 244.43 ms transition frame.
Retirement size is a demonstrated change. The FPS signal needs a
returning control and a repeated run with comparable drawn workload.
The candidate's later waterfront view (swaps 4400–4699) held 29.96 FPS,
33.37 ms mean, 33.43 ms p95 and 34.05 ms p99. The camera was farther
along the waterfront than in the protected run.

## Completed-save cross-checks

All rows use the signed protected index-hash build with full audio. Use
the fountain entrance for matched A/B comparisons and include the restored
fountain as a second, endgame benchmark. With the completed save, enter
Port Prisma from the map, walk down from the flag Toad, and stop where
the rainbow column fills the center of the screen. The clock before the
warm window includes the initial shader compilation. For the castle,
approach Luigi's kart from the plaza steps, accept the ride, and select
Start at Black Bowser's Castle. Follow the red carpet from the entry hall
to the firelit bridge and the double-door platform with the save block.

| View | Swaps | FPS | Mean ms | p95 ms | p99 ms | Over 34 ms | Over 50 ms | Max ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Ruddy Road entrance after focus returned | 2380–2663 | 26.19 | 38.18 | 45.18 | 52.89 | 87.68% | 1.76% | 70.98 |
| Ruddy Road bridge crossing | 2665–2747 | 24.71 | 40.46 | 46.23 | 48.58 | 95.18% | 1.20% | 50.95 |
| Ruddy Road at the end of the bridge | 2850–3149 | 25.34 | 39.47 | 44.85 | 50.02 | 98.33% | 1.00% | 58.55 |
| Restored rainbow fountain, fixed view | 6730–6815 | 16.41 | 60.94 | 72.07 | 81.80 | 100% | 100% | 87.11 |
| Restored rainbow fountain, after Metal capture | 6986–7075 | 15.86 | 63.04 | 70.51 | 73.94 | 100% | 100% | 78.17 |
| Black Bowser's Castle, first entry | 9794–10048 | 24.43 | 40.94 | 34.66 | 69.57 | 5.88% | 1.96% | 1260.93 |
| Black Bowser's Castle, entrance hall | 10220–10393 | 29.99 | 33.34 | 33.39 | 33.41 | 0% | 0% | 33.47 |
| Black Bowser's Castle, first bridge walk | 10753–10940 | 28.88 | 34.62 | 33.41 | 35.71 | 1.06% | 1.06% | 255.97 |
| Black Bowser's Castle, bridge end | 10941–10983 | 29.99 | 33.34 | 33.39 | 33.41 | 0% | 0% | 33.41 |

The initial Ruddy Road window (2350–2499) includes focus recovery at swap
2370. Use the 2380–2663 entrance window. The castle's compilation overlay
was visible during entry and on the first bridge walk. The bridge-end
window covers 43 swaps before the harness shut down. The ride cutscene
also had first-visit compilation and a frame of about 1.7 s.

Between restored-fountain windows, the focused Metal trace covered swaps
6835–6985, with 151 presented frames and no input. Average on-GPU
wall time was **17.48 ms**, the maximum was 20.67 ms, drawable acquisition
averaged 0.007 ms, and the trace counted 17 command buffers per presented
frame. The clean frame intervals remain 61–63 ms, about **28–30 ms** over
the 30 FPS budget. The original entrance remains roughly 7.3 ms over budget
and the moving plaza roughly 15.2 ms. Prioritize CPU draw and replay work
and profile the DRC/audio and other guest costs in this exact restored view
before choosing a shader rewrite. The visible effect and a GPU duration
below the frame budget leave the GPU-only case unproven.

Exact evidence root
`~/Library/Application Support/nWiiURecomp/playtests/renderer-replay-research-2026-12-04/demanding-trials/`.
See `fountain-aba/`, `renderer-reversed/`, `map-warm/`, `map-unlearned/`,
`map-load-pc/`, `map-title-replay/`, `arena-profile/`, `arena-bound/`,
`arena-cadence/`, `ruddy-protected/`, and `shader-seed-receipt.json`.
The pause checkpoint and exact command lines are in `CONTINUE.md` in
that directory. Both the protected run and the stopped reversed run
recorded game exit 0. The protected executable remains the reference.

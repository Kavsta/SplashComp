# Color Splash frame times on demanding routes

2026-12-04, Apple M4. The completed save opened the world map and loaded Ruddy
Road and The Crimson Tower. The archive contained three save members and was
used through an isolated copy. The supplied archive's SHA-256 matched after
play. The new profile run used the current XXH3 geometry key, resident geometry,
deferred MetalFX, 4 ms vsync grace, full wall-clock audio and validated shaders.

## Sustained frame time

FPS is the reciprocal of the mean frame interval. All windows below are
contiguous and focused. The first three rows come from the clean index-hash
build and original fountain seed. The rest come from the completed save and
instrumented build. The new figures establish where to measure again with
diagnostics off. The runs use different saves and routes.

| Scene and interval | Swaps | FPS | Mean ms | p95 ms | p99 ms | Over 50 ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Port Prisma fountain, stationary | 2125–2624 | 24.63 | 40.60 | 46.14 | 51.13 | 2.4% |
| Port Prisma, early part of the walk from the fountain | 2801–3500 | 20.62 | 48.50 | 51.85 | 61.85 | 34.0% |
| Port Prisma waterfront, stationary | 4400–4699 | 29.94 | 33.40 | 33.54 | 34.86 | 0.0% |
| Ruddy Road, stationary past the bridge | 2850–3149 | 25.66 | 38.96 | 43.47 | 47.22 | 0.3% |
| Ruddy Road, repeat crossing plus brief stop on bridge | 5255–5503 | 26.44 | 37.83 | 43.36 | 45.11 | 0.4% |
| Crimson Tower, first walk to the gate | 7343–7466 | 26.23 | 38.12 | 34.11 | 163.11 | 1.6% |
| Crimson Tower, stationary by the gate after the walk | 7467–7644 | 29.72 | 33.65 | 34.01 | 43.20 | 0.0% |

The early plaza walk needs about **15.2 ms/frame** to bring its mean to the
33.33 ms budget. Its worst observed 120-frame window (3041–3160) ran at
**19.62 FPS**, with 50.96 ms mean, 58.80 ms p95 and 63 of 120 frames over
50 ms. Neighboring 120-frame windows also averaged roughly 20 FPS. Use the
full scripted segment for comparisons and the slowest segment for diagnosis.

Ruddy Road's warm bridge view averaged 988 draws/frame and 7.72 ms in the
renderer draw scope, which includes uniform construction and submission, with
another 1.49 ms in the scan scope. The warm tower gate averaged 887 draws/frame,
7.25 ms in draw and 1.32 ms in scan over complete 30-frame diagnostic blocks.
The renderer scope difference is smaller than the frame-time difference.
Measure guest execution and GPU completion on the same route before assigning
the rest of the gap. Confirm equivalent gameplay and separate instrumented
captures from clean timing runs.

## First-visit stalls

The route profile rebuilt 423 journaled pipelines at startup in an 11.11 s
hold. The cache had prior scene coverage, and these stages still encountered
new pipeline variants. The pipeline scope includes lookup and creation work
inside draw handling. Shader translation is separately scoped.

| Event | Swap | Frame ms | Pipeline scope ms | Translation scope ms |
| --- | ---: | ---: | ---: | ---: |
| First world map render | 732 | 2584.1 | 2036.2 | 163.1 |
| Map moving to Ruddy Road | 1167 | 891.0 | 743.7 | 113.0 |
| Ruddy Road entry | 2103 | 655.3 | 519.6 | 94.5 |
| First crossing of the bridge | 2737 | 645.7 | 505.1 | 98.1 |
| Crimson Tower entry | 6895 | 859.9 | 574.8 | 252.3 |
| Crimson Tower walk | 7381 | 443.4 | 363.4 | 51.9 |

The first Ruddy Road crossing (2665–2747) averaged 21.45 FPS and peaked at
645.73 ms. The repeat reached a little farther in two movements with a brief
stop. Its largest interval was 57.20 ms, with 0.1 ms in pipeline handling on
that frame. The warm stationary bridge view still averaged only 25.66 FPS.
The world map transition also had a separate 1444.5 ms interval at swap 700
with 43.3 ms in file reads and negligible pipeline time. It remains unattributed.

## GX2 replay lifetime

Periodic retirement is a tail-latency candidate. Before the first recorded
focus loss, 50 timed sweeps had a 1.71 ms median and 12.85 ms maximum. A
12.85 ms sweep at swap 5671 preceded a 56.65 ms interval. The warm bridge
window had just three sweeps at 1.52–2.18 ms each. In the clean moving plaza
log, a pressure release of 35,401 blocks was reported at swap 3095, near
69.28 and 92.57 ms frames. Its cost was uninstrumented in that run.

## Next experiments

1. Make a clean replay of the scripted 700-frame plaza segment and a clean
   bridge traversal from the completed save. Profile the same moving and
   stationary views with draw preparation, GX2 replay and guest time in
   separate scopes. Capture GPU execution and wait time to distinguish work
   saved on the critical path. Choose the next shader or binding/descriptor
   reuse trial by its measured contribution on those routes.
2. Compare isolated copies of the shader cache with and without journal
   coverage from these routes. Record boot-to-title, entry and first traversal
   stalls. The existing shader cache and prewarm path already support extended
   records with formats and raster state. Measure journal coverage gains before
   trying a smaller, prioritized prewarm set. Track unfinished or missing
   pipelines and validate every drawn pass.
3. Time pressure release on the moving plaza route. If it contributes
   substantially to the slowest frames, test collecting the live bound spans
   once per sweep before scanning replay lists. Preserve all active and bound
   extents. Judge the change on p95, p99 and frames over 50 ms, alongside mean.
4. Extend the completed-save suite to a late-game area and an effects-heavy
   encounter. Keep the near-30 FPS waterfront and tower gate as regression
   controls. Verify rendering, normal game speed, audio and save transitions
   before retaining any change.

## Evidence

Playtest root:
`~/Library/Application Support/nWiiURecomp/playtests/renderer-replay-research-2026-12-04/`.
The original playthrough is `hash-release/route1/game.log` and the new playthrough
is `heavy-route/completed1/game.log`. The signed app and build record are in
`heavy-route/`. Frame scores are stored alongside each log. The completed
save extraction receipt is `heavy-route/completed-save-seed/archive-receipt.json`.
The new playtest exited normally with status 0. Measurements after loss of
focus were excluded from the score windows. Profile changes live only in the
private test build.

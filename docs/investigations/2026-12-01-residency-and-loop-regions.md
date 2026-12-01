# GPU residency and native loop regions — 2026-12-01

## Scope

This follows the [direct-dispatch prototype](2026-12-01-direct-dispatch-prototype.md).
The user requested larger dispatch/execution and GX2 submission improvements.
All pre-existing safety changes are preserved. No remote operation, commit,
push, full shard rebuild, game-file edit or shader-cache deletion occurred.

## Implemented GPU residency experiment

`ResidentGeometryCache` in `nWiiURuntime/include/runtime/resident_geometry.h`
retains independently owned GPU resources for immutable decoded vertex vectors.
`WwhdGpu` now supports persistent per-binding buffer handles instead of requiring
every vertex binding to address the current transient batch buffer.

- Identity is the owned immutable vector, not a guest address, its size or a
  hash. Changed owners get separate resources; mutable/transient streams keep
  ordinary staging. Index data and uniforms remain transient.
- A miss allocates a vertex buffer and records an upload before the first draw
  that binds it. Subsequent batches/frames reuse that buffer without uploading
  its vertex bytes again. Initial misses still use the staging arena as the
  transfer source, so their bytes also occur in that batch's aggregate upload.
- Pending bindings pin cache entries until command submission. LRU eviction
  skips pinned entries and declines admission if no safe space remains.
- The cache is bounded to 64 MiB of source payload / 8,192 entries. Actual GPU
  allocation overhead is not included in that byte count. Ordinary SDL deferred
  destruction protects submitted consumers; owners are released before device
  destruction. Mode changes preserve already queued draws.
- It is opt-in through the existing controller's `resident-geometry` mode.
  Profiles, launchers and the working app's binary remain unchanged.

The GPU backend also reports separate plan/upload/encoding/submit wall times
under stage profiling. These are children of existing draw/backend scopes;
they are not additive to those scopes and do not measure GPU execution time.

### Correctness checks

The extended `gpu_submit_test` checks ownership across batches, pinned eviction,
bounded entry/byte budgets, empty/oversized streams, allocation failure/retry,
distinct owners, recency and release after queued references disappear.
`gpu_stream_test` also passed.

The new opt-in `resident_geometry_render_test` actually rendered with Metal.
Transient and resident paths produced byte-identical images with changing
uniforms/geometry, multiple flushes, mixed transient/resident streams, cache
disable during recording and repeated submissions without readback waits.
The test verifies coloured output and changing images, avoiding blank-frame
equivalence. Default CTest runs explicitly skip it unless
`NWIIU_GPU_RENDER_TEST=1` is supplied.

The first test fixture's geometry change was occluded by earlier same-colour
draws; its distinct-image assertion failed. Giving those earlier draws a
different colour made the geometry test observable. The corrected GPU test
passed. This was a fixture issue, not an observed renderer mismatch.

### Fountain comparisons

The user placed Mario in the same stationary fountain transition view used in
the preceding tests, with focus stable and no input during accepted windows.
Each arm warmed for five seconds and measured for ten seconds. Order:
baseline profile, candidate, baseline profile, candidate, baseline profile.
No compilation or CPU benchmark ran during accepted gameplay windows.

The initial 2,048-entry cache thrashed while holding only ~9 MiB. It incurred
about 100,000 evictions per 30 frames and reduced median FPS from ~15 to
13.23 / 13.13. Baseline was restored immediately after the comparison.

The corrected 8,192-entry bound accommodates the observed ~3,400 stable owners
in ~21.3 MiB. Accepted second-run results:

| Arm | Median FPS | Staged MB/frame | Draw wall ms/frame | Backend wall ms/frame |
| --- | ---: | ---: | ---: | ---: |
| Baseline 1 | 14.975 | 29.65 | 16.14 | 7.46 |
| Resident 1 | 15.000 | 5.27 | 13.74 | 5.13 |
| Baseline 2 | 14.885 | 29.70 | 17.66 | 8.22 |
| Resident 2 | 14.975 | 5.27 | 14.44 | 5.61 |
| Baseline 3 | 14.990 | 29.73 | 16.81 | 7.79 |

MB is decimal. Timing reports cover 30 frames and can straddle a measurement
window boundary; these short runs do not establish a confidence interval.
The corrected cache removed ~82% of staged bytes and roughly 2–3 ms of draw
handling in this scene, **without a demonstrated FPS gain**. Its last resident
windows had zero/seven misses per 30 frames, with no evictions. The user reported
no new visual problems. Movement, area transitions, prolonged memory pressure
and other scenes still require verification before enabling any default.

Baseline phase splits were roughly 0.1 ms planning, 1.4–1.6 ms upload,
2.2–2.4 ms command encoding and 0.1 ms submission per frame. These scopes exclude
recording outside `flush_stream`; the complete backend scope is larger.

The first attempted corrected restart picked up the previous binary before
linking finished. Its hash check caught that; it was stopped before measurement
and the correct binary was relaunched. It is excluded from the table.

## Execution-region prototypes

All execution experiment sources/objects remain outside the repository under
`/private/tmp/colorsplash-resident/`. Production generator/export files were
not modified.

The prototypes preserve the original instruction bodies, target budget checks,
patch/hook/code guards and memory helpers. A region has private CPU state and
publishes it on exit or exception, allowing the host compiler to optimise
across connected blocks without exposing that private object to memory calls.
Current prototypes copy the whole CPU context at entry/exit; they do **not**
implement a sparse guest-register ABI or guarantee host-register placement.

They only use private state with native fast arena memory. Callback-backed hosts
retain the original dispatcher, preserving their per-access CPU visibility.
Only cooperative scheduling has been considered for the gameplay experiment;
concurrent CPU-context mutation and MMIO integration remain acceptance risks.

### Progression and checks

1. A six-block numerical-loop prototype passed 14,040 fast-memory differential
   cases: 4,740 advanced, 1,905 matching fault outcomes. Architectural state,
   exact instruction accounting and mapped memory match the original, including
   short/passed endpoints, near-maximum counters and patch rejection.
2. A whole-128-block variant passed the same starting-state cases but gave a
   weaker single-loop benchmark result. This does not test every entry in that
   whole-shard variant.
3. A graph-based prototype forms bounded strongly connected loop regions, rather
   than treating a shard as a function. Twelve sampled shards contain 54 selected
   regions / 161 selected blocks (regions larger than 32 blocks are declined).
   Unknown transitions retain fallback; an unchanged instruction count stops
   dispatch after guard rejection rather than looping forever.
4. The graph-based version passed **73,728 fast-memory cases** starting at every
   entry in the twelve shards: 29,946 advanced and 8,304 matching fault outcomes.
   Many starting entries use fallback; only 161/1,536 start in selected regions.
5. An additional **198,144 callback-backed compatibility cases** passed using
   the earlier harness. Those primarily validate the fallback, not private-state
   execution. The synthetic fixture uses the previously validated direct-edge
   object. Do not present all these cases as region-execution coverage.

Each benchmark alternates original/candidate order over six paired rounds.
Median candidate/original kernel-time ratios were 0.8825 (six-block), 0.9560
(whole-shard), and 0.63045 (loop-grouped). **These are isolated-kernel results,
not gameplay FPS gains.** The small/whole and loop-grouped harnesses have
different initial-state/memory fixtures; their percentages must not be used as
a controlled ranking between region designs. A matched-input matrix was
subsequently completed; see below. The full register ABI, real gameplay snapshots, interpreter comparison
and function-level region formation have not been implemented.

## Reproduction and current experiment

Temporary root: `/private/tmp/colorsplash-resident/`.

- `live/`: first residency comparison, rejected 2,048-entry limit.
- `live-wide/`: excluded restart with the old binary; no comparison.
- `live-wide-final/`: corrected residency comparison, manifest and hashes,
  `game.log`, `measurement.json`. That process closed normally with exit 0.
- `region/`, `region-wide/`: private-state prototypes and bounded harness logs.
- `scc/`: graph-region sources, facts, object compilation results, `fast.log`,
  `callbacks.log` and `test-status.json`.
- `scc-game/`: twelve temporary replacement shard objects and a temporary renderer
  include copy. It has a separate runner and live controller. The original
  dispatchers remain available in this binary as `baseline_dispatch_NNNN`.
- `build_scc_runner.py`: reuses all other existing objects. The twelve-shard
  compile plus entry-point compile/link took about 15 seconds, not a full build.

The temporary runner starts with execution experiments off. Its controller
additionally accepts `execution-region` (CPU regions only) and `resident-region`
(CPU regions plus GPU residency). These modes exist only in the temporary
include/object experiment, not the production renderer/controller.

The user returned to the confirmed stationary fountain view and completed the
limited-runner comparison. Preserve shader caches and saves; test roots are
disposable copies of the supplied seed.

## Completed loop-region gameplay comparison

Same binary, same stationary scene, five-second warmup and ten-second windows;
all windows were focused and free of input/focus changes:

| Arm | Median FPS | Staged MB/frame | Draw wall ms/frame | Backend wall ms/frame |
| --- | ---: | ---: | ---: | ---: |
| Baseline 1 | 14.980 | 29.65 | 16.16 | 7.51 |
| Execution regions | 14.980 | 29.69 | 16.32 | 7.54 |
| Baseline 2 | 14.970 | 29.70 | 16.58 | 7.70 |
| Regions + GPU residency | 14.980 | 5.28 | 14.22 | 5.53 |
| Baseline 3 | 14.985 | 29.73 | 16.56 | 7.71 |

There is **no demonstrated gameplay FPS gain** from either limited CPU regions
or the combined path. Residency's draw-time/traffic saving persists. This is
one stationary scene, not movement, transition or whole-game acceptance. The
user reported no new visual or audio problems during this comparison.

The controller was restored to `baseline`. After the CPU profiles below, the
test process was closed deliberately with SIGTERM and its wrapper recorded
exit 0. The final log reports an instruction-budget stop, zero missing HLE
imports and no guest-fault/arena-exhaustion marker. That budget-stop text is
shutdown reporting, not a newly discovered crash. No game remains running.

Artifacts: `scc-game/live/measurement.json`, `summary.json`, `game.log`,
`manifest.json`, `sample-baseline.txt`, `sample-regions.txt` and `samples.json`.

## Matched-input kernel matrix

The earlier prototypes' differing fixtures were resolved by testing all three
on the same two memory/FP-state fixtures, six paired rounds each. Each arm uses
100,000 invocations with the same starting context and quota; CPU setup is
precomputed outside timing. Checksums, final complete CPU state and mapped
memory match. The game was stopped before this benchmark. The bounded run
completed in about 5.6 seconds.

| Variant | Fixture 0 candidate/original median | Fixture 1 candidate/original median |
| --- | ---: | ---: |
| Six-block private-state region | 0.88830 | 0.62515 |
| Whole-shard private state | 0.98425 | 0.97580 |
| Loop-grouped private state | 1.01015 | 0.69745 |

Thus the loop-grouped gain is **input/path dependent**, with a neutral/slightly
slower result on fixture 0. Its earlier ~37% kernel reduction is not evidence
of a representative reduction, superiority over the smaller region, or a
reason to change game defaults. The small region helps both fixtures but has
not been independently measured in gameplay. These remain short synthetic
state fixtures over real guest instructions, not real-game state captures.

Artifacts: `matrix/compare.cpp`, `build_and_run.py`, `results.log`, `summary.json`
and `status.json`. Original prototype results are retained as historical data.

## Short CPU profiles and remaining scope

Two three-second host samples were collected after timed FPS windows, using
matching stage-profile/region timing settings and the same scene. Both tools
exited successfully. The region sample includes
`dispatch_recompiled_blocks_2385`, while prominent paths still execute
`baseline_dispatch_2735`, `baseline_dispatch_1699` and other original
dispatchers. The enabled controller mode is also recorded in the game log.
This confirms the temporary path is present/used, but does not measure the
share of instructions executed inside regions. Only 161/1,536 blocks in the
twelve selected shards start in selected regions; this is not whole-program
execution coverage. Straight-line/function paths remain important candidates.

Replay, render-memory reads, signatures, allocations and copying also appear.
The sampling windows differ in total sample counts; do not compare raw counts
as milliseconds, add inclusive stacks, or infer a precise bottleneck fraction.

For `Executor::run_slice`, a separately compiled line-table object has a
byte-identical complete `__text` section to the linked runtime object (82,732
bytes; provenance in `executor-provenance.json`). Two prominent displayed
offsets map to call boundaries:

- `+3884`: return from `native->thunk`, source call at `executor.cpp:1483`.
- `+5328`: return from the HLE handler, source call at `executor.cpp:1618`.

These parent-stack offsets are **not a measurement of lookup/dispatch overhead**.
They must not be used to justify rewriting the executor's maps or diagnostics
without more specific evidence. A local read-only check found no LLVM/region
backend files or local branch in `/Users/kavi/nWiiURecomp`; the AGENTS reference
to another upstream branch does not make that implementation locally available.
No GitHub contact was made to obtain it.

## Next priorities

- The limited region/combined comparison and matched-input matrix are complete;
  neither justifies promoting the current CPU prototype.
- Investigate broader function/straight-line region formation and measure actual
  entry/exit transitions or instruction coverage before a general rewrite.
- Use actual game-state replay or interpreter differential checks to validate
  broader state publication, not only the synthetic kernel fixtures.
- Extend function/region formation and state publication only where measured
  hot-loop evidence supports it. Keep callback and exception behaviour intact.
- GPU residency is useful infrastructure with a measured CPU-time saving, but
  has not solved the fountain's 30 FPS target. Keep it opt-in pending broader
  scene, movement and lifetime validation.

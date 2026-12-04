# Finding the remaining fountain frame time, 2026-12-04

The retained fountain winner averages approximately **42.3 ms / 23.6 FPS** at
the fixed left-entrance camera. Reaching 30 FPS requires **8.96 ms less elapsed
time per frame**, a 21.2% frame-time reduction or 26.9% throughput increase.
The strongest targets are work repeated across draws and guest blocks. No
tested change in this investigation has demonstrated that remaining saving.

**Gameplay work is stopped at the user's request.** The last game stopped
normally, exit zero; the process check finds no game running. No game was
launched, implementation changed, or FPS experiment started after that request.
The analysis below uses existing captures, completed earlier trials, and a
read-only source audit. Future experiments here are recommendations, not runs
queued to resume automatically.

The production source and winner executable are unchanged by this
investigation. Preserve residency, deferred MetalFX presentation, 4 ms vsync
grace, full repaired wall-clock audio, and the validated shader work. The
winner's inner executable SHA-256 remains
`2ae41cb37fc2273a842d347d276541b37480e655aa67983f797a953eb0b1ce2b`.

## What the current evidence measures

Normal-launch winner acceptance was 23.646 FPS, mean 42.290 ms, p95 45.128 ms.
That window has camera/focus checks at its endpoints, rather than a continuous
focus logger. Separate controlled current-build comparisons generally run at
23–24 FPS. Waterfront acceptance was 29.865 FPS; that does not establish the
same performance at the fountain. See the [integration report](2026-12-04-fountain-performance-followthrough.md).

A fresh eight-second main-thread sample of the winner contains 4,711 exclusive
observations. The table allocates its 42.290 ms mean interval in proportion to
those samples. **These are sizing estimates, not measured wall-time scopes,
recoverable savings, or a CPU/GPU timeline.**

| Main-thread category | Sample share | Frame-equivalent allocation |
| --- | ---: | ---: |
| Generated guest code + executor | 54.0% | 22.82 ms |
| Renderer draw preparation | 17.3% | 7.33 ms |
| GX2 replay and state | 14.0% | 5.92 ms |
| Metal batch encoding/submission | 6.0% | 2.52 ms |
| Other renderer/presentation | 3.9% | 1.66 ms |
| Other host work, direct host audio, waits | 4.8% | 2.04 ms |

Guest audio functions are included in generated guest code. The small direct
host-audio category is **not** a measurement of total audio cost. A separate
seven-second Time Profiler capture corroborates the hot mechanisms; its sample
weights must not be added to this table or to older instrumented scopes.

For scale, closing the gap through guest code alone would require removing
about 39% of its estimated allocation. Through graphics-related CPU work alone,
about 51%. A hypothetical 20% guest reduction plus 25% graphics CPU reduction
would approximately cover the gap. Those percentages size the problem; they
are not forecasts. A tiny single-function optimization cannot substitute for
a broad reduction.

## First target: repeat less CPU work for each draw

This combines the approximately 7.3 ms preparation and 5.9 ms GX2 categories.
There are specific repeated operations still present after GPU residency:

1. **Index identity still copies and hashes bytes.**
   [`prep_draw_key`](../../nWiiURuntime/include/runtime/wwhd_renderer.h#L3193)
   asks for a flat index span, otherwise copies up to 4 MiB into scratch and
   hashes the bytes. Despite its old “profile only” comment, this key is also
   used by normal `NWIIU_PREP_DRAW=1` reuse at line 3706. The synchronous
   [`RenderMemory::flat_span`](../../nWiiURuntime/include/runtime/async_render.h#L367)
   forwards to `GuestMemory::flat_span`, which only accepts the external flat
   mapping. The normal standalone fast arena is initialized separately and
   does not set `flat_base_`. Thus fast arena access does not make this key's
   copy disappear. Prepared-record hits additionally validate source spans.
   Time Profiler puts 2.1% of running main-thread weight directly in
   `KeyBuilder::bytes`, about 0.9 ms on the illustrative frame budget.

   The smallest candidate is a checked page visitor for the existing exact
   hash, using the already available `visit_bytes` abstraction and preserving
   cross-page/fault behavior. That removes a scratch copy; it does not eliminate
   hashing or prove a substantial FPS gain. The larger candidate is reliable
   write invalidation so unchanged inputs need not be scanned again.

2. **Shader synthesis still allocates/copies before a cache hit.**
   The vector-by-value synthesis lambda in
   [`gx2_runtime.cpp`](../../nWiiURuntime/src/gx2_runtime.cpp#L3365)
   allocates `code`, reads the program, and hashes it before checking
   `NWIIU_SYNTH_FAST`'s content cache. This matches a prominent sampled lambda
   signature, about 1.8% of Time Profiler's running weight. The flag is already
   enabled; enabling it again is not a new optimization. Reuse needs owned
   shader bytes or proven source versions, not just a shader address: the code
   explicitly handles guest programs being rewritten after a queued draw.

3. **Uniforms travel through several CPU containers on every draw.**
   [`gpu_uniforms`](../../nWiiURuntime/include/runtime/wwhd_renderer.h#L2274)
   starts by inserting the complete 1,024-word register array for each shader
   stage, then appends referenced guest uniform data. That is 8 KiB for the two
   register arrays before appended data. At roughly 1,200 ordinary draws,
   this alone implies roughly 9.8 MB of register-word construction per frame.
   [`stage_uniform`](../../nWiiURuntime/include/runtime/wwhd_gpu.h#L1898)
   copies the results again. Stream encoding then pushes fragment and vertex
   uniform data for each recorded draw/subdraw at lines 1234–1241.

   Investigate immutable uniform payloads shared within a batch and explicit
   state revisions, followed by compact layouts for registers a translated
   shader actually uses. Compact layouts require matching translator/shader
   changes: the current fragment layout pads to the fixed `c[256]` offset.
   Any skipped push must respect SDL command-buffer and shader-stage state
   lifetime. A reserve call alone does not remove these copies.

4. **Display-list replay reconstructs state and guest payloads.**
   [`replay_display_list`](../../nWiiURuntime/src/gx2_runtime.cpp#L2422)
   writes recorded payloads back into guest memory, then often constructs a
   temporary `CPUContext` and invokes a generic handler. Typed replay already
   exists for ten command types. Its earlier approximately 41% command-count
   coverage produced no demonstrated fountain FPS gain, so repeating that
   toggle is low value. A useful next analysis would attribute self time,
   payload bytes and allocations by command type, then eliminate a measured
   expensive replay/construction path with complete dependencies and fallback.

The shared larger design is **versioned input ownership and reusable draw
recipes**, spanning index/vertex inputs, shader descriptors/programs and
uniforms. GPU residency removes repeat uploads of a decoded stream; it does
not by itself make CPU validation and construction free.

One design worth evaluating is watching only pages backing cached resources.
The current fast arena already tests a per-page `FastWrite` permission bit on
stores. A watched page could clear that bit, let the first write enter the
existing slow path, invalidate its resource versions, and then restore fast
writes until rearmed. This is an unimplemented hypothesis, not permission to
skip validation. It needs an audit of ordinary stores, bulk writes,
`checked_span`/`mark_written`, atomic operations, page touching, remaps and GPU
writeback. Partial writes before a fault and concurrent producers must remain
correct; unsupported memory modes need the original path. Page-sized false
invalidations and frequently rewritten identical bytes may limit the benefit.

**Required evidence:** count scans/copies and bytes by purpose, cache hits that
still scan, uniform payload equality/revisions, and replay command self costs.
Prove exact output, mutations between consecutive draws, faults, and ownership
through GPU completion. Then measure elapsed frame time. The current profile
supports a multi-millisecond target here, but does not establish how much of
the approximately 13.3 ms preparation/GX2 allocation can actually be removed.

## Second target: reduce guest overhead across many blocks

The fresh native capture is diffuse. The largest directly resolved routine,
`0x025BD190`, has 63 of 7,302 main-thread running-weight samples, about 0.9%.
Its DRC filter loop includes `0x025BD28C`; other resolved hot routines include
`0x0259D5DC` and integer routine `0x0267FE4C`. An exact semantic identity is not
established for every numeric routine. These are direct resolved samples,
not inclusive routine costs; much dispatcher weight remains unattributed.

Byte-matched mapping of 46 hot shards assigns 478 sample weights to PC
selection and 121 to budget checks: together 8.2% of the main-thread capture,
or about 3.5 ms of illustrative frame allocation. Another 451 weights are
ambiguous dispatcher work, and 1,229 dispatcher weights are outside that
mapping. These buckets are disjoint; none is automatically removable.

The generator's
[`shard dispatcher`](../../nWiiURecomp/src/project_generator.cpp#L725)
selects on PC, checks patches and the instruction budget, invokes a translated
block, and repeats. Cross-shard exits return through the
[`executor`](../../nWiiURuntime/src/executor.cpp#L1460).
Instruction semantics also update guest state and accounting. Source-level
`++instruction_count` does not establish one machine store per guest
instruction; inspect emitted code before promising savings.

The larger candidate is genuine per-register scalar state across useful hot
regions, fewer PC selections, and amortized accounting with exact publication
at exits, HLE calls, patches, faults and budget boundaries. Copying a whole
`CPUContext` or requesting more inlining does not ensure its registers remain
in host registers. Memory checks and aliasing also need to be measured; a
faster body with the same entry/exit overhead can remain FPS-neutral.

### Completed CPU trials before gameplay was stopped

All candidates below remain private. None was promoted to the winner.

| Candidate | Correctness evidence | Fountain result / decision |
| --- | --- | --- |
| Exact scalar DRC filter | 204,812 differential cases; 4,096 boundary scenarios; 64 live comparisons | +0.019 FPS against adjacent controls; p95 +0.840 ms. Reject. |
| Resumable integer transform | 1,255 cases, including 1,123 entry/budget slices; 64 live comparisons | +0.031 FPS; p95 +0.161 ms. Reject. |
| Both numerical kernels | Same validated implementations | +0.083 FPS; p95 +0.865 ms. Reject. |
| Local full-context transform | Differential and 64 live comparisons | −0.012 FPS; no tail improvement. Reject. |
| Higher inlining threshold across 48 hot shards | 192 live comparisons, 84,872 guest instructions | Three reversed checks: −0.042 / −0.014 / −0.164 FPS; p95 worse each time. Reject. |
| Integer-only cached regions, 34 pieces / 31 functions / 878 blocks | 18,588 cases including 4,705 matching faults; 192 live comparisons, 34 region admissions | One clean candidate 23.127 FPS versus preceding 23.482 baseline. Returning control lost focus; comparison incomplete. No gain established. |
| Dense PC lookup with constant-PC rematerialization, 48 shards | Exhaustive lookup-boundary checks and 18,588 differential cases | Never launched. Correctness evidence only; FPS unknown. |

The initial mixed floating-point region prototype failed host FP-exception
equivalence and was excluded before live use. Strict compiler FP flags did not
repair that mismatch. The integer-only version uses the original path for
excluded floating code. Unit-test counts include fallback entries; they do not
mean every tested entry executed a cached region.

The numerical and inlining FPS windows used eight seconds settling plus
twenty seconds measurement, interleaved same-process controls, full audio,
fixed fountain camera, and continuous focus/input/mode checks. No build or
profiler ran during accepted FPS windows. Focus-lost region windows are
excluded. Faster isolated kernels are not evidence of faster frames, and
some kernel microbenchmarks overlapped other work; do not quote their speed
ratios as clean throughput measurements.

**Required evidence for another compiler change:** assembly-confirmed removed
loads/stores/selections, substantial executed coverage in the current scene,
exact state/budget/fault/FP equivalence, and repeatable whole-frame gains. The
existing dense variant is an untimed candidate, not a reason to resume play
without a new user instruction.

## Third target: overlap guest execution and renderer CPU work

This has a larger critical-path ceiling than another tiny kernel, but is a
structural project. The existing async mode puts guest execution/capture on a
worker and keeps SDL rendering on the main thread; it does not parallelize
arbitrary guest threads. See
[`async_record`](../../nWiiURuntime/include/runtime/wwhd_renderer.h#L7355)
and [`async_service`](../../nWiiURuntime/include/runtime/wwhd_renderer.h#L7564).

The source audit finds three obstacles to an ordinary async toggle:

- `command->resident_geometry` is set only from the live experiment enum at
  line 7381. Unlike synchronous `execute`, it does not resolve the profile's
  `NWIIU_RESIDENT_GEOMETRY` gate. A normal async launch therefore loses the
  winner's residency setting.
- `prep_reuse_allowed` explicitly rejects async rendering at line 3284, so
  the normal prepared-draw reuse path is also lost.
- Each command copies `Gx2State` and snapshots guest inputs. The state alone
  contains the two 4 KiB uniform register arrays. Earlier isolated async
  controls also lost GPU surface shortcuts and fell to approximately 10 FPS;
  a private owner-thread surface-request prototype recovered approximately
  16–17 FPS but still lost to its matched normal 17.8–18.0 FPS controls.
  Those are historical comparisons, not predictions for the current winner.

The old snapshot experiments reduced reported capture traffic substantially,
but byte counts omit validation/ownership work and did not prove a win. The
queue has frame-level backpressure; bounds on retained bytes and command count
must also be audited. More queued frames can increase latency and memory use.

The budget is tight because GX2 replay remains on the guest worker. Using the
sample allocation only as a sizing model, guest/executor 22.8 ms + GX2 5.9 ms +
other host/audio approximately 1.9 ms already totals **30.6 ms**. To fit 33.3 ms,
new capture, synchronization and waiting would have only about **2.7 ms**.
Approximately 11.5 ms of renderer preparation/encoding/presentation might
overlap, but all 17 ms of graphics-related CPU work cannot simply be subtracted.
Real pipeline timing is needed; GPU execution and queues add dependencies.

A viable design needs immutable shared inputs/draw recipes, parity with
residency and prepared-draw reuse, correct owner-thread GPU surface operations,
bounded queues and cheap synchronization. Reducing replay/preparation first
helps both synchronous performance and this later pipeline. This is the
largest architectural option, but current async is a regression, not an
available 9 ms switch.

## GPU work and capacity cuts: useful for heavier scenes

The labeled current-build capture contains 167 complete fountain swaps. The
largest 1280×720 five-color/depth pass group records 4.624 ms vertex and
2.715 ms fragment active time per flip. Pair `d43292a4 / 300f0bc1` accounts for
about 71% of submitted indices and 67% of draws in that group. These are work
shares, **not** that pair's elapsed time. The vertex shader is already one of
the retained exact-source specializations.

Across labeled scene passes, vertex/fragment active unions are 7.115 / 6.984 ms
per flip. Stages overlap, so do not add them, subtract them from the CPU budget,
or interpret the trace's app-active percentage as physical GPU utilization.
The current CPU sample has little waiting; together these observations favor
CPU work as the first fountain target, without proving that GPU dependencies
never constrain a frame.

Over 150 nearby steady swaps, `GPU-STAGE` reports approximately 1,203 draws,
10 submitted batches, 45.8 render passes and 5.27 MB of staged arena uploads
per frame. This uploaded counter excludes uniform pushes and other texture/
presentation traffic; it is not total GPU traffic. The profile's 128-record
limit is consistent with ten batches, but the log does not identify every
flush's cause. Full state/dependency evidence is required before merging them.

For demanding areas, collect pass-end reasons and all attachment identities,
including every MRT and depth target. Distinguish capacity cuts from sampling,
clear/copy, mutations, readback and real target changes. Keep a pass open across
artificial cuts only when ordering and lifetimes permit. The stream planner
already merges compatible work inside a batch. Merely increasing the batch
limit is not a new dependency-aware optimization, and later submission can
reduce useful CPU/GPU overlap.

Shader layout/ALU work, render-pass stores and attachment traffic become more
valuable when a heavier scene is GPU-bound. Per-pipeline timing or equivalent
isolation is needed before another targeted shader rewrite. No current capture
of a more demanding area establishes its bottleneck, so a fountain win must
not be advertised as a universal one.

## Recommended sequence when gameplay work is resumed

1. Instrument the current winner's repeated draw costs: index/vertex/shader
   scans, replay copies/allocations, uniform bytes and pass-end reasons. Use
   exclusive scopes and separate diagnostics runs from FPS controls.
2. Remove one measured repeated preparation path, prove invalidation and
   output, and compare it against the unchanged winner. Prioritize broad reuse
   before another tiny numerical kernel. Do not combine speculative changes
   before their individual effect is known.
3. Pursue broad guest dispatch/register changes with demonstrated executed
   coverage. Dense lookup is correct in bounded tests but still untimed;
   integer regions have not established a gain; inlining and the numerical
   kernels above should stay rejected.
4. Reassess async only after restoring feature parity and budgeting capture
   plus surface synchronization. Measure both thread critical paths rather
   than assuming spare cores translate into proportional FPS.
5. Validate the retained winner at the fixed fountain, the route transition,
   and a demonstrably heavier area. Follow the CPU/GPU bottleneck in each.

Keep/revert decisions should use repeated reversed controls and long clean
windows: FPS/mean interval, p95/p99, maximum, percentages over 34 and 50 ms,
full audio, and visual/guest correctness. Record power/focus/camera/settings
and compilation events. Require a gain larger than control variation without
tail, audio or rendering regressions; preserve the known-good app for every
comparison. Thirty FPS needs a sustained 33.3 ms frame budget, not occasional highs. An
uncapped work budget around 30 ms would provide useful headroom; that is an
engineering target, not a current measured result.

## Evidence and preservation

Private current evidence root:
`~/Library/Application Support/nWiiURecomp/playtests/guest-cpu-2026-12-04/`.

- `winner-cpu.txt/json`, `numerical1/native-cpu.trace`, `native-time.json`, and
  its profile receipt: fresh current CPU evidence.
- `mapping/guest-blocks.json`, `ranked-routines.json`: byte-matched attribution;
  incomplete dispatcher/routine coverage is retained explicitly.
- `numerical2/decision.json`, `inline-trial/inline1/decision.json`, differential
  logs and live proofs: rejected trials completed before the scope change.
- `region-trial/region1/fountain-comparison.json`: incomplete reversed test,
  with invalid focus windows marked; `dense-trial/` has no gameplay evidence.
- `frame-budget-investigation.json`: reproducible arithmetic and staged-byte
  aggregation; `stopped-gameplay.json`: graceful shutdown receipt.
- `starting-state.json` and `investigation-preservation.json`: file/app hashes
  and final process check. Only this report, the documentation index, backlog
  and current handoff are intentionally updated.

The preceding evidence root, `performance-followthrough-2026-12-04/`, contains
the winner manifest, normal-launch acceptance, labeled GPU capture and raw
`GPU-STAGE` reports. Raw captures, game-derived code and private applications
stay outside Git. No new build, gameplay run, commit, push, remote fetch or
power-setting change was performed after the investigation-only request.

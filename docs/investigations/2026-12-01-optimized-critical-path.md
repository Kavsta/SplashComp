# Optimized fountain CPU/GPU profile — 2026-12-01

## Result and next engineering target

The retained optimized build still presents approximately **20 FPS** in the
visually confirmed left fountain entrance. The new measurements point to the
**CPU graphics/guest pipeline**, rather than insufficient GPU execution
throughput alone, as the next substantial target in this view.

Choose roadmap **B1: prepared graphics commands and reusable draw recipes**.
Start with a bounded typed replay path for frequent recorded state/shader
commands, retaining the generic handler fallback. Extend preparation across
binding/uniform/resource resolution only where dependencies are explicit. This
is a plan to remove repeated processing stages, not another smaller vertex-copy
experiment. No new runtime implementation or FPS gain was produced this turn.

True per-register function lowering (track C) remains the other large target:
generated code and executor leaves together account for roughly 45% of sampled
main-thread activity. The graphics preparation work is broader than ABI setup
alone; removing just CPUContext initialization will not establish 30 FPS.

## Control and scene

- Reused the canonical, separately linked shader-validation app; no new build.
- `NWIIU_SHADER_OPTIMIZE=1`, synchronous shaders, `color-splash-fast`, Metal,
  host threads **0**, async rendering **0**, existing 30 FPS cap and timing.
- Existing warm shader cache and held prewarm. This launch prewarmed 412
  pipelines in about 10.1 seconds, first frame about 10.5 seconds. This is not
  a controlled startup comparison with the preceding launch.
- Homebrew SDL 3.4.20, native-handle integration `patched=0`, scene 1280×720,
  MetalFX output 2560×1440. Existing debug-device behavior was retained.
- A fresh copy of the post-fountain save seed; authoritative saves untouched.
- From the visibly confirmed save block: S for 1.33 seconds, then D for 2 seconds
  **once**. Visually confirmed the usual left fountain entrance. No further
  movement during measurement. No shader compilation in the measured windows.
- Live controller stayed `baseline`: complete rendering, optimized fragments,
  no reduced-rendering probe or CPU-region sidecar. Focus changes were logged.

The first eight-second check lost/regained focus and is discarded. The clean
eight-second check after Instruments recording had no focus or input changes:
median **19.965 FPS**, range **19.65–20.09**. The profile is of one stationary
view; it does not replace movement, introduction, movie or transition tests.

## Clean per-frame Metal metrics

Apple's installed `metalperftrace` captured the clean post-recording interval.
The layer aggregate contains 160 presented frames and 2,080 command buffers
(13 buffers/frame); the per-drawable timeline contains 159 intervals.

| Metric reported by the tool | Mean | Median / tail where available |
| --- | --- | --- |
| Frame-on-glass interval | 50.10 ms | 50.00 ms median; 58.33 ms p95 |
| On-GPU wall time | 16.66 ms | 16.47 ms median; 19.47 ms p95; 23.20 ms maximum |
| CPU end-to-end interval | 43.11 ms | 42.71 ms median; 46.26 ms p95 |
| Next drawable wait | 0.0066 ms | 0.0110 ms maximum |

These metric scopes **overlap**. CPU end-to-end is not isolated active CPU
execution. Do not subtract 16.66 from 50.10 and call the remainder CPU work,
or add CPU and GPU end-to-end scopes into a frame budget. The tool also reports
GPU end-to-end around 44.02 ms: that includes the span across command buffers,
not 44 ms of continuously busy GPU execution. Its separate completion/on-glass
intervals are not additional independent costs.

Application pace logs in the clean window report zero explicit cap sleep per
flip, time ratio 1.000, and roughly 1.3–2.7 ms idle sleep per flip. They do not
support relaxing the cap or changing the game clock as the next optimization.

## CPU/GPU system trace

`xctrace` Game Performance successfully attached to PID 27107. Although 12
seconds was requested, the trace TOC says 10 seconds; exported samples cover
trace-relative 5.606–10.000 seconds, approximately **4.394 seconds**. The whole
record command took 43.8 seconds including attachment/saving. Its whole-command
19.07 FPS median is **not** the FPS of the actual sampled interval and must not
be used as a matched performance comparison.

Time Profiler recorded waiting threads off. There are 4,437 running samples
across all app threads; 4,100 main-thread samples each carry 1 ms statistical
weight. This suggests the main thread was active for most of the sampled span,
but remains a statistical, instrumented estimate.

Each main-thread sample was assigned to one category only. Renderer descendants
were excluded from GX2 replay and executor parents to avoid inclusive counting.

| Disjoint main-thread category | Sample weight | Share of main samples |
| --- | --- | --- |
| Generated guest-code leaves | 1,612 ms | 39.3% |
| Renderer draw descendants | 1,301 ms | 31.7% |
| GX2 outside renderer draw/presentation | 649 ms | 15.8% |
| Executor leaves | 232 ms | 5.7% |
| Scan/presentation descendants | 139 ms | 3.4% |
| Other runtime/guest descendants | 135 ms | 3.3% |
| Event pump | 32 ms | 0.8% |

Graphics draw, GX2 and presentation together account for **51.0%**. Generated
guest/executor leaves together are **45.0%**. These are sampled CPU shares, not
instruction coverage or claimed milliseconds recoverable per unprofiled frame.
Do not assign an entire dispatch shard to the first guest function in its file.

Within the 1,301 ms renderer category, mutually exclusive nearest-scope groups
are: backend staging/encoding 596 ms, prepared draw/stream lookup 236 ms,
texture resolution/validation 193 ms, uniform construction 104 ms, other draw
work 172 ms. Parameter type names were excluded when identifying scope owners.
Backend descendants include 310 ms under `flush_stream` and 148 ms under
`stage_vertex`; neither number is exclusively driver cost.

`memmove` leaves total 531 ms on the main thread, with distinct contexts:
142 ms staging vertices, 98 ms in stream flush, 73 ms in texture content
validation, and smaller uniform/replay copies. Treating all copies as vertex
snapshots would select the wrong intervention. Existing small reuse experiments
already reduced traffic without demonstrating an FPS benefit.

For the app's top-level active GPU intervals, union across stages is 1.271
seconds over a 4.366-second GPU observation span, approximately 29% busy.
Vertex/fragment/compute unions overlap and must not be summed. The clean
per-frame GPU metrics above are a separate interval, not interchangeable with
these instrumented numbers. Both support examining CPU command production
before another broad shader rewrite.

## Source-grounded prototype boundary

1. `nWiiURuntime/src/gx2_runtime.cpp:2324` replays cached lists but still creates
   a CPUContext per command (`:2407`), restores arguments, writes replay
   payloads (`:2437`) and calls generic HLE handlers (`:2451`). Cache existence
   does not eliminate this work.
2. Raw patched shader-list handling reads list words and invokes the pure PM4
   decoder on each application (`:3089–3095`). Shader synthesis (`:3247`)
   allocates/reads program bytes before its fast lookup. Dynamic shader buffers
   are rewritten: neither a guest address nor a hash alone proves immutability.
3. Renderer preparation still resolves bindings, uniforms and texture content
   around heavily reused geometry. The clean-window draw log reports roughly
   1,211 draws/frame and a prepared-geometry hit rate of 98.5%; another geometry
   cache is not the missing architectural layer.
4. `wwhd_gpu.h:1067` stages/uploads/encodes/submits whole stream chunks;
   `:1920` may end them at capacity. Pass/lifetime work B2 remains available,
   but current GPU utilization does not justify making it the first rewrite.

First proof: share a typed state application between normal HLE handling and
eligible recorded replay, without reconstructing guest ABI arguments for every
eligible command. Identify a frequent state/shader family with command counters
or existing replay attribution before widening it. Keep all other commands on
the original path. Measure the removed scopes separately from renderer children.

Correctness must cover nested/partial lists, descriptor and program mutation,
shader patches, fault PC/address/order, payload ownership and pending draws.
Preserve observable replay memory writes until their elision is proven safe;
validate equivalent state/output when bypassing generic handlers. No global
write-generation scheme currently covers every generated direct store, so
address-only reuse or incomplete dirty bits are unsafe. Follow with one short,
same-scene full-rendering comparison before another broad build.

This system trace is **not a full Metal frame/shader capture**. It does not
identify expensive final shader families or establish per-pipeline ALU/texture
limiters. That part of the original roadmap's capture request remains pending
if track A is selected again. There is enough evidence to select the CPU-side
bounded proof without inventing shader costs.

## Artifacts and final state

Local-only root: `/private/tmp/colorsplash-optimized-profile-20261201`.
Relevant files: `live/manifest.json`, `live/game.log`, `measurement.json`,
`fountain.trace`, `toc.xml`, `tables.xml`, `normalized-tables.json`,
`critical-path-summary.json`, `analyze_tables.py`, `metal-overview.json`, and
`metal-metrics/MetalPerfTrace_20261201_235851_to_235859.atrc`. Exports are large;
prefer the compact summaries. Never add traces, generated code, binaries or
game-derived artifacts to Git.

Per-frame metrics were disabled, the game received SIGTERM and wrapper exit was
**0**. PID 27107 is gone. Final log: zero missing HLE imports, no guest-memory
fault or arena exhaustion. The requested stop uses the existing structured
`instruction_budget` stop reason; it is not a crash or exhaustion of the
configured 10^15-instruction limit. Controller remains baseline. No subsequent
input/focus activity while analyzing exports is a measurement window.

No runtime source edits, new build, fetch, commit or push this turn. Existing
uncommitted changes, usual app, saves and persistent caches are preserved.

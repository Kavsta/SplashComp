# Limited direct-dispatch prototypes — 2026-12-01

## Scope

This continues the [fountain loop/cost investigation](2026-12-01-fountain-loops-and-draw-costs.md).
The user prioritises larger execution/dispatch and draw-submission improvements.
No production generator, runtime, generated export, game binary or launcher was
modified for these prototypes. No remote operation, commit or push occurred.

The experiment files are in `/private/tmp/colorsplash-direct-edges/`; these
include game-derived generated code and objects and must not be committed.

## Implemented prototypes

Twelve previously profiled shards were selected: 3078, 1699, 2385, 3069, 1630,
1698, 1629, 2449, 2448, 2787, 2735 and 1700. They contain 1,536 real blocks.
There are 1,568 predicted direct transitions whose targets stay in the same
shard. Unknown/indirect/cross-shard transitions retain the original PC switch
and executor fallback.

1. **Guarded direct local edges:** add target labels and conditional direct
   transfers after existing block calls. The transfer is taken only when the
   actual resulting `cpu.pc` equals that label's original guest address.
2. **Connected inline regions:** additionally embed each unchanged instruction
   body in a scoped case, allowing optimisation across local block boundaries.
   This does not implement guest-register residency or a new function ABI.

All original block bodies remain available and unchanged. Original target
patch/code/hook checks and whole-block instruction-budget tests remain present.
Each target label also tests `instruction_count >= native_instruction_endpoint`
before budget subtraction, because a direct edge bypasses the outer while test.
This prevents endpoint subtraction underflow and preserves quantum stops.

Only temporary objects were compiled. The production export and existing game
executable were not replaced, and no full 3,081-shard rebuild was requested.

## Correctness evidence

Both variants passed **198,144 baseline-versus-candidate differential cases**:

- Every starting block in the twelve real shards, plus a 128-block synthetic
  control-flow fixture; three initial state patterns and multiple exact/short
  instruction quotas, including endpoint-already-passed and near-maximum counts.
- Source/interior patch rejection; the fixture additionally exercises actual
  executor hook checks, correct/changed instruction words and dynamic LR exits.
- Comparison of architectural CPU state, instruction accounting, reservation
  fields, memory contents, scalar memory-access sequence hashes/counts, and
  fault/error outcomes. Both sides start with the same host FP environment.
- 47,985 cases advanced execution; 227 had matching fault/error outcomes.

Memory is a deterministic callback-backed model with a write shadow and
injected faults. This is meaningful dispatcher/state coverage, but not a
replay of actual gameplay snapshots, an interpreter differential run, or a
test of real MMIO/concurrent scheduling. It does not prove full-game correctness.

## Limited performance result

The timed kernel starts at the actual numerical loop `0x025BD28C` in shard
2385. Each round runs 100,000 dispatcher invocations with a 1,024-instruction
quota, alternating baseline/candidate order. Final checksums and writes match.
There are six paired rounds per variant, with approximately 0.4 seconds per arm.

| Prototype | Median paired candidate/baseline time | Interpretation |
| --- | ---: | --- |
| Direct local edges, separate block calls | 0.97745 | ~2.3% lower kernel time |
| Connected inline regions | 0.96125 | ~3.9% lower kernel time |

These are noisy, single-kernel results, **not gameplay FPS gains**. Individual
rounds include slowdowns. No confidence interval or representative game-wide
speedup is established. The callback memory path also differs from normal
fast guest memory. The result does not justify claiming 30 FPS, changing
defaults, or starting a full rebuild by itself.

Both prototypes still maintain guest state in `CPUContext`, preserve all
budget/patch guards, and only connect local shard edges. They do not reproduce
the broader function/ABI/register-residency architecture of the reference
projects. A large rewrite must not be promoted based on this small result.

## Reproduction artifacts

- `prepare.py`: generates guarded local-edge copies, a synthetic fixture, header
  and temporary object files. `transformation.json` records blocks, edges and
  unchanged-body hashes.
- `prepare_inline.py`: corresponding inline-region experiment, output under
  `inline/`.
- `compare.cpp`: differential harness and the real-loop kernel benchmark.
- `build_and_run.py`: compiles/links/runs the harness against the existing runtime
  libraries and original objects. Default selects direct edges; argument
  `inline` selects the inline variant. It enforces a 45-second process limit.
- `comparison-long.log` and `inline/comparison-long.log`: complete results.

A harness rebuild initially failed because an executable named `compare` in an
`-I` directory shadowed the standard C++ `<compare>` header. The helper now uses
a quote-only include directory and executable name `dispatch-compare`. Both
corrected builds and runs passed; this was not a game-code failure.

The scripts currently refer to this local checkout; inspect paths before reuse.
They are temporary investigation artifacts, not a supported build interface.

## Next larger targets

### Execution

Measure whether function/region-level register residency can remove repeated
`CPUContext` loads/stores and indirect block selection, using explicit state
publication at runtime/helper/exception boundaries. A simple label rewrite is
not sufficient evidence for a large performance improvement. Preserve exact
interrupt/quantum, patch, FP and memory behaviour. Broader gameplay snapshots
or interpreter comparisons are required before acceptance.

### Draw submission

Investigate keeping prepared immutable vertex/index data in GPU-resident
buffers across batches and frames. Current `stream_begin` calls `stage_vertex`,
stores a batch-buffer offset in `vb_pool_`, and `flush_stream` reuploads the
staging arena before binding that single `batch_buffer_`. The earlier cache
only reused offsets within one batch, saving about 2.2 MB/frame; it did not
eliminate cross-frame uploads.

A persistent path would require explicit per-binding buffer handles/offsets,
bounded cache ownership/eviction, upload ordering, and safe lifetime for pending
GPU consumers. Do not retain old offsets after arena reset. Prepared geometry's
~99% hit rate motivates measuring persistent byte reuse, but does not itself
prove a GPU-cache hit rate or FPS benefit. Keep dynamic uniforms/draw state and
render-pass ordering correct. This design is **not implemented yet**.

All processes from this experiment have stopped. The prior game controller
remains baseline, and the production game remains closed.

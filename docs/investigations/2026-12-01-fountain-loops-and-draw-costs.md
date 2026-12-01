# Fountain dispatch loops and draw costs — 2026-12-01

## Scope and evidence

Pinned upstream is `eef5231`, with the uncommitted safety fixes and opt-in
synchronous staging experiment described in the
[safety handoff](../handoffs/2026-12-01-safety.md). The view is Mario on the left
fountain stairs, confirmed visually and by the user, at approximately 15 FPS.
No new game run, generator change, or performance default was needed for this
analysis. No remote operation, commit, or push occurred.

Evidence comes from the five-second fountain host stack sample and the two
focused `stage-profile` windows surrounding `stage-reuse`. Renderer timings
below use only those profile-only windows: 20 reports covering 600 frames.
Do not combine their timings with unrelated startup or save-block profiles.

## Mapping host samples back to guest code

The original native objects lack useful source lines. Twelve sampled shards
were compiled separately with the original release/PIC flags plus
`-gline-tables-only`. Their complete Mach-O `__text` sections were compared
against the original objects. **All twelve were byte-identical**, including
their section sizes. Guest-block and dispatcher symbol offsets also match in
every object. These temporary objects were not linked into the game.

Symbol-relative offsets from the existing sample were mapped into those
objects with `nm` and `llvm-objdump -d -l`. This avoids attributing an entire
128-block dispatcher to its first guest address.

Local analysis artifacts are under `/private/tmp/colorsplash-hot-shards/`:
`provenance.json`, `mapped-sites.json`, `guest-sites.json` and disassemblies.
The helper scripts are `/private/tmp/colorsplash-map-hot-shards.py` and
`/private/tmp/colorsplash-map-profile-sites.py`. These generated objects and
game-derived artifacts are not repository content.

### 1. Generated dispatch loop: a confirmed prominent sampling location

Examples of mapped host offsets:

| Dispatcher | Shown host offset | Mapped source operation |
| --- | --- | --- |
| `3078` | `+480`, `+924` | `switch (cpu.pc)` selection |
| `1699` | `+368`, `+380` | instruction-endpoint test and PC load/switch |
| `2385` | `+876`, `+2456` | PC switch selection |
| `3069` | `+244`, `+452` | PC switch selection |
| `1630` | `+432`, `+348` | switch table lookup and PC load |
| `2735` | `+536`, `+564` | endpoint test and PC switch |

This loop is emitted in `nWiiURecomp/src/project_generator.cpp`, around lines
725–782: budget check, PC switch, patch/code guards, block budget check, execute
block, then `break` back to the switch. Runtime selection between dispatchers
is in `Executor::run_slice` in `nWiiURuntime/src/executor.cpp`.

Thus, samples named `dispatch_recompiled_blocks_2735` are **not evidence that
the arithmetic routine beginning at `0x0267FC04` is the hotspot**. Several shown
offsets instead select the next block. This is a recompiler-control-loop cost,
not proof that the game is stuck or waiting in a particular guest loop.

Apple's sample text collapses some different instruction addresses into one
symbol row (`+offset,offset,...`). Their individual weights cannot be recovered
from that text. Do not assign every sample in those rows to the displayed two
offsets, or quote a precise dispatcher-overhead percentage from this analysis.

### 2. Sampled guest numeric loop at `0x025BD28C`

The actual block body is also sampled, independently of switch selection.
`recomp_025BD28C +52` maps to its guest `lfd`/instruction-count sequence around
`0x025BD290`; another shown site is in the memory helper used by the block.

The surrounding guest control flow contains these verified back edges:

| Back edge | Operation visible in the lifted instructions |
| --- | --- |
| `0x025BD2D0` block → `0x025BD28C` | convert/clamp result, store a word, update floating state, decrement/test CTR |
| `0x025BD308` block → `0x025BD28C` | alternate result conversion/store, state update, decrement/test CTR |
| `0x025BD330` block → `0x025BD244` | store four floating state values, decrement/test an outer counter |
| `0x025BD348` block → `0x025BD22C` | advance a pointer by four bytes, decrement/test another outer counter |

The inner body loads a word through an advancing pointer, performs signed
integer-to-float conversion and chained multiply/add operations, checks a
bound, and writes a converted word back. It is a nested, stateful numerical
processing loop. **Its semantic name and subsystem are unconfirmed.** It must
not be labelled memcpy, audio decoding, or a rendering transform without caller
and buffer evidence. In particular, it has not been connected to the user's
static-like audio symptom.

### 3. Sampled state/container routine at `0x025E1F04`

The sampled entry performs stack/register setup and reads an object/table.
Within its control flow, the `0x025E2010` block branches back to `0x025E1FE0`
after indexed reads/writes and a nonzero test. This is a concrete additional
loop candidate. The entry being sampled does not separately establish the
inner loop's cost or frequency.

No useful function-name symbols cover these addresses in the supplied RPX;
the matching symbol-table entry is only the enclosing `.text` section.

## Draw-side wall-time breakdown

| Scope | Mean ms/frame | Relationship |
| --- | ---: | --- |
| Complete `gpu_draw` handling | 16.49 | Parent draw scope |
| Uniform construction | 1.09 | Inside draw |
| Backend recording/submission | 7.66 | Inside draw; includes staging and batch flushes |
| Remaining per-draw work | 7.74 | Draw minus the two measured child scopes |
| Scan copy/conversion/upscale | 3.17 | Separate GX2 event, outside draw |
| Swap/presentation handler | 0.16 | Separate GX2 event |
| Colour/depth clear handlers | ~0.006 combined | Separate GX2 events |

The residual is a grouping of state/key/texture/geometry checks and other
per-draw work; it is not an independently timed function. The scopes measure
host wall time, not GPU execution duration or CPU-on-core time. They do not
cover every possible renderer event. Draw/HLE time is itself inside guest
slice timing, so those totals must not be added together.

Relevant source locations:

- `wwhd_renderer.h::gpu_draw`: parent scope, uniform scopes and the call into
  `gpu_->draw` / `draw_rects`.
- `wwhd_renderer.h::copy_to_scan`: download/format conversion and
  `present_upscale`. **MetalFX time is already inside this scope**; do not add
  its separately reported statistics again.
- `wwhd_gpu.h::stream_draw`, `stream_begin`, `stage_vertex`, `maybe_full`, and
  `flush_stream`: backend recording, staging, upload and command encoding.
- `wwhd_gpu.h::flush_stream` uses the stream planner, maps/copies the staged
  bytes, encodes render passes/draws, submits, then clears batch-local storage.

Traffic counters show roughly 1,207 draws, 10 batches and 47 render passes per
frame in these windows. The profile's 128-entry flush policy is relevant to
submission frequency. These numbers do not prove that raising the limit is
faster; it can change CPU/GPU overlap and must be measured before promotion.

The earlier immutable upload experiment reduced staged traffic by ~2.2 MB/frame
and measured ~0.3 ms less draw handling but left FPS unchanged at ~15. Prepared
geometry reuse was already about 99%; its hit rate does not remove command
recording, uniforms, texture validation or dispatch overhead.

## Next experiments, in order

1. Measure a small, isolated dispatch-chaining candidate on hot shards. Preserve
   instruction endpoints, patch guards, dynamic branches, scheduler returns and
   guest-visible state. Prefer a subset-object experiment before a full rebuild;
   do not replace guest routines based on the dispatcher name.
2. Separate backend recording from `flush_stream` time, then compare a bounded
   batch-size change in the same fountain view. Keep draw/pass order and resource
   lifetimes intact. Host timers alone do not establish a GPU bottleneck.
3. If the numerical loop remains important after dispatch costs are isolated,
   collect its caller/buffer and actual per-PC execution evidence. A native
   replacement would require interpreter/state comparisons, including FP state;
   its purpose and benefit are not established yet.

This identifies actionable locations, not a completed 30 FPS fix. No additional
gameplay run or full shard rebuild was required for this report.

# Fragmentation Investigation

This note records the display-list arena failure, relevant allocator patterns from other emulator and graphics projects, and investigation directions for the Color Splash runtime. It is research guidance; it does not prescribe or contain an implemented allocator change.

## Observed arena failure

The runtime exhausted its display-list replay arena near swap 7,147 while requesting a contiguous allocation of 375,904 bytes (about 367 KiB). The diagnostic reported about 90,150,480 bytes free (about 86 MiB), but the largest free block was only 300,320 bytes (about 293 KiB). The request failed because free space was split across smaller blocks, even though aggregate free space was much larger than the request.

This is external fragmentation. Increasing total capacity may delay the failure, but does not by itself ensure that a sufficiently large contiguous block will be available later.

## Allocator patterns in other projects

### Cemu: wrap a command pool and wait for retirement

Cemu's GX2 command allocator uses a circular command pool. It checks the GPU's read position, tries available space from the current write position to the end, then wraps to the beginning when that range is large enough. If neither range can fit the next buffer, Cemu waits for an earlier submitted buffer to retire using GX2 timestamps. This reuses temporary command memory according to the consumer's progress rather than freeing arbitrary blocks after a fixed number of swaps. The command pool is not the same allocator as this runtime's replay arena, but the lifetime and wraparound approach is relevant.

Source: [Cemu GX2 command-buffer implementation](https://github.com/cemu-project/Cemu/blob/main/src/Cafe/OS/libs/gx2/GX2_Command.cpp)

### DirectXTK12: reclaim in-flight memory after a fence

DirectXTK12's `GraphicsMemory` manages upload allocations used for constants and dynamic vertex/index data. It tracks submitted allocations with frame fences and releases them after the GPU has finished using them. This is a useful model for host-side data consumed asynchronously: reuse is tied to completion, not merely to when the CPU submitted the work.

Source: [DirectXTK12 GraphicsMemory](https://github.com/Microsoft/DirectXTK12/wiki/GraphicsMemory)

### Dolphin: flush and reuse dynamic draw buffers

Dolphin's vertex manager flushes when its dynamic vertex or index buffer cannot fit the next draw, then resets and reuses that buffer. This suits transient draw batches whose prior contents have been consumed. It is not a solution for guest-visible display lists that must remain at stable addresses.

Source: [Dolphin VertexManagerBase](https://github.com/dolphin-emu/dolphin/blob/master/Source/Core/VideoCommon/VertexManagerBase.cpp)

### Vulkan Memory Allocator: compact only with resource cooperation

AMD's Vulkan Memory Allocator documents the same general failure pattern: enough total free memory can exist while no individual free range is large enough. Its defragmentation process proposes allocation moves, but the application must recreate the corresponding resources, copy their contents, wait for those copies to finish, destroy the old resources, and update references such as descriptors. VMA cannot safely relocate resources on its own because it does not know how the application refers to them.

That limitation matters here. Moving a live block is unsafe if guest code, saved GX2 state, a display list, or an asynchronous renderer snapshot still holds its old guest address. Relocation would require a complete way to find and update every reference, plus a point at which no reader is using the old location.

Sources: [VMA defragmentation guide](https://gpuopen-librariesandsdks.github.io/VulkanMemoryAllocator/html/defragmentation.html), [VMA allocator overview](https://gpuopen.com/vulkan-memory-allocator/)

## Directions for this runtime

First classify replay-arena allocations by lifetime and address contract. The same allocator policy should not serve temporary staging data, persistent guest-addressed lists, and data still being read asynchronously if those objects have different reuse conditions.

1. **Temporary replay or staging data:** A bump allocator or ring can reduce free-list fragmentation if the data can be reclaimed in submission order. Retire each region only after the last consumer has finished. Before using this approach, verify whether renderer snapshots copy all nested payload data or retain pointers into the arena.
2. **Persistent guest-addressed lists:** Preserve their addresses while the guest or saved state can refer to them. Consider separating their allocations from short-lived data and grouping common sizes into slabs or size classes. A coalescing free-range allocator can still serve variable-sized persistent objects, but it cannot combine nonadjacent live blocks.
3. **Asynchronous renderer/GPU data:** Reclaim only after an explicit completion signal, such as a render-thread completion or GPU fence, depending on which component owns the last read.
4. **Compaction:** Consider only if every reference can be updated through stable handles or a complete relocation mechanism, and only after all readers have quiesced. The current evidence does not establish that guest-visible replay allocations meet those conditions.
5. **Arena growth:** Treat a larger arena as added headroom, not as a fragmentation fix. First establish that the guest address range and host mapping can safely support the larger contiguous reservation.

The most useful next evidence is an allocation/lifetime map: requested and aligned size, allocation class and call site, guest address, whether the address escapes to guest or renderer state, allocation age, and the exact condition that releases it. Keep reporting both total free space and largest free block. In particular, determine whether the existing 120-swap list-retirement rule corresponds to a real last-use condition or is only a heuristic.

## Experiment status

The allocator experiment discussed during this investigation was reverted at the user's request after a run appeared substantially slower. That run was not a controlled A/B comparison, so it does not establish the cause of the performance change. Do not reapply the experiment without profiling and comparing the same scene and configuration. The findings above are investigation guidance; no fragmentation fix is confirmed.

## Local source audit (2026-11-29)

Inspected checkout `a86ae66` plus the pre-existing failure-only diagnostic in
`nWiiURuntime/src/gx2_runtime.cpp`. This audit made no runtime changes and ran
no build or game. The reverted allocator experiment remains reverted.

### Allocation and address lifetime map

| Allocation or payload | Owner and address use | Earliest plausible reuse point |
| --- | --- | --- |
| Recorded command bytes (`RecordedDisplayListCommand::data`) | Host vector copied at recording; retained in `recorded_display_lists_`. End computes payload size but defers guest reservation until replay. | List replacement or valid list retirement; independent of the guest replay allocation. |
| Uniform-register payload | Replay copies bytes into guest scratch; `set_uniform_registers` reads and copies words into GX2 state arrays. | After the setter returns, subject to nested replay and scratch ownership. |
| Blend/color/depth/polygon/alpha/stencil register structs | Small copied replay payloads; their handlers decode values into GX2 state (some gated by `NWIIU_STATE_REGS`). | After the handler returns; audit each enabled handler when implementing a shared temporary region. |
| Indexed draw bytes | Copied at recording and staged at replay; the draw stores the staged address and synchronously notifies the renderer. Async recording captures the index range. | After synchronous draw consumption or completed async capture, provided all reads use captured data. A last-draw address alone is not a reusable-buffer contract. |
| Pixel-texture descriptor | `bind_texture` stores the staged address in `state_.pixel_texture_addresses`. Its image pointer still refers to separate guest memory. | Only after no future draw/state restore needs this descriptor, or after introducing independent descriptor ownership. Returning from replay is insufficient. |
| Color-buffer descriptor (`GX2SetColorBuffer` and `GX2SetColorBufferRegs`) | `set_color_buffer` retains the staged address in `state_.color_buffers`. | Same retained-state requirement as texture descriptors; include clear/copy consumers in the ownership audit. |
| Replay stack arguments | Fixed scratch at arena base, used for the handler's extra stack words. | Handler return, with nested replay checked separately. |
| Other bindings, including shaders, attribute buffers and uniform blocks | Recorded registers retain original guest addresses; these are not automatically copied payloads in `register_display_list_handler`. | Governed by guest-resource lifetime, not replay-arena retirement. |

Source anchors: `register_display_list_handler`, `record_display_list_command`,
`reserve_display_list_replay`, `replay_display_list`, `set_uniform_registers`,
`bind_texture`, and `set_color_buffer` in `nWiiURuntime/src/gx2_runtime.cpp`.
The arena spans 256 MiB starting at `0x50000000`; current allocation is one
contiguous reservation for all aligned payloads in each replayed list. Thus
large transient index/uniform payloads share a lifetime and placement policy
with small descriptors whose addresses remain bound. This is a source-level
reason to measure them separately, not proof of their respective live-byte
shares in the failing run.

### Retirement does not establish last use

`retire_stale_display_lists` runs at most once per 120 swaps and removes entries
whose `last_used + 120 < swap_count`. End and replay update `last_used`. There
is no bound-descriptor, renderer completion or GPU-fence check in that function.
Deleting an entry returns its replay reservation and deletes its host command
vectors. The original guest list address remains a lookup key: after deletion,
`replay_display_list` simply returns if it cannot find that key.

Consequently, this rule is a cache-age heuristic for both command retention and
storage reclamation. Making it more aggressive could invalidate a still-bound
descriptor or discard a list the guest later calls. The existing code also
releases/shrinks old replay blocks on re-recording growth/shrink without proving
that no previous state still refers to them. These are risks found in source;
this audit does not establish that they caused an observed visual fault.

### What async snapshots actually own

`AsyncCommand` copies `Gx2State`, which copies numeric guest addresses rather
than the pointees. `async_record` then calls `async_capture` and
`RenderSnapshot::finalize` on the guest thread before queueing the command.
Finalize copies collected ranges into host-owned bytes; shared shader captures
also have shared ownership. Captured descriptors and indexed-draw bytes are
therefore independent of subsequent arena writes for that queued command.

This guarantee applies to collected ranges. `RenderMemory::lookup` reports
`ASYNC-MISS` for missing blocks and callers can fall back to live guest memory;
`raw_load64` explicitly reads live memory as well. Its use was not found in
`wwhd_renderer.h` during this audit. Do not infer complete capture coverage
from the snapshot type alone. A future draw also captures from current live
bindings, so an older queued snapshot cannot protect a descriptor needed by
that future draw.

### Narrow next experiment

1. Add opt-in bounded allocation accounting by payload class: index bytes,
   uniform bytes, retained descriptor bytes, other decoded-state structs and
   alignment overhead. Report reserved bytes separately from host payload bytes.
2. At allocation failure, report whether live pixel-texture/color-buffer
   bindings point into each candidate allocation, plus list age and size bins.
   Measure which classes dominate the live arena before choosing a policy.
3. Explore immediate scratch reuse for copied uniform/register payloads first,
   with nested replay and state-persistence regressions. Keep descriptor
   placement unchanged in that experiment. Index reuse requires checking both
   synchronous consumption and async capture coverage.
4. If this removes the pressure, compare the same confirmed gameplay scene and
   settings against the reverted baseline. If descriptors dominate instead,
   design descriptor ownership/pinning before changing reclamation or moving
   allocations. Neither outcome is known yet.

## Allocation diagnostics implemented (2026-11-29)

`NWIIU_DL_ARENA_CLASSES=1` now enables bounded reports from replay reservation:
at most 32 periodic reports, separated by at least 300 swaps, plus a terminal
failure report. The allocator and retirement policy are unchanged. Existing
failure-only largest-payload diagnostics were preserved.

- `DL-ARENA-CLASSES`: actual resident reservation bytes/count, all recorded host
  payload bytes, host padding calculated independently per list, free bytes,
  largest hole, arena tail, and reservation bytes containing current bindings.
- `DL-ARENA-CLASS`: indices, uniforms, descriptors, decoded register structs and
  other payloads. Each has all-host bytes and current host bytes for resident
  lists. Re-recording can leave an older reservation until the next replay;
  these payload counters do not identify the old staged contents.
- `DL-ARENA-BIN`: resident capacity bins <=256 B, <=4 KiB, <=64 KiB, <=1 MiB,
  larger; resident age bins 0, 1..30, 31..120, 121..240, older swaps.
- `DL-ARENA-BOUND`: at failure, up to 16 live reservations referenced by current
  pixel-texture/color-buffer bindings, with address, capacity, payload and age.
  Counts are reservation membership checks, not complete ownership tracking:
  saved contexts, other pointer fields and missed captures are not enumerated.

At allocation failure, the failed list's old reservation has already been
returned but remains in the map until successful replacement. The new resident
totals deliberately exclude that stale entry while still counting its host data.

Validation: native runner rebuild succeeded; all three GX2 runtime/copy/depth
checks passed. The deferred-reservation pressure fixture now also replays enough
lists to exhaust the arena and checks that it returns the expected allocation
fault. It passes with the new flag both unset and set. An external output check
validated class sums, per-list padding, bin totals and bound reservation limits
across eight enabled report groups, including one failure: 257 MiB of host
index payload, 255 MiB resident in 255 lists. With the flag unset there were no
new class reports. Raw test logs stay under `/private/tmp/colorsplash-arena-classes-*`.

### Collection setup correction

The initial collection used the stock launcher's 20-billion-instruction budget
and stopped before gameplay near swap 1,500. A retry through that launcher
rejected a duplicate instruction-budget option before starting. A subsequent
direct launch inherited `NWIIU_GPU_DRAW_TRACE`, `NWIIU_SHADER_TRACE` and
`NWIIU_SHADER_DUMP`, and omitted the previous manual run's snapshot/copy
overrides. The user observed a much slower title-to-movie transition. That run
was deliberately terminated; do not use its timing as evidence about the arena
diagnostics or a regression in the reverted allocator.

The corrected collection builds its environment from the saved manual metadata
`/private/tmp/colorsplash-arena-manual-20261129-190801.json`, removing inherited
NWIIU variables first. It preserves the manual command/save-root and settings,
adding class diagnostics, script-only input, a swap-8,400 cutoff and dummy SDL
audio. A 480-second wall-time limit also stops the process. Its settings/log are
`/private/tmp/colorsplash-arena-classes-clean-env-20261129.json` and
`/private/tmp/colorsplash-arena-classes-clean-20261129.log`. Even this is an
instrumented lifetime investigation, not an FPS comparison.

### Corrected collection results

The corrected run exited normally at swap 8,400 (exit 0), with zero missing HLE
imports and no logged guest fault or arena failure. No game remains running.
The user confirmed that title-to-movie transition was good again after the
launch correction. This supports retaining the known manual settings; it does
not isolate which differing flag accounted for the earlier slowdown.

The 28 periodic reports passed class-sum and padding checks. Highest sampled
reservation use was at swap 3,000: 164,298,784 reserved bytes (156.7 MiB),
160,766,924 host payload bytes, including 141,880,604 index bytes (88.3%),
16,731,312 descriptor bytes and 2,155,008 register-struct bytes. Uniform payload
was zero. Nine current-bound reservations totaled 22,832 bytes. This does not
make other descriptors reclaimable: saved bindings were not enumerated.

At swap 8,100, reservations were 62,115,856 bytes (59.2 MiB), free blocks totaled
206,243,088 bytes, largest hole was 721,136 bytes and the bump tail was 72,416
bytes. Index bytes still dominated resident host payload (49,898,362 bytes).
The original manual transition failure was not reproduced by this script;
this successful cutoff is not a fragmentation fix.

| Swap window | Pace samples | Median flips/sec | Range |
| --- | --- | --- | --- |
| 2,700–3,299 | 25 | 23.96 | 15.92–29.82 |
| 3,300–4,499 | 53 | 22.37 | 14.62–24.11 |
| 4,500–5,999 | 68 | 21.88 | 19.43–22.98 |
| 6,000–8,400 | 88 | 27.48 | 20.74–28.98 |
| 7,500–8,400 (subset) | 33 | 27.57 | 24.42–28.79 |

All reported guest-time ratios in these windows were 1.000. Rates are presented
flips, not a count of distinct game pictures. Samples are assigned using the
latest logged swap marker, so window boundaries are approximate. Scripted stick
movement starts at swap 6,150. The post-movie scene was not independently
captured during this run: computer-use inventory could not bind the standalone
game executable. Do not claim an identical scene or controlled FPS improvement
over earlier runs. Allocation scans and PAD trace were enabled.

Evidence: `/private/tmp/colorsplash-arena-classes-clean-summary-20261129.json`,
the corrected log/settings above, and the checked-in walk7 input script. Raw
logs/settings/summary remain outside Git. No allocator-policy change, commit or
GitHub operation was made. The measured next target is **index payload staging**,
not uniform staging (zero bytes observed): validate synchronous draw consumption,
async index capture completeness and nested replay, then try separate transient
index storage while preserving descriptor reservations. Compare confirmed scenes
with diagnostics disabled before making an FPS claim.

## Opt-in transient index experiment (2026-11-29)

Implemented `NWIIU_DL_INDEX_SCRATCH=1`, default off. The first 16 MiB after the
existing arena's stack-argument page is reserved for temporary index staging;
the rest continues to use the existing allocator. End retains the original
total payload size, an indexless size, and maximum single index payload size.
Replay reserves a disjoint stack range for its maximum index payload and stages
each index command there. Other payloads retain per-list reservations. A nested
call with insufficient scratch, an oversized draw, or synchronous host-main
dispatch falls back to the original per-list allocation. Scope restoration also
runs on exceptions. This changes no retirement rule or guest address mapping.

Lifetime evidence: `GX2DrawIndexedEx` synchronously notifies the renderer before
return; async `render_event` calls `async_record`, captures indices and finalizes
host-owned snapshot bytes before queueing/waiting. Index reads in the renderer's
range and legacy paths use `RenderMemory`; the candidate additionally requires
a complete snapshot span for every nonempty indexed async draw. Missing capture
now fails explicitly while the experiment is enabled, preventing live fallback
to overwritten index scratch. Synchronous dispatch can release the guest HLE gate
while the main thread reads memory, so scratch is not used for that configuration.
This is a capture/CPU-consumption lifetime experiment, not a GPU fence allocator.

Tests pass with the flag off and on, including nested callback replays with small
indices, a 16-MiB nested payload exhausting available scratch, an 18-MiB oversized
payload, synchronous-dispatch fallback, and immutable snapshots after later
scratch reuse. The baseline recycled-block fixture still runs off-flag: its
assertion of persistent index addresses is intentionally replaced by scratch
lifetime tests on-flag. Existing descriptor-survival coverage still runs in both
modes. The pressure fixture replays all 257 MiB on-flag; baseline reaches its
expected arena allocation fault. Native rebuild succeeds.

Candidate collection uses the corrected baseline's manual settings and script;
the recorded environment differs only by `NWIIU_DL_INDEX_SCRATCH=1`.
Logs/settings: `/private/tmp/colorsplash-index-scratch-game-20261129.log` and
`/private/tmp/colorsplash-index-scratch-game-env-20261129.json`. Both runs are
instrumented and scripted scene equivalence still requires confirmation before
an FPS claim. This experiment is not enabled in the default profile.

### Scratch game validation results

The candidate ended normally at swap 8,400 (exit 0), with zero missing imports,
no logged guest fault/arena exhaustion and no incomplete-index-capture failure.
No game remains running. Highest sampled persistent reservation was 22,221,664
bytes (21.2 MiB) at swap 3,000, plus fixed 16-MiB scratch: 37.2 MiB total. The
previous run's highest sampled reservation was 156.7 MiB. At swap 8,100 the
candidate had 11,160,464 persistent bytes, 70,885,200 free-block bytes and
169,608,480 tail bytes. This materially reduces index pressure, but does not
establish that descriptor fragmentation is eliminated: the largest free block
was only 2,400 bytes. The original manual new-scene fault remains untested.

| Approximate swap window | Previous median flips/sec | Scratch median flips/sec |
| --- | --- | --- |
| 2,700–3,299 | 23.96 | 24.52 |
| 3,300–4,499 | 22.37 | 23.13 |
| 4,500–5,999 | 21.88 | 22.23 |
| 6,000–8,400 | 27.48 | 27.49 |
| 7,500–8,400 subset | 27.57 | 27.68 |

All candidate window guest-time ratios were 1.000. Scripted movement window
range was 20.21–28.62 flips/sec (89 samples). Scenes were not independently
captured to establish identical camera/dialogue state; input is swap-based.
The source binary differs as well as the flag, and class/PAD diagnostics are on.
Do not attribute small median differences to scratch or call this an FPS fix.
Stable 30 FPS remains unmet. No new visual correctness claim is made.

Final checks: five focused GX2/async snapshot/draw-preparation checks pass;
full GX2 suite also passes on-flag with the new nested/capture/fallback tests.
Summary: `/private/tmp/colorsplash-index-scratch-summary-20261129.json`.
Native and test build logs remain in `/private/tmp/colorsplash-index-scratch-*`.
The experiment stays default off, uncommitted and unpublished. Next validate
the manual transition with this flag, and return to measured replay/capture
costs for FPS; keeping less memory reserved did not improve movement throughput.

### Manual transition validation

User keyboard run `/private/tmp/colorsplash-index-scratch-manual-20261129-222735.log`
successfully entered the scene that previously failed, confirmed by the user and
their fountain-scene screenshot. No arena/capture or logged guest fault; zero
missing imports. Peak sampled persistent reservation was 51,770,480 bytes
(49.4 MiB), plus 16 MiB scratch, with over 128 MiB of bump tail still available.
This is one successful manual traversal, not general fragmentation elimination.

First-area user-reported FPS is improved, but later scene remains slow and
character introduction dips persist. The log shows approximately doubled draw
traffic in the slower area and low throughput after compilation ends. This is a
lead for cost profiling, not proof of CPU versus GPU limitation. A central blue
strip/flicker was also reported; no evidence yet ties it to index reuse or to
the older coin artifact. See the newest rendering handoff for the four user
observations and numeric log windows. The process has exited; its generic stop
message is not sufficient to identify the exit trigger. No code/build changes
were made while reviewing this playtest; changes remain uncommitted.

## References

- [Cemu GX2 command-buffer implementation](https://github.com/cemu-project/Cemu/blob/main/src/Cafe/OS/libs/gx2/GX2_Command.cpp)
- [DirectXTK12 GraphicsMemory](https://github.com/Microsoft/DirectXTK12/wiki/GraphicsMemory)
- [Dolphin VertexManagerBase](https://github.com/dolphin-emu/dolphin/blob/master/Source/Core/VideoCommon/VertexManagerBase.cpp)
- [Vulkan Memory Allocator defragmentation guide](https://gpuopen-librariesandsdks.github.io/VulkanMemoryAllocator/html/defragmentation.html)
- [Vulkan Memory Allocator overview](https://gpuopen.com/vulkan-memory-allocator/)

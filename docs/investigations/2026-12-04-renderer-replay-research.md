# Renderer preparation and GX2 replay: fountain measurements and external research

The follow-up [renderer cache trials](2026-12-04-renderer-cache-trials.md) validated and retained faster index hashing.

Date: 2026-12-04. Investigation requested by the user after redirecting work
away from async rendering and guest CPU experiments. This report supersedes
the old instruction to resume those experiments first.

## Finding

The best first target is the cost of **validating and rebuilding cached draw
inputs**, especially index hashing. Geometry decoding and immutable vertex
uploads are already largely avoided. Removing another copy is a much smaller
opportunity than making the cache checks cheaper.

Two fresh, visually confirmed fountain runs preserve residency, deferred
MetalFX, 4 ms grace, full wall-clock audio, validated shaders and normal game
speed. They identify a 2.09 ms prepared-geometry key/validation phase, including
0.85 ms of index hashing. A separate benchmark on this M4 finds a vectorized
128-bit hash substantially cheaper on representative synthetic spans. That is
a strong implementation lead, **not a demonstrated game FPS improvement**.

The next renderer work should proceed from faster content validation to
narrower geometry-cache dependencies, shader-list recipes and uniform/state
reuse. There is no evidence of an easy switch that removes the entire remaining
approximately 9 ms. Production code and the winner executable are unchanged.

## Evidence and method

Private evidence root:

`~/Library/Application Support/nWiiURecomp/playtests/renderer-replay-research-2026-12-04/`

- `profile/research1/`: PM4 exact-repeat census, renderer/GPU scopes and a
  separate display-list command-timing window.
- `phases/phases1/`: mutually exclusive draw phases, replay payload/context
  timings, uniform repetition and push-call timings, capacity-flush census.
- Each run has `live.json`, full `game.log`, `visual-confirmation.txt`,
  `exclusive-profile.txt` and `exit.json`. Both exit normally with status zero.
- `profile/build.json` and `phases/build.json`: exact source/object/link
  provenance and signed private binary fingerprints.
- `measurements.json`, `normalized-costs.json`, `hash-benchmark.txt`,
  `hash_bench.cpp`, preparation scripts and `sources/manifest.json`.
- `starting-state.json` and `pre-doc-preservation.json`: all 43 protected
  starting fingerprints match before documentation changes; no game remains.

The two signed diagnostic executables are respectively
`22fd2b8c71c987c5383de169abd540b2d701808d0b4eb560eef6114b5a5a062d`
and `2960475a0025f15cf7e12b7c7814fe7fa04f88e89b32e11aaf885e38495d154e`.
They use existing generated guest
objects and private copies of renderer/GX2 sources. No full generated rebuild,
production source edit, commit, push or Git remote synchronization was performed.
Public Internet/API source reads were research only.

Both runs use the existing private save seed and scripted entrance route.
Computer-use screenshots confirm Mario left of the central tree, the fountain
on the right, the same camera and a focused game window. Profiling begins after
the route and warm-up. The new timing gate leaves normal residency enabled;
it does not use the capture controller whose baseline can disable residency.
Resident diagnostics show enabled=1 and almost entirely cache hits.

Counters print at the beginning of the 120th mode refresh, covering **119
completed work intervals**. Values below use that denominator. The additional
clocks, repeat comparisons, maps and trace output perturb timing. These are
mechanism measurements; instrumented FPS is not an optimization acceptance test.
Pre-profile context windows are recorded, including tails: 24.562 FPS / 40.713 ms
mean / 46.09 ms p95 / 53.89 ms p99 in the first binary, and 23.528 FPS / 42.503 ms
mean / 45.72 ms p95 / 49.92 ms p99 in the second. They are sequential diagnostic
contexts, not a before/after improvement. Stalls have not been silently removed.

The protected winner's earlier accepted fountain measurement is 23.646 FPS,
42.290 ms mean and 45.128 ms p95. A separate recent winner control was 23.897 FPS,
41.847 ms mean and 45.392 ms p95. Smaller waterfront scenes reached 29.865 FPS.
Those scene differences must not be reported as a fountain gain.

## Fresh renderer costs

The following phases partition the instrumented `gpu_draw` body. The key phase
also includes cache probing and source-span validation; its entire residual
must not be attributed to hashing or texture descriptors.

| Draw phase | ms/frame | Interpretation |
| --- | ---: | --- |
| Shader lookup/content validation | 0.669 | Translation-cache path, not shader compilation |
| Prepared geometry key, probe and validation | 2.094 | Includes 0.854 ms index hashing |
| Index handling after the key | 0.109 | Mostly cache-hit bookkeeping |
| Vertex stream handling after the key | 0.117 | Most geometry work already bypassed |
| Triangle expansion/bookkeeping | 0.029 | Small remaining scope |
| Initial target/MRT setup | 0.117 | Before sampler resolution |
| Texture/sampler resolution | 1.567 | Includes cache/signature/hazard handling |
| Uniform construction and surrounding setup | 1.052 | Full packed stage inputs |
| Remaining parameters/target/raster setup | 0.695 | Several operations; not a single function |
| Backend recording/submission | 4.026 | Includes staging, flushes and diagnostic comparisons |

Total instrumented phases: approximately 10.47 ms. The less intrusive first run
has complete draw scopes around 9.69–10.12 ms/frame. The difference is one reason
not to treat every diagnostic number as a production frame budget.

In the first run, scan/copy/upscale handling is approximately 1.36–1.40 ms/frame
outside the draw scope. GPU batch encoding is approximately 2.13–2.27 ms/frame;
batch upload is approximately 0.24–0.26 ms. These GPU flush phases are nested
inside renderer submission/event scopes and **must not be added again**.
Earlier figures such as 2.8 ms geometry, 2.1 ms staging or a 13 ms graphics sample
allocation came from different builds/scopes; they are not additional savings.

The fountain submits approximately 1,200 draws per frame. Repeated per-draw
validation scales across those draws even when the scene looks static. The
renderer also preserves depth, multiple colour targets and texture feedback
ordering. A paper-style scene is not necessarily a cheap GPU command stream.
The observed smaller-area 30 FPS is consistent with having less frame work,
but this investigation does not claim a fresh matched per-phase waterfront
comparison or heavier-scene coverage.

## Index hashing and the geometry cache

Fresh scopes measure 287.85 MB of copied/hashed indices over 119 intervals:
approximately 2.42 MB/frame. Copy/read costs 0.072 ms/frame; hashing costs
0.854 ms/frame. Earlier copy-removal tests already failed to show a dependable
FPS gain. Repeating that change unchanged is low value.

`gx2_prep_draw.h::KeyBuilder::bytes` feeds each eight-byte word through two
dependent scalar mixes. A standalone arm64 `-O3` benchmark exercises 1,200
spans, 256–4,096 bytes each, totalling 2,611,200 bytes per iteration. Four
alternating rounds per implementation give:

| Mechanism on this M4 | ms/iteration |
| --- | ---: |
| Current KeyBuilder byte hashing | 0.796–0.858 |
| XXH3-128 followed by metadata mixing | 0.0606–0.0616 |

The benchmark confirms the NEON backend. It uses synthetic hot buffers, not
captured game inputs, and changes digest values. It proves neither drop-in
correctness nor an in-game saving. Its similarity to the measured legacy hash
cost makes a private in-game trial well justified. The full 0.854 ms scope is
the maximum index-hash opportunity; real savings will be smaller.
The [xxHash project](https://github.com/Cyan4973/xxHash/tree/v0.8.3) provides
vectorized 64/128-bit hashing; its published x86 throughput is not an M4 FPS
prediction. Version 0.8.3 is used only by the standalone research benchmark.

There is a second, separate design lead in `wwhd_renderer.h` around lines
3193–3309. `PrepRecord` retains decoded streams, rebased indices and source-span
validation information. It explicitly retains no uniforms, targets or raster
state. Yet its key includes a whole shader-triple identity and sampled texture
descriptor fields. A **geometry-only key** can potentially avoid material and
texture dependencies that do not affect decoded geometry.

This needs a dependency proof: include every translated vertex-input format,
semantic, buffer, offset, endian/numeric conversion, draw/index/instance fact,
source extent and applicable mode. Preserve mutation checks, admission,
eviction, immutable ownership and fault behavior. Verify identical geometry
under texture/material changes and changed geometry under fetch/source changes.
Do not simply delete the shader identity and assume the key remains complete.
The 2.09 ms phase includes the 0.85 ms hash; those opportunities overlap.

This resembles [Dolphin's cached vertex-loader selection](https://github.com/dolphin-emu/dolphin/blob/2787b29f8b4577981cf27f087ecfca8203d19341/Source/Core/VideoCommon/VertexLoaderManager.cpp):
format state selects a retained loader, and dirty state governs refreshing it.
The transferable idea is retaining a validated format recipe, rather than
reconstructing it from unrelated material state on every draw. Our existing
decoded/resident geometry cache should be improved, not replaced wholesale.

## PM4 decoding, shader binding and recorded GX2 replay

The raw patched-shader-list path runs 135,898 times in the first window. Its
20.70 MB of list input contains **55 distinct exact word sequences** and
135,843 exact repeats: 99.9595%. No collision, untracked entry or budget overflow
was observed. This is equality of the command words, not of externally
referenced shader programs or uniform memory.

| PM4 mechanism | ms/frame | Relationship |
| --- | ---: | --- |
| Whole patched shader-list handler | 1.935 | Inclusive parent |
| Allocate/read list words | 0.059 | Child |
| Pure `pm4::decode_list` | 0.367 | Child |
| Research hash + exact repeat probe | 0.073 | Added diagnostic work |
| Shader issue/bind helper | 0.066 | Child |
| Shader synthesis/content work | 0.899 | Nested within handler |

The handler scans approximately 2.51 million handler-name entries per window,
but counts alone do not make string dispatch a large target. The measured
shader-bind helper is small. Earlier ten-command typed replay also had no
dependable FPS gain; do not merely enable it again.

The bounded first PM4 change is to cache an immutable decoded recipe keyed by
exact list contents, avoiding map/vector reconstruction on a hit. Keep external
program bytes, referenced uniform contents and resource state current on every
execution. Preserve malformed-list/fault behavior, patched list mutations,
custom handler overrides and eviction safety. Pure decode offers only about
0.37 ms before lookup/validation costs; it is useful supporting work, not a
multi-millisecond fix by itself.

`synth` still allocates/reads/hashes approximately 3.37 MB of program bytes per
frame before a fast synthetic-shader cache hit. A faster validated content
fingerprint and retained descriptor recipe deserve a later, separately timed
trial. The complete synthesis scope is about 0.90 ms; allocation-only savings
cannot be claimed as the whole amount. Address-only shader caches are unsafe
because guest memory can change at the same address.

Recorded display-list replay has separate instrumented costs of approximately
0.784 ms/frame writing retained payloads into guest replay storage and
0.442 ms/frame initializing/filling generic CPU contexts. These many short
clock scopes themselves add overhead. These figures are leads and upper cost
bounds, not measured removal gains. Immutable payload reuse requires proving
replay storage stays unchanged, nested calls cannot overwrite it, referenced
storage remains alive and guest-visible effects/faults are preserved. Async
snapshot deduplication is not that proof and previously lost performance.

Separate DL-TIME windows put most command time in `GX2DrawIndexedEx`. Its
roughly 10 ms/frame includes renderer work. `GX2CallDisplayList` self time is
approximately 0.64–0.68 ms/frame after nested child command subtraction.
Do not add its inclusive time, its children and renderer time as independent
budgets. Most replayed setters are individually much smaller.

## Uniforms: many duplicates, limited push-only benefit

The deeper capture records 143,337 vertex and 143,337 fragment pushes:
approximately 12.62 MB/frame combined. Comparing with the previous push of
the same stage within each batch finds:

| Stage | Identical previous calls | Push-call CPU cost/frame |
| --- | ---: | ---: |
| Vertex | 13.90% | 0.179 ms |
| Fragment | 89.91% | 0.108 ms |

The full byte comparisons cost 0.350 ms/frame, versus 0.287 ms for both stages'
push calls. This does not measure all downstream buffer-binding/encoding work,
but it rejects assuming that a naive `memcmp` before every push is free.
Uniform construction costs about 0.99 ms and staging about 0.33 ms in nested
exclusive scopes. Reusing only scratch vector capacity already had inconclusive
or adverse FPS tails and remains private.

The better design is a retained packed uniform object with explicit dirty
state, or content identities obtained as part of work already required.
Include alpha-test and depth-range suffixes, dynamic block bytes and unbound
zero semantics. A later backend trial may skip a push only when identity proves
the entire required payload unchanged. Reset binding knowledge on command-buffer
boundaries and any intervening writer to that slot.

[SDL documents that subsequent draws in a command buffer use the pushed data](https://wiki.libsdl.org/SDL3/SDL_PushGPUFragmentUniformData).
The [installed SDL 3.4.20 Metal implementation](https://github.com/libsdl-org/SDL/blob/release-3.4.20/src/gpu/metal/SDL_gpu_metal.m)
copies each push into uniform storage and marks its stage binding dirty; it
does not automatically deduplicate identical client bytes. Both facts were
checked, rather than inferred from another graphics API.

[PPSSPP's Vulkan draw engine](https://github.com/hrydgard/ppsspp/blob/0ab35c9ab48c28608e31287010623832d676d1bd/GPU/Vulkan/DrawEngineVulkan.cpp)
uploads base/light buffers when dirty or missing, and invalidates state when
needed. [RT64's draw-state loader](https://github.com/rt64/rt64/blob/d9817c68ffd7328cd0af383af124971489366e18/src/hle/rt64_state.cpp)
updates changed attribute groups. Their relevant lesson is change tracking
and retained state; their pipelines and performance numbers are not direct
predictions for this Wii U/SDL renderer.

## Texture/resource resolution and cache validation

The fresh sampler-resolution phase costs approximately 1.57 ms/frame.
Previous direct texture signatures already improved their own scope; another
sample-cache layer lost FPS. Avoid repeating that cache unchanged.

Source review finds repeated surface descriptor reads across key construction,
target setup, sampler resolution and final MRT setup. A first bounded change
could compute immutable descriptor/target facts once within a synchronous draw
and share them between consumers. Cross-draw reuse needs reliable invalidation
for descriptor bytes, guest texture writes, GPU writes/copies, aliasing, mip
views, pending clears and feedback snapshots. Same guest address does not prove
unchanged contents or the same resource version.

[Cemu's command processor](https://github.com/cemu-project/Cemu/blob/a2c58d6c5950b9aab2c6593baa23bab1ceb90aa9/src/Cafe/HW/Latte/Core/LatteCommandProcessor.cpp)
tracks dirty resource/constant groups.
[Its buffer cache](https://github.com/cemu-project/Cemu/blob/a2c58d6c5950b9aab2c6593baa23bab1ceb90aa9/src/Cafe/HW/Latte/Core/LatteBufferCache.cpp)
combines page hashing, a cache chronon and explicit flush invalidation, uploading
changed ranges rather than every referenced buffer. This supports investigating
validation granularity. It does not justify ignoring all writes until a frame
boundary in our runtime. Any write-tracking scheme must cover generated stores,
bulk/native writes, atomics and GPU/readback paths without making guest code
slower overall.

## Batch capacity and render-pass dependencies

The deeper window records **1,071 record-capacity flushes: nine per frame**.
No byte-capacity or explicit override flush was counted. Together with the final
frame flush, this explains approximately ten batches per frame.

That establishes capacity pressure, but not that all pass boundaries are
unnecessary. `gpu_stream.h::build_plan` also ends passes for complete colour/depth
attachment changes, clears and sampling an attached resource. Approximately
46 passes/frame were measured previously. A larger batch limit already failed
to improve FPS; submitting later can reduce CPU/GPU overlap.

The next useful batch investigation is a complete boundary census: all MRT
handles, depth identity, clears, sampled resources and first/last records across
chunks. Only then distinguish a capacity-only break from a real dependency.
Preserving a pass while streaming chunks would be a backend/arena-lifetime
change, not another blind capacity toggle. No pass-merging gain is claimed here.

[PPSSPP's hardware self-texturing handling](https://www.ppsspp.org/docs/psp-hardware/gpu/texture-cache/)
copies a render target before feedback draws. It illustrates why removing
apparently redundant copies or reordering transparent/feedback draws can change
the image. A CPU submission optimization must retain those dependencies.

## Broader renderer techniques and game-specific precedent

[Unreal's mesh drawing pipeline](https://dev.epicgames.com/documentation/unreal-engine/mesh-drawing-pipeline-in-unreal-engine)
retains prepared draw descriptions, separates persistent bindings from changing
data, and requires complete invalidation and resource lifetime management.
The useful longer-term analogue is a prepared binding/state recipe, not just
retaining vertex bytes. A recomp cannot assume arbitrary guest draw lists are
static meshes; eligibility must be proved from inputs.

[Khronos's descriptor-management sample](https://docs.vulkan.org/samples/latest/samples/performance/descriptor_management/README.html)
shows CPU overhead from rebuilding bindings, and demonstrates descriptor reuse
and per-frame buffers with offsets. Its reported 44-to-27 ms result is a
different Vulkan scene/device. It is evidence for the technique, **not** a
17 ms estimate for Color Splash or a reason to migrate APIs first.

[Apple recommends persistent Metal resources and pipeline objects](https://developer.apple.com/library/archive/documentation/3DDrawing/Conceptual/MTLBestPracticesGuide/PersistentObjects.html).
We already retain major pipelines/resources and resident geometry; pipeline
lookup was previously only about 0.095 ms. Rebuilding this solved part first is
low value. [Metal argument buffers](https://developer.apple.com/documentation/metal/improving-cpu-performance-by-using-argument-buffers.md)
can group resource bindings, but integrating them here requires shader and
backend binding changes. Keep that as a larger option after measuring the
remaining encoding costs, not an easy environment setting.

There is also a direct game-specific precedent. Cemu's
[Color Splash Improve Performance patch](https://github.com/cemu-project/cemu_graphic_packs/blob/496df20311147cfd22523445eea71961115602ab/Mods/ColorSplash_ImprovePerformance/patch_taskmgr.asm)
expands the task manager and adds semaphore signaling/waiting around queued
work. It addresses polling/scheduling, not shader quality or fewer scene draws.
The [pack definition](https://github.com/cemu-project/cemu_graphic_packs/blob/496df20311147cfd22523445eea71961115602ab/Mods/ColorSplash_ImprovePerformance/rules.txt)
describes lower CPU requirements and requires enabling before game start.

The local generated export matches inspected EU instruction sites, including
`0x025E249C` allocation size and `0x025E2588` initialization; US offsets do not
match those instructions. Existing winner host samples show very little time
in the inspected task-manager routines. The current cooperative scheduler also
differs from Cemu's multicore execution. Therefore the patch is a worthwhile
future scheduler lead, not a proven hidden 9 ms fix. Porting requires correct
module/version identity, wake/shutdown semantics and a measured polling census.
It is deferred with guest CPU work under the user's current priority.

## Implementation order and decision gates

1. **Trial faster index content hashing first.** Preserve a 128-bit content key,
   byte length/domain separation and all existing dependency/fault checks.
   Differentially test boundaries, misalignment, empty/short spans, mutations
   and equal data at different addresses. Verify live prepared geometry against
   the legacy path. Then time a separate non-diagnostic build.
2. **Reduce geometry-key overreach and repeated descriptor work.** Measure
   metadata building, probe and source validation separately. Prove a minimal
   geometry dependency set and read stable per-draw facts once. Do not promote
   an address-only or once-per-frame mutation shortcut.
3. **Cache exact PM4 decoded recipes and streamline shader-content validation.**
   Scope the pure-decode win separately; then assess the approximately 0.90 ms
   synthesis path. Re-read external dynamic data and preserve overrides.
4. **Retain packed uniforms and binding identities where change tracking is
   cheaper than reconstruction.** Aim at packing/staging plus avoidable backend
   binding work. Do not start with unconditional whole-payload comparisons.
5. **Revisit replay payload/context reconstruction and batch continuation** if
   measured renderer savings remain insufficient. These need broader lifetime
   and dependency proofs. Guest CPU and async work stay deferred meanwhile.

For each candidate, use the protected profile with full repaired audio and
normal speed, a warm cache and the same confirmed fountain camera. Build and
heavy profiling outside FPS windows. Run sustained baseline/candidate/baseline
and reversed ordering, then repeat enough to distinguish the gain from control
variation. Record mean, p50, p95, p99, >34 ms and >50 ms percentages and maxima.
Retain real stalls; exclude only documented invalid windows such as focus loss
or a build running during timing. Require correct rendering, movement and an
adjoining-area transition before promotion. Add a demanding scene when a
repeatable route/save is available; do not claim coverage before reaching it.

No candidate in this report has passed that FPS promotion gate. The index hash,
geometry key, synthesis, uniforms and backend scopes overlap as described;
their full costs are not a sum of promised savings. At a 42.29 ms baseline,
even a real 0.8 ms saving would yield only about 24.1 FPS. Stable 30 needs about
8.96 ms saved and will likely require several changes or a more substantial
retained preparation path. The investigation now supplies a measured first
target and a sequence of progressively larger renderer changes before returning
to harder guest CPU work.

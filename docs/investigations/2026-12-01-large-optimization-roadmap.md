# Major FPS roadmap: research only — 2026-12-01

Later execution checkpoint: the [canonical retained-option route validation](2026-12-01-retained-shader-validation.md)
completes the first bounded build/route step below. The subsequent
[optimized CPU/GPU profile](2026-12-01-optimized-critical-path.md) selects B1's
prepared graphics pipeline as the next bounded proof. A full Metal shader
capture remains pending if returning to track A; the original research follows.

Execution follow-up, 2026-12-02: the [first B1 typed replay proof](2026-12-02-prepared-command-replay.md)
passes correctness checks but keeps FPS around 19.99. ABI bypass alone has no
demonstrated scene gain; broader reusable draw preparation remains outstanding.

Read this after the [continuation handoff](../handoffs/2026-12-01-large-target-continuation.md).
This is a research/selection map, not implementation authorization or a record
of new FPS gains. No code, configuration, build, game launch or remote sync was
performed for this investigation. Authored research notes are the only edits.

## Target and the evidence we have

The completed optimized-shader comparison is about **17.1 FPS**, or **58.4 ms
between frames**, against a 30 FPS target of 33.3 ms. That is roughly **25 ms
less frame time / 43% reduction** still needed in this view. Frame intervals
include pacing and synchronization; this is not a claim of 25 ms of CPU work.
Smoothness also requires controlling stalls, not just raising the average.

- Full-rendering shader optimization already has positive evidence: baseline /
  candidate / baseline / candidate / baseline = 14.69 / 17.04 / 13.985 / 17.21 /
  14.75 FPS. It remains optional, with broader gameplay acceptance pending.
- A deliberately reduced-rendering diagnostic reached about 20 FPS, even when
  indexed draws were suppressed. Under those conditions, GPU pixel work alone
  could not deliver 30. This is not a universal CPU ceiling or playable result.
- Prior fountain measurements show roughly 1,207 draws, 10 submitted batches
  and 47 render passes per frame. Prepared geometry is already reused heavily.
- In the completed warm candidate windows, median flush encoding was about
  2.0–2.1 ms/frame and upload wall time about 1.3–1.5 ms/frame. Eliminating only
  these scopes cannot plausibly explain the entire remaining gap. They are
  nested host wall times, not isolated GPU durations.
- No CPU/GPU critical-path profile of the retained optimized option exists yet.
  Earlier stack samples include renderer/HLE work inside guest execution and
  waits on unrelated threads. Inclusive parents and sleeping-thread samples
  must not be added into an FPS budget.

The strongest plan therefore attacks **unnecessary shader execution plus whole
layers of repeated graphics/guest execution**, with a new optimized control
deciding which remaining layer is on the critical path.

## Track A: compiler-quality scene shaders

**Evidence: strongest direct performance evidence.** The current translator
emits a 128-register array and initialization loop for each shader. Post-pass
SPIR-V optimization removed that loop in an inspected large fragment shader
and improved actual full-scene FPS. This is already more substantial than
copying slightly fewer upload bytes.

Source: `nWiiURuntime/src/latte_shader.cpp:1428`, `:1843`, and
`nWiiURuntime/src/shader_optimizer.cpp`. Pipeline specialization/optimization
ordering is in `nWiiURuntime/include/runtime/wwhd_gpu.h:2305` onward.

The next architectural opportunity is a shader representation that propagates
register-component values, removes dead writes and emits efficient control flow
directly, retaining array fallback for truly indirect register access. A second
option is bounded specialization of genuinely structural shader choices so
unreachable material branches disappear. Existing alpha-test folding already
does this in one case; do not claim it as new work.

However, post-optimization may already remove most static register overhead.
The largest inspected optimized base module still contains 15 texture-sample
call sites, as before; counts in source are not dynamic GPU costs. **Do not
rewrite the shader frontend merely because its MSL is large.** First identify
the expensive *final* pipelines using GPU duration, shader samples, ALU/texture
limiters, occupancy and load/store traffic. Base-cache GLSL/SPIR-V inspection
does not show every final alpha/depth-specialized pipeline.

Apple describes shader specialization as a way to remove runtime branches;
its GPU tools distinguish shader execution, occupancy and bandwidth costs.
[Shader guidance](https://developer.apple.com/videos/play/tech-talks/111373/),
[GPU counters](https://developer.apple.com/videos/play/wwdc2020/10603/).

First bounded proof: one measured expensive shader family, same full scene,
same resources and precision, validated against the original output. Keep
binding layouts, interpolation, discard, depth, derivatives and Latte arithmetic
semantics. Do not blanket-switch to half precision, fast math or altered depth.
If optimized GPU time is already below the CPU critical path, move to B/C.

## Track B: a prepared graphics-command pipeline and coherent render passes

**Evidence: confirmed repeated work; its removable critical-path share is not
yet measured.** This has two related layers, not a request to change a batch
number repeatedly.

### B1. Bypass generic ABI reconstruction during display-list replay

The runtime already caches recorded lists. Adding another cache of the same
list is not the idea. Today `Gx2Runtime::replay_display_list` at
`nWiiURuntime/src/gx2_runtime.cpp:2324` still reconstructs a `CPUContext` for
each recorded command (`:2407`), writes payloads into guest replay memory
(`:2437`), then invokes generic HLE handlers (`:2451`). Renderer draw handling
then rebuilds bindings, uniform tables and resource validation around prepared
geometry. Existing samples show this stack repeatedly, but its children include
real rendering: a large inclusive replay count is not all removable overhead.

The large change is to lower eligible recorded commands into **typed operations
and reusable draw recipes**, applying their state transitions directly and
resolving only dynamic dependencies at replay. This can remove the generic
guest-register/scratch-memory round trip, not just make that copy faster.
Unchanged geometry alone does not make a complete draw immutable.

First bounded proof: one frequent, side-effect-understood command family in
already recorded lists. Compare state transitions, ordered memory accesses,
payload ownership, nested calls, partial-list execution and final images.
Preserve descriptor reads, game/HLE-visible state and pending-draw ownership.
Keep generic handling as fallback. Do not remove replay writes unless their
observability is established for that path.

### B2. Separate upload chunks from logical render-pass lifetime

`wwhd_gpu.h::flush_stream` (`:1067`) uploads, encodes, closes passes, submits
and clears its batch. `maybe_full` (`:1920`) can trigger this at the profile's
128-record limit. `gpu_stream.h` already merges compatible draws **inside**
one stream; the opportunity is across artificial chunk boundaries and through
better dependency-aware scheduling, not adding the same intra-stream merger.

Read-only analysis of `gpu-targets/live/game.log`: 1,159 logged pass starts over
26 swaps, with 230 cross-batch adjacencies; **226 resume the same logged first
target, size, color count and depth-presence flag**. These are potential split
sites. Logs omit all MRT identities, depth identity and intervening hazards,
so they do not prove 226 safe merges or a particular FPS gain. Most other
pass boundaries may be real dependencies.

Record *why* a pass ends: changed attachments, sampling an output, clear/copy,
resource mutation, staging capacity, explicit submit, readback or frame end.
Then retain passes across capacity-only cuts where safe. Stage immutable upload
chunks before dependent draws, retain correct buffer versions until completion,
and derive load/store decisions from resource lifetime. Every color and depth
store is currently conservative; changing to discard/memoryless storage needs
proof that no later draw, sample or guest read consumes it.

Apple explicitly recommends avoiding unnecessary pass splits and intermediate
attachment traffic. SDL likewise flags pass creation and redundant state work
as costs. These recommendations fit the code, but do not authorize reordering
guest draws without dependency analysis.
[Apple pass scheduling](https://developer.apple.com/videos/play/wwdc2023/10125/),
[Apple tile architecture](https://developer.apple.com/videos/play/wwdc2020/10632/),
[SDL GPU guidance](https://wiki.libsdl.org/SDL3/CategoryGPU).

A native Metal command backend/indirect command buffers is a later option if
driver command encoding actually dominates after B1/B2. Replacing SDL alone
does not remove 1,200 draws' game work, and reusable indirect commands still
need correct mutable uniforms, resources and attachment lifetimes.

## Track C: true function lowering and individual register residency

**Evidence: dispatch/state traffic is sampled, but previous regions showed no
gameplay benefit. Higher risk; profile-selected scope is essential.**

Production shards dispatch on guest PC (`project_generator.cpp:725–727`). The
broader prototype connects 327 regions across 2,232 blocks and handles about
49% of counted native instructions. That is not CPU-time coverage. Its average
region entry executes only about 49 guest instructions.

The failed “field-selected” prototype is not a completed individual-register
design. For example, `/private/tmp/colorsplash-accounting/scalar-state/regions_000.cpp`
still declares whole GPR/FPR arrays and copies selected whole fields at save/
reload boundaries. Changing that struct's shape does not establish liveness
analysis or removal of redundant per-register stores.

The larger alternative is recovered functions/hot regions with per-register,
per-FPR-lane values, direct local control flow and dirty/live-state analysis.
Materialize exactly the required guest state at helper/call, scheduler, patch,
callback, budget and fault exits. Avoid a whole-context copy on entry/exit.
Keep dynamic branches and unknown contracts on the original path.

The pinned WiiCompiled residency implementation tracks individual registers and
dirty sets through control flow and accounts for callback clobbers. XenonRecomp
also documents function-local register optimization, but relies on Xbox ABI and
exception assumptions that cannot be imported into this checked Wii U runtime.
[WiiCompiled source](https://github.com/patchzyy/Wiicompiled/blob/8ad99be22fd8fb4b6262a92afe1f6451b54632b1/translator/src/Translator.Core/CodeGen/CxxLinearCodeGenerator.RegisterResidency.cs),
[XenonRecomp design](https://github.com/hedge-dev/XenonRecomp/blob/main/README.md).

First bounded proof: a genuinely hot region after shader optimization, with
caller/side-exit evidence and generated ARM64 inspected for fewer state loads/
stores. Use precise differential tests including paired FPR state, FPSCR,
exceptions, partial budgets, hooks and callback-visible memory/CPU state.
Only then consider broader emission or a full generated-module rebuild.
The sampled numerical loop at `0x025BD28C` remains semantically unidentified;
do not replace it with an assumed audio or geometry routine.

## Conditional architecture work: resource ownership and parallelism

If the optimized trace shows serialized guest execution and rendering are the
limiter, B's typed command/resource model can enable bounded overlap. The current
async path copies `Gx2State` and a guest-memory snapshot per event
(`wwhd_renderer.h:6943`, `:7277`). It is not a cheap renderer-thread toggle.
Earlier forced three-host-thread/async configurations regressed movie pacing;
retain them as distinct configurations, not an automatic upgrade.

Versioned immutable resource handles and per-frame/per-update ownership could
avoid repeated capture and validation while allowing safe overlap. This is a
major design change. Current fast guest stores return after direct memory writes
(`memory.h`); `mark_written` tracks resident pages, not a complete per-write
resource generation. Reliable tracking must cover generated stores, HLE/DMA,
atomics, direct writable spans and repeated writes within a frame. Preserve
content checks wherever coverage is incomplete. Do not introduce global store
instrumentation before profiling its cost and testing all write paths.

## Presentation and benchmark controls: check, but do not mistake for 30 FPS

The last run reports `SDL-METAL-HANDLES patched=0`. It also reports MetalFX
zero-copy output at 2560x1440 from a 1280x720 scene. These do **not** mean the
input stayed on the GPU: `ensure_mfx`/`present_upscale_gpu` need shared native
handles, while `copy_to_scan` can fall back to download/CPU conversion.
`tools/sdl-patched/build.sh` already supplies the native-handle integration.
Verify which SDL is linked before reimplementing it. A true GPU-to-present path
could remove transfers/synchronization, but the earlier scan scope was only
~3.17 ms/frame; do not advertise this alone as the missing ~25 ms.

Both GPU constructors request SDL debug mode (`wwhd_gpu.h:231–234`). That asks
for SDL checks; actual Metal API/shader validation activation must be verified
separately. SDL's API explains that flag, and Apple notes measurable validation
overhead. Keep validation for correctness runs and explicitly record diagnostic
settings in performance runs; there is no evidence it explains the full deficit.
[SDL device flag](https://wiki.libsdl.org/SDL3/SDL_CreateGPUDevice),
[Apple API validation](https://developer.apple.com/documentation/xcode/validating-your-apps-metal-api-usage).

## Decision sequence for the next implementation prompt

1. Validate the retained shader option through a limited production build and
   route, preserving the old app. Record SDL library, Metal handles, output
   resolution, shader options, host threads, async mode, diagnostics and cache.
2. One focused optimized-scene CPU/GPU timeline plus one representative GPU
   capture: active guest CPU, graphics CPU, GPU pass/shader durations, queue
   gaps, waits and present. Full Xcode is selected locally; profiling availability
   still needs checking. Prefer exclusive samples and actual overlapping
   timelines over adding parent host timers. No repeat unchanged long tests.
3. GPU-limited: A and B2. CPU graphics-limited: B1 plus dependency/version reuse.
   CPU guest-limited: C. Serialization-limited: ownership/parallelism and the
   existing GPU presentation integration. Multiple tracks may be necessary.
4. Implement a bounded proof of the chosen large change, check correctness,
   then compare the same scene with complete rendering. Retain useful gains;
   reject improvements measured only as fewer bytes, source size or region
   coverage. Defer a whole-title rebuild until this proof warrants it.
5. Acceptance must include introductions, fountain movement, area transitions,
   audio continuity and frame-time tails. A stationary median alone is not
   smooth gameplay. No promised FPS or completion date follows from this map.

Park further upload/hash micro-tuning, blindly widening regions, changing
timing/caps, arbitrary core counts and a full backend/compiler rewrite without
critical-path evidence. This roadmap selects substantial work; it does not
claim any of it is implemented beyond the retained optional shader optimizer.

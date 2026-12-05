# Project backlog

Updated 2026-12-04. Read the [current handoff](docs/handoffs/current.md) for
measurement details and limitations.

Local publication scope: [integration-to-publication handoff](docs/handoffs/2026-12-02-publication.md).
Publication was authorized on 2026-12-02. The fetched public main is an ancestor;
the integration and local work are included in this handoff revision. Preserve
other contributors' work during subsequent synchronization.

## Current demanding-area targets, 2026-12-04

- [x] Load an isolated copy of the completed save and benchmark Ruddy Road and The Crimson Tower. Score the moving plaza from the clean index-hash route. [Results](docs/investigations/2026-12-04-demanding-area-baselines.md)
- [x] Capture renderer, GX2, main-thread and Metal work on the fountain and moving plaza, with the waterfront as a capped control. Time arena pressure on the moving plaza. [Comparative profile](docs/investigations/2026-12-04-fountain-route-attribution.md)
- [x] Trial within-draw descriptor reuse and validated direct shader reads at the fountain. Initial benefits vary by control. [Trial notes](docs/investigations/2026-12-04-demanding-route-trials.md)
- [x] Split GX2 retirement and pressure cost by scan, sort, destruction and coalescing. Large retirement sweeps spend most time erasing records.
- [ ] Repeat the 30-swap crowded retirement interval against a same-binary 120-swap control at comparable plaza landmarks. The first trial reduced the largest sweep from 36.41 to 14.09 ms.
- [x] Compare full and empty pipeline journals with otherwise identical input caches. Time the startup cost and the first map render.
- [x] Run clean fixed-node and navigation map benchmarks. Localize the separate 1.44 s map load using guest PC and LR samples.
- [x] Benchmark the restored rainbow fountain and Black Bowser's Castle entrance and first bridge from the completed save. Capture Metal on the restored fountain.
- [ ] Confirm live differential admissions and measure the corrected shard 2735 guest CPU candidate. The original private build bypassed the wrapper at dispatch registration.
- [ ] Time a warm castle crossing and a battle with visible effects. Keep capped waterfront and tower views as regression controls.

## Renderer preparation and GX2 replay, 2026-12-04

Details: [fresh fountain profiling and external research](docs/investigations/2026-12-04-renderer-replay-research.md).
The user prioritized renderer/GX2 investigation before harder guest CPU work.
Two private diagnostic games stopped normally; production and winner unchanged.

- [x] Measure current synchronous draw phases with residency/audio/shader parity; distinguish nested costs from recoverable savings.
- [x] Census exact PM4 repetition, uniform duplication/push costs and record-capacity flushes; inspect Cemu, Dolphin, PPSSPP, RT64, SDL, Metal, Unreal and Khronos primary sources, including Color Splash's Cemu performance patch.
- [x] Benchmark the index-hash mechanism on M4: current 0.80–0.86 ms versus approximately 0.061 ms with XXH3-128 NEON on synthetic representative spans. No in-game gain established.
- [x] Validate and retain faster 128-bit index hashing in the Apple silicon fast profile. Two matched fountain windows save 0.94–1.15 ms and the standalone build passes the walk to the waterfront. [Results](docs/investigations/2026-12-04-renderer-cache-trials.md)
- [x] Trial narrower geometry keys and exact PM4 decode reuse separately. Geometry throughput was flat and PM4 timing needs another matched run. Both candidates stay private.
- [ ] Narrow geometry-cache dependencies and repeated per-draw descriptor work after proving every retained geometry input.
- [ ] Evaluate exact PM4 decoded recipes, shader content preparation and packed uniform/binding identities in that order; naive per-push byte comparisons are not a free win.
- [ ] Measure full batch attachment/dependency boundaries before considering continuation across capacity chunks; larger limits alone already failed to help.
- [ ] Close the approximately 9 ms fountain gap and validate adjoining/heavier scenes. Keep guest CPU and async work deferred under the current priority.

## Fountain followthrough, 2026-12-04

Details: [comparison and integration evidence](docs/investigations/2026-12-04-fountain-performance-followthrough.md).

- [x] Finish missing residency/grace and defer/grace comparisons; retain all three settings.
- [x] Audit friend/local source and build evidence on GitHub without asking the friend; no hidden CPU-generator change found.
- [x] Integrate the winner with repaired audio and retained shader work; fix live baseline residency precedence.
- [x] Pass focused tests and actual GPU image checks; validate the corrected plaza-to-waterfront route.
- [x] Profile the integrated build afresh; retain a small executor sampling guard from three reverse comparisons.
- [ ] Close the remaining approximately 9–10 ms fountain gap to stable 30 FPS with a substantial, newly measured CPU optimization.

## Safety integration checkpoint, 2026-12-01

Details: [safety handoff](docs/handoffs/2026-12-01-safety.md).

- [x] Integrate pinned friend revision `eef5231` in an isolated safety worktree, preserving local changes.
- [x] Protect bound replay descriptors during idle/pressure reclamation; test live bindings and pending snapshots.
- [x] Scope LZ11 jobs/parameters to each machine and join abandoned workers; test independent/recreated sessions.
- [x] Honour custom divisors in optional CPU instancing; keep it opt-in.
- [x] Remove live CPU pointers from the sampler and join its worker; run focused and ThreadSanitizer checks.
- [x] Regenerate/build the runner and pass 17 targeted tests.
- [x] Load the supplied post-cutscene save and reach the area right of the fountain without a crash (user confirmation; arena pressure exercised).
- [x] Record the next-area stationary window (median 19.3 FPS, 36 samples) and normal run exit (0).
- [x] Probe extra timing diagnostics off, then three-thread/async overrides on the same safety binary/seed. Neither restored earlier FPS; see handoff for movement/focus/sampling caveats.
- [x] Compare unchanged pinned upstream against safety in the same focused saved view: both median 20.0 FPS (four reports each); no regression established in that view.
- [x] Profile the confirmed save-block view and test existing signature-copy avoidance: median remains 20 FPS; leave opt-in.
- [x] Profile the confirmed ~15 FPS fountain view: ~1,200 draws/frame, substantial guest dispatch and replay/draw work; stage-copy stacks are measurable.
- [x] Expose/test existing immutable upload reuse on synchronous rendering, opt-in: ~2.2 MB/frame saved, ~0.3 ms lower measured draw handling, unchanged ~15 FPS. Keep disabled by default.
- [x] Map hot native sites with 12 byte-identical debug objects: prominent PC-dispatch loops, a sampled numerical loop at `0x025BD28C`, and a state/table routine at `0x025E1F04`; semantic names are unconfirmed.
- [x] Split measured draw handling: 16.49 ms total includes 1.09 ms uniforms, 7.66 ms backend and 7.74 ms remaining draw work; scan/upscale is another event (~3.17 ms).
- [ ] Measure isolated hot-shard dispatch chaining and finer recording/flush costs before changing defaults. See the dated [loop/cost investigation](docs/investigations/2026-12-01-fountain-loops-and-draw-costs.md). Stable 30 FPS remains unresolved.
- [x] Collect final-build fresh-start feedback: first input/movie good; dialogue 20–24 FPS, introductions 18–20 FPS, static-like audio persists.
- [x] Reach fountain introduction/first dialogue from fresh progression with user feedback: 15 FPS; around fountain 15–20 FPS.
- [ ] Confirm complete fountain-sequence audio/visual outcome; intro/first dialogue feedback is recorded.
- [x] Request graceful shutdown after observing an unfinished LZ11 job during loading: exit 0, no hang/fault (SIGTERM path; window-close event is not separately covered).
- [ ] Recheck longer transition stability. Stable 30 FPS at the fountain remains unresolved (user: ~15 focused, ~13 tabbed out).

## Latest larger FPS investigation, 2026-12-03

The user's current priority is larger gameplay FPS gains with repaired music
retained. Read [the renderer-path investigation](docs/investigations/2026-12-02-larger-fps-renderer-path.md).

- [x] Split normal-renderer preparation costs and test synchronous texture-signature reuse. Existing direct reads save ~0.47 ms/frame in the signature scope; the new sample-cache layer loses ~0.15 FPS against adjacent direct controls and stays private. Fresh signature/memory suite + 8,064 bounded cases and 1,152 live cached/direct comparisons pass. Unchanged original executable with `NWIIU_TEX_SIG_FAST=1` reaches the fountain at 19.965 FPS; no default change. See [December 3 preparation work](docs/investigations/2026-12-03-render-preparation.md).
- [ ] Attribute ~2.1 ms/frame of staging to vertex versus index data before extending reuse. Prove immutable identity and batch/resource lifetime; previous vertex-only reuse/residency and geometry lookup were FPS-neutral. Pipeline lookup (~0.095 ms) alone is a small target.
- [x] Complete the [normal-renderer follow-up](docs/investigations/2026-12-02-normal-fountain-followup.md): exact-index lookup passes checks/live geometry comparisons but no repeatable FPS gain; current-audio function regions show only a small ~0.16–0.19 FPS signal. Keep both private.
- [x] Prepare a link-only smaller executable: 28.6 MB less machine code with every dispatcher/registration symbol preserved; control code section matches the working app. No production flag change.
- [x] Complete fresh normal/smaller/normal focused fountain controls with repaired full audio: **19.950 / 19.685 / 19.975 FPS**. Smaller app boots and reaches the scene; no FPS improvement. Keep dead-strip private, no production linker flag. See the [December 3 comparison](docs/investigations/2026-12-03-dead-strip-fountain.md); all runs stopped normally.
- [x] Measure exclusive repeated draw/replay/flush costs outside FPS windows; backend recording, geometry, replay and textures remain substantial.
- [x] Verify GPU-only MetalFX input with synthetic cases and four same-source real frames (zero differing bytes); five interleaved fountain windows show no FPS gain. Keep private.
- [x] Isolate async rendering with cooperative execution: roughly 10 FPS versus normal ~18. Existing smaller snapshots cut traffic substantially; focus-changing attempts are excluded from FPS evidence.
- [x] Identify async GPU-hook rejection and tiled CPU surface work; prototype an ordered GPU-owner request path outside production. Routing/GX2 tests pass; GPU-on/off/on = 16.380/10.805/16.760 FPS, still below normal 17.810 before / 17.980 after. Do not promote.
- [ ] Prototype bounded reusable draw preparation against the normal renderer, using measured structural costs and complete shader/uniform/resource/raster dependencies. Prove output, dynamic invalidation and fault behavior; require a focused full-audio fountain gain.
- [ ] If resuming async overlap, reduce producer capture cost and prove FIFO/error/shutdown/resource lifetimes before movement/transition/cache-pressure acceptance. Recovery against the regressed async control is insufficient.

## Audio/FPS comparison, 2026-12-02

- [x] Test DRC `0x025BD28C` outside production: checked-memory optimization has no repeatable FPS gain; exact zero-input state cycles pass 204,812 synthetic cases plus 64 live whole-loop states across six buffers/four coefficient sets. Focused cycle baseline/candidate/baseline/candidate/baseline = 17.260/17.500/17.320/17.655/17.400 FPS; preliminary ~0.2–0.3 FPS signal, not full regression recovery. See [filter experiment](docs/investigations/2026-12-02-audio-filter-cycles.md).
- [ ] Strengthen cycle performance/longer-state coverage before production integration; retain cooperative-execution, fault/patch/memory guards and exact history/instruction accounting. Trace remaining suspected codec shards 2735/2736 with bounded PC/LR/callback evidence; sampled `0x02680128` does not prove decoder identity.
- [x] Take the original pre-audio optimized app into the confirmed fountain and compare the repaired build, rather than title: 19.970 FPS pre-audio; live repaired audio/swap/audio/no-aux/audio = 18.635/19.970/18.700/19.340/18.680. Correct real-time supply has a repeatable ~1.3 FPS cost; not every historical 17.5/13 FPS dip is explained. See [fountain regression](docs/investigations/2026-12-02-fountain-audio-regression.md).
- [x] Check the latest independent-stream-base fix separately: matched map 24.695 before / 25.440 fixed, fountain 17.650 / 18.080. No observed additional regression; single ordered comparison is not proof of an optimization gain.
- [ ] Recover the measured audio cost without underfeeding or omitting music: prioritize proven guest DRC-filter/decoder/callback hot paths, preserve exact state/cadence, and recheck full audio at the same fountain camera. Short CPU samples attribute scope, not recoverable frame milliseconds; current no-aux gain needs broader confirmation.
- [x] Fix title stream handoff: preserve independent current/loop/end bases. User reports perfect sound, backed by 12-second stereo/reference/output checks and sub-unit source PCM RMS error. PCM16/PCM8/ADPCM regressions pass. See [title result](docs/investigations/2026-12-02-title-music-stream-handoff.md).
- [ ] Revalidate map/gameplay music with the stream fix. Treat earlier distortion as potentially outdated; title success does not close other scenes or FPS-related output gaps.
- [x] Complete the focused fountain comparison: full real-time audio ~18.3–18.4 FPS, no-aux 18.645, swap-clock 19.920. The earlier 13 FPS is not reproduced. See [measured result](docs/investigations/2026-12-02-audio-fps-comparison.md); retain proper music and keep wall clock opt-in.
- [x] Attribute guest final callbacks and local codec-path callers: DRC filter ~103,666 guest instructions/call vs TV ~2,805; bounded callback/native-batch probes map PC/LR evidence. See [audio-work result](docs/investigations/2026-12-02-audio-work-costs.md); elapsed callback latency is not exclusive CPU time.
- [x] Test checked host bulk audio buffers: scalar/bulk output and guest buffers identical across 20 pipeline scenarios; focused tests pass. Five clean full-audio FPS windows overlap (17.16–17.61 medians); no repeatable gain, keep bulk off by default. This camera is not established as identical to the prior comparison.
- [ ] Prove exact codec algorithm/thread/asset lineage and any guest filter/codec optimization before changing guest arithmetic. Preserve filter history, callback cadence and full audio; underfeeding or silence is not an FPS fix.

## Current larger-target priority

Read the [profile-switch handoff](docs/handoffs/2026-12-01-business-profile.md).

- [x] Inspect the supplied WiiCompiled and Zontex Wii Recomp designs; record pinned sources and applicability limits.
- [x] Prototype guarded direct edges and connected inline bodies on 12 hot shards outside the production export; both pass 198,144 differential cases. Single-kernel median time is ~2–4% lower, not a demonstrated gameplay FPS gain.
- [x] Split stream flush into plan/upload/encoding/submission wall times; keep nested totals separate.
- [x] Implement opt-in persistent GPU vertex resources with bounded ownership and pin-safe eviction; CPU lifetime tests, stream tests and actual Metal rendering comparison pass.
- [x] Measure corrected residency at the fountain: ~82% less staged traffic and ~2–3 ms less draw work, FPS still ~15. Keep off pending broader acceptance.
- [x] Prototype bounded graph-based local-state loop regions on twelve hot shards outside production: 54 regions / 161 blocks, fast-memory and callback/fallback checks pass.
- [x] Finish limited loop-region / combined fountain comparisons: all ~14.98 FPS; no new visual/audio problem reported. Keep CPU experiments disabled. See [latest results and artifacts](docs/investigations/2026-12-01-residency-and-loop-regions.md).
- [x] Compare three region designs on identical kernel inputs: results vary by input/path. Capture matched short CPU samples and map executor call-boundary offsets using byte-identical debug code.
- [x] Form a broader call-connected prototype: 327 regions / 2,232 blocks, guarded direct calls/continuations and indivisible loop components. No CPUContext copy in this version; production export unchanged.
- [x] Validate the broader prototype: 160,704 callback + 160,704 fast-memory cases and 8,160 interpreter fixture comparisons; real-state sparse-overlay checks pass. See [the function-region investigation](docs/investigations/2026-12-01-function-dispatch-regions.md).
- [x] Measure broader regions in the same focused stationary fountain view: all five baseline/function windows ~14.99 FPS. Counted transformed/native instruction share ~49%; user reports no new visual/audio issues. Leave disabled.
- [x] Finish broader-regions + GPU-residency comparison after visually confirming fountain entry: 14.95 / 14.98 / 14.945 FPS baseline/combined/baseline, no demonstrated gain. Final real-state check passes 1,232 starting PCs; runs stopped normally, controllers baseline.
- [ ] Measure hot region exits/continuations and inspect host register/state promotion plus accounting in numerical regions. About 49 instructions per region entry shows that wider instruction coverage alone does not establish dispatch elimination. Preserve precise faults, budgets and hooks; avoid a full shard rebuild until an actual scene benefits.
- [ ] Verify GPU residency during movement, scene transitions and sustained cache pressure. Pause further small copy-tuning experiments unless new evidence changes their priority.
- [x] Compare deferred counting, whole-context and field-selected local-state CPU variants. Bounded correctness matrices pass; kernel results are mixed/worse, so none is promoted.
- [x] Isolate GPU workload by target size and recover mapped fragment modules: 1280x720 scene-pass work is a substantial bottleneck. Reduced-rendering ~20 FPS is diagnostic throughput only.
- [x] Retain optional `NWIIU_SHADER_OPTIMIZE=1` after a full-rendering stationary comparison: ~14.7 baseline vs ~17.1 FPS candidate, with varying rates between repeats. Unit, unavailable-tooling fallback and actual Metal rendering checks pass. See [the major-bottleneck report](docs/investigations/2026-12-01-major-bottlenecks.md).
- [x] Validate retained shader optimization in an isolated canonical build through the save/fountain movement route and a user-assisted next-area transition. User reports no new problems; run exits 0. See [route validation](docs/investigations/2026-12-01-retained-shader-validation.md).
- [ ] Finish retained shader acceptance for introductions, movies, longer play and startup. Held prewarm took 16.2 seconds with a warm cache; keep off by default. The usual app remains unchanged.
- [ ] Shipped shader list per title (docs/games/bringup-shader-list.md): S0 live counter, S1 profile list wiring, S2 first-launch scan + prewarm behind the card, S3 optimizer result cached (the 16.2 s warm hold above), S4 live-compile gate, S5 journal re-key hygiene. Color Splash list harvest + cold rehearsal first.
- [x] Profile optimized full rendering at the confirmed fountain entrance with CPU/GPU timelines and a clean per-frame Metal window. About 20 FPS; GPU work averages 16.66 ms. Disjoint main-thread samples: graphics 51%, generated leaves 39%, executor 6%. See [critical-path report](docs/investigations/2026-12-01-optimized-critical-path.md); these overlapping measurement scopes are not additive frame costs.
- [x] Implement/test the first bounded B1 typed-command replay proof, preserving generic fallback and payload/fault behavior. Twelve differential scenarios in three modes and related regression checks pass. Matched full fountain rendering stays ~19.99 FPS despite ~41% typed command count; **no demonstrated FPS gain**, option remains off. See [prepared replay report](docs/investigations/2026-12-02-prepared-command-replay.md).
- [ ] Continue B1 beyond command ABI setup: select expensive repeated structural draw/shader/uniform preparation by exclusive cost, define complete dynamic dependencies, then prototype reusable draw recipes with live-content validation and compare matching full-rendering scenes. Do not simply widen typed command coverage; no broad recipe path is implemented.
- [ ] Capture final per-pipeline shader costs if returning to track A. The CPU/GPU system trace is not a full Metal frame/shader capture. Compare broader CPU/submission candidates only after their correctness proof; avoid another full shard build without a scene benefit.

## Earlier performance priorities

- [x] Run the earlier matched batch-local stage-reuse comparison at the fountain:
  saved ~2.2 MB/frame, FPS unchanged. Keep the experiment disabled by default.
- [ ] If staging reuse shows a repeatable gain, verify rendered output, movement
  and area transitions before considering any default change.
- [x] Map expensive fragment passes to shader IDs and target dimensions; retain
  existing depth/alpha policies. A complete render-target dependency graph is
  still outstanding if a subsequent optimization changes pass structure.
- [ ] Recheck longer transition stability and arena allocation behavior.
- [ ] After the performance work, return to movie audio/video glitches and
  remaining rendering artifacts.

## Earlier symptoms to verify

- [ ] Measure the opening dialogue view separately; the user reported roughly
  22–25 FPS, with drops to about 22.
- [ ] Profile the Mario and Peach introduction sequences. User observations and
  screenshots showed 17–18 FPS; a later log had portions near 12–15 FPS. The
  first intro window had no shader-compilation events.
- [ ] Reproduce and diagnose the black, misshapen silhouette-like artifact
  beside Mario in a Plaza capture. Establish whether it is a character render,
  shadow, or alpha/depth issue; check the older Metal workaround against it.
- [ ] Recheck reported title/A-transition FPS regression with matching save, warm cache and launch settings. Current GPU probes use a copied save; startup/title log comparisons alone do not identify the exact visible animation.
- [x] Recheck missing music on rebuilt `ed6b645` with optimized shaders: title, world map and saved Blue Area gameplay all reach nonzero decoded music samples, but Aux C-only routing is discarded. See [music investigation](docs/investigations/2026-12-02-missing-music.md).
- [x] Implement AX auxiliary buses, real **three-argument** guest callbacks, return mixing and 32/48 kHz renderer selection. Music reaches output; title improved audibly. See [implementation and limits](docs/investigations/2026-12-02-auxiliary-music-fix.md).
- [x] Add top-right host Mute/Unmute control; user confirms both actions work.
- [ ] Finish broader music quality validation: title streaming is repaired and the user reports perfect sound, supported by PCM comparisons. Map/gameplay reports predate this fix and need rechecking. Earlier gameplay clock controls supplied 7.56 vs 11.88 audio seconds over 12.001 host seconds; keep wall clock opt-in pending movie/long-session checks. Do not mark whole-game audio fixed from the title result.
- [ ] Trace the small first-A and introduction audio glitches; their cause is
  still unknown.
- [ ] Diagnose choppy audio in the fountain area (user report, 2026-12-01). Correlation with low FPS is suspected but causation is unverified; inspect stream underruns, scheduling and mixer output against frame timing.

## Known state

Earlier unoptimized fountain controls were around 15 FPS. Optional fragment
optimization improved the matched comparison to about 17.1 FPS; later canonical
optimized entrance/profile runs hold about 20 FPS. These are different runs,
not a new larger A/B percentage. Staging/residency, CPU regions and typed command
replay have not established additional gameplay FPS gains. Broad shader
acceptance, stable 30 FPS, long-run transition stability, movie/audio symptoms
and complete gameplay remain unverified.

The earlier detailed checklist is preserved in
[the dated backlog archive](docs/archive/planning/2026-11-30-backlog-history.md).

# Project backlog

Updated 2026-12-02. Read the [current handoff](docs/handoffs/current.md) for
measurement details and limitations.

Local publication scope: [integration-to-publication handoff](docs/handoffs/2026-12-02-publication.md).
Publication was authorized on 2026-12-02. The fetched public main is an ancestor;
the integration and local work are included in this handoff revision. Preserve
other contributors' work during subsequent synchronization.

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
- [ ] Restore missing title-screen background music. User hears the A-button sound effect but not the title music. Confirm the expected track/timing and trace playback/mixing. This is the title screen; map/gameplay music remains unverified.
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

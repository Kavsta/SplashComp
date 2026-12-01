# Call-connected native regions — 2026-12-01

## Result and scope

The broader experiment handles about **49% of counted native instructions** in
the stationary fountain view. Two matched windows still measured **14.99 FPS**,
the same as baseline. It is a useful execution prototype, not an established
performance improvement. The user reported no new visual or audio problems in
that comparison. Keep it disabled; do not regenerate the whole title on the
strength of the short kernel tests.

This follows [the smaller loop-region experiment](2026-12-01-residency-and-loop-regions.md).
All existing safety work is preserved. No remote check, commit, push, production
export replacement, working-app replacement or full generated-module rebuild
occurred. Saves are copied for runs and the warm shader cache is retained.

## What changed in the experiment

The reusable, explicitly experimental sidecar is
`tools/experiments/color_splash_function_regions.py`. It reads an existing C++
export and emits into a separate new/empty directory. It does not change the
production generator or launcher. Its generated source and facts contain
game-derived material and must not be committed. Output gets its own ignore file.

- Twelve original hot shards supply 1,536 blocks. Bounded callee/continuation
  closure expands that to **2,232 selected blocks**, sourced from 54 shards.
- These form **327 regions**, with 2,660 static local edges, 311 known direct
  call edges and 87 static cross-region tail edges. These are static counts,
  not dynamic call frequencies. The largest emitted region has 48 blocks.
- Straight-line branches cross old shard boundaries. Known PPC linked branches
  become bounded C++ calls, with the actual guest PC checked on return before
  entering a known continuation. Unresolved/relocated targets and dynamic exits
  return to ordinary dispatch.
- Function-entry clues (known call targets, prologues, missing predecessors) are
  packing hints. They never establish call/return semantics by themselves.
- The original instruction bodies, per-block budget checks, code/patch guards
  and applicable hook guards are retained. Region entry and known call returns
  also check hooks. No full CPUContext copy is used in this version.
- Host nesting is bounded to 16. A depth/budget/guard stop unwinds to the normal
  executor at the actual guest PC. A host without the native executor is declined.
- The temporary diagnostic counters/controller are **cooperative-only**. All
  measurements force `NWIIU_HOST_THREADS=0`; they do not validate host threading.

A first packing attempt cut a 45-block strongly connected loop across regions.
That made one numerical kernel about 1.9 times slower through repeated host
calls. The corrected planner keeps strongly connected components indivisible,
then prioritises fallthrough/near edges when packing straight-line components.
The region limit is a packing target: an oversized loop component remains intact
and is reported. Selected initial blocks and added closure obey the total limit.

## Correctness evidence

All figures below apply to the corrected planner. The synthetic starting-state
matrix and real game-state check compare against the original generated code;
they are not a whole-title interpreter equivalence proof.

- **160,704 callback-memory cases** passed, including exact access ordering,
  CPU state, stores, budgets, patch stops and matched faults.
- **160,704 checked fast-memory cases** passed, comparing mapped memory contents,
  CPU state, counts and faults.
- A separately emitted 17-block/two-shard PPC fixture passed **8,160 comparisons
  against the actual interpreter executor**. It covers real LR/stack save/restore,
  nested calls, conditional branches, stores, tail calls, partial budgets, hook
  replacement and recursion beyond the host nesting limit, on legacy and fast
  memory.
- The reusable sidecar reproduces all corrected facts and **43 generated files
  byte for byte**. It rejects the original export, nonempty output directories
  and an initial selection larger than the requested block bound.
- A temporary live checker performs two bounded executions from a copied real
  CPU state, using independent sparse write overlays over the same live guest
  memory. Neither execution applies guest writes to the live game. It compares
  all CPU fields, exact ordered reads/writes, resulting overlay contents and
  fault details, restoring host floating-point state afterward. The first run
  passed **1,183 distinct starting PCs / 129,342 instructions / 40,923 accesses**,
  with no fault outcomes. This spans startup and the supplied save route; it is
  not a complete route or fast-memory differential test. The second controlled run
  passed **1,232 starting PCs / 134,739 instructions / 43,050 accesses**, also
  with no fault outcomes. It includes the fountain transition and stationary
  view. Counts overlap between runs and must not be called distinct title-wide
  coverage. The candidate ran normally only in the comparison windows; the
  checker itself always uses isolated shadow writes.

The nine stable short kernel paths had candidate/original median time ratios
between roughly 0.50 and 0.91 after fixing packing. Arms last only about 1–10 ms,
use synthetic state and are not representative gameplay weights. Do not average
these into an expected FPS gain. They justified the limited gameplay experiment.

## Confirmed fountain measurement

The user corrected the initial scripted route and explicitly confirmed arrival
at the fountain. They kept Mario stationary. All five measured windows had
uninterrupted focus and no recorded button presses. Each had five seconds of
settling and ten seconds of measurement, using the same binary, scene, warm
cache, 30 FPS cap, synchronous renderer and cooperative execution.

| Mode | Median FPS | Valid pace reports |
| --- | ---: | ---: |
| Baseline with stage timings | 14.99 | 10 |
| Broader function regions | 14.985 | 10 |
| Baseline with stage timings | 14.98 | 10 |
| Broader function regions | 14.99 | 10 |
| Baseline with stage timings | 14.99 | 9 |

The subsequent instruction-counter window is separate from the FPS comparison.
Full 30-swap intervals counted about 165–166 million transformed instructions
within 339–340 million native instructions: **48.7–48.8%**. Approximately
0.56 million interpreted instructions were counted separately. These counters
exclude HLE work; they are instruction deltas, not dispatcher-entry coverage or
CPU-time percentages. There were about 3.35 million region entries per interval,
roughly 49 instructions per entry; only about 26 thousand deferred stops.
Consequently many exits remain and broader instruction coverage alone does not
establish substantial dispatch elimination.

Short baseline/candidate CPU samples show execution in formed regions and in
remaining original dispatchers, alongside display-list replay, renderer work,
texture validation and memory movement. Prominent formed regions include:

- Region 324: 45 blocks / 264 static instructions, `0x0267FF78–0x02680380`.
- Region 124: 14 blocks / 88 instructions, `0x025BD1FC–0x025BD354`, including the
  previously sampled numerical loop at `0x025BD28C`.
- Region 311: 30 blocks / 92 instructions, `0x0274E120–0x0274E27C`.

Their game-level purposes are unconfirmed. Inclusive sample counts overlap;
do not add them or read a parent return address as proof of lookup overhead.
The five draw-time medians varied about 16.2–16.8 ms/frame with no consistent
function-region benefit. A separate, later combined check is below; the previous smaller-region combined
result remains a separate test.

### Combined check after correcting the second route

The second automated route also stopped short of the transition. The user pointed
this out. A temporary app bundle made the runner selectable by native screen
control; holding right for another 2.5 seconds reached the fountain area, which
was visually confirmed. Route correction and focus changes occurred before the
valid measured windows. No measurements from the failed route are labelled as
fountain results.

In this second stationary view, baseline / regions-plus-residency / baseline
measured **14.95 / 14.98 / 14.945 FPS** (10 / 9 / 10 pace reports). All windows
passed the focus/input checks. No repeatable gain is established. The live
correctness checker remained armed, so this is not interchangeable with the first
runner's absolute timing; compare only within this second run. It checks each
eligible PC once, rather than comparing on every dispatch. No new visual
acceptance claim is made for the combined path from the user's earlier feedback.

All three temporary game runs are stopped, both controllers are baseline, and
all exited with code 0. Both validation runs reported zero missing HLE imports;
no guest-memory fault or differential mismatch was observed. The first validation
run ended through its bounded SIGTERM deadline; the final run was explicitly
stopped normally. The working app and performance defaults remain unchanged.

## Artifacts and reproduction

Everything game-derived is local under `/private/tmp/colorsplash-functions/`:

- `prepare.py`, `facts.json`, `regions_*.cpp/.o`, `lookup.cpp/.o` — corrected
  prototype; the earlier flawed packing artifacts are under `v1/`.
- `test-status.json`, `callback.log`, `fast.log` — original-code matrices.
- `fixture/check.log`, `fixture/check-status.json` — interpreter fixture.
- `bench-summary.json`, `bench-results.log` — short kernel matrix.
- `game/build-status.json` — temporary runner partial build, about 35 seconds.
- `game/live/measurement.json`, `instruction-share.log`, `*-sample.txt`,
  `manifest.json`, `game.log` — confirmed fountain comparison. The run stopped
  normally with exit 0, zero missing HLE imports and no guest-memory fault.
- `live_verify.cpp`, `build_verify.py`, `verify-game/live/` — bounded sparse-overlay
  real-state check. Its 125-second deadline requested SIGTERM; exit was 0.
- `verify-game/controlled/` — second route with a temporary selectable app wrapper,
  final verification summary and `combined-measurement.json`. Rightward movement
  was corrected through screen control and the fountain visually confirmed.
- `reproduce-check.json` — sidecar reproduction/output protection checks.

For a new sidecar plan, from this checkout:

```bash
python3 tools/experiments/color_splash_function_regions.py \
  --output /private/tmp/colorsplash-regions-new \
  --hot-shards 3078,1699,2385,3069,1630,1698,1629,2449,2448,2787,2735,1700 \
  --plan-only
```

Omit `--plan-only` to compile the temporary region objects against the existing
local Release/PIC flags. This is not a complete runner builder. Do not insert
these objects into the production export without the oracle, interpreter and
actual-play acceptance checks. Temporary run wrappers record binary hashes,
explicit environment and copied-save hashes.

## Next substantial targets

1. Use real-state and dynamic edge/exit measurements to select coherent hot
   functions and continuations. About 49 instructions per region entry shows
   that instruction share alone is insufficient. Do not expand all 3,081 shards
   or start a full rebuild simply to raise a coverage headline.
2. Inspect host code for the identified numerical regions. A design that allows
   register/state promotion and cheaper accounting across guarded traces could
   have more value than another wider PC routing table. Any deferred accounting
   must preserve fault PC/count, hook stops, exact budgets and callback visibility;
   no such accounting change is implemented here.
3. For GX2, retain the separately measured recording/flush split and investigate
   command/pass dependencies or redundant draw work as substantial submission
   targets. GPU residency already saves traffic without an FPS gain; keep it
   opt-in and avoid more unmeasured copy tuning.
4. Require matching scenes, real-state correctness, image checks and movement/
   transitions before promoting a candidate. Stable 30 FPS remains unresolved.

# Continue local Color Splash work — 2026-12-01

Historical checkpoint, superseded by [current state](current.md) and the
[complete publication handoff](2026-12-02-publication.md). Old next steps and
process identifiers below are retained as history, not instructions to resume them.

## Resumed-work update

Further work now includes a tested opt-in GPU residency path and a bounded
loop-region execution prototype. Read [the latest performance report](../investigations/2026-12-01-residency-and-loop-regions.md)
and the current handoff before using this earlier checkpoint.

The planned temporary dispatch prototype has now been implemented in two forms
and tested. Read the [prototype report](../investigations/2026-12-01-direct-dispatch-prototype.md)
before following the original first-task list below. Both variants passed
198,144 differential cases. A single-loop benchmark showed only a modest
~2–4% median paired time reduction, not a gameplay FPS gain. No full rebuild
or new game run occurred. Function/region register residency and persistent
GPU geometry across frames remain the larger unimplemented targets. The
original checkpoint details below are retained as history.

## Context and goal

Continue the native macOS Paper Mario: Color Splash recompilation toward stable
30 FPS gameplay, prioritising substantial execution/rendering improvements.
The user explicitly wants larger targets rather than more small copy savings.
Preserve game timing, rendering correctness, saves and all existing work.

**Active checkout:**
`/Users/kavi/Downloads/Paper-Mario-Color-Splash-Recomp-safety`

- Branch: `codex/color-splash-safety-2026-12-01`.
- HEAD/base: `eef5231f8d09b2492cd0fa22ae2b92357ae75a88`.
- All safety fixes, experiments and recent documentation are uncommitted.
  The index also contains four pre-existing documentation edits. Preserve both
  staged and unstaged work; `git diff HEAD` is needed to see their combined state.
- `origin` is the friend's repository, `computerguy526/Paper-Mario-Color-Splash-Recomp`.
  `upstream` is the user's `Kavsta/Paper-Mario-Color-Splash-Recomp`.
- Do not fetch/update the game repository, merge, commit or push unless asked.
  Reading explicitly supplied reference projects is authorised.
- The original `...-playtest` checkout is preserved, at `5db9363`; it is not the
  active implementation. `/Users/kavi/nWiiURecomp` is also not this active checkout.
- An unchanged control worktree exists at
  `/Users/kavi/Downloads/Paper-Mario-Color-Splash-Recomp-pinned-baseline`.

Read active `AGENTS.md`, then:

1. [Current handoff](current.md).
2. [Safety implementation and all run findings](2026-12-01-safety.md).
3. [Fountain loop mapping and draw-cost investigation](../investigations/2026-12-01-fountain-loops-and-draw-costs.md).
4. `TODO.md` at the repository root.

## Completed work

The pinned friend revision is fully integrated: 38 commits/58 files after review
base `6a4d9c1ee586340b2729ab3f3b120020ea5a3746`. The original local HEAD was
42 commits behind the pin and is its ancestor. This is not a partial integration.

Four confirmed safety findings were fixed and tested:

- Arena reclamation preserves bound texture/colour descriptors, abandoned
  overlapping ranges and active nested replay lists; pending snapshots remain
  immutable. Existing eligible-block reclamation/coalescing remains enabled.
- LZ11 jobs and parameter tables belong to a `NativeHookSession` per Machine;
  workers are joinable and abandoned jobs cannot leak into a new session.
- Optional CPU instancing honours supported custom divisors and explicitly
  declines unsupported cases. It remains optional.
- The PC sampler owns copied state instead of live CPU pointers and shuts down
  with a joined worker. Its sampling identifies dispatcher entries, not every
  internally chained guest block.

One full native build completed. Later changes rebuilt runtime/runner pieces
incrementally. Seventeen initial targeted tests passed, followed by the texture
signature and immutable vertex staging tests. A sampler ThreadSanitizer run
passed. This is not a claim of full-suite or full-game validation.

The game loads the user's save, walks through the fountain and transitions into
the next area without the earlier arena crash in bounded tests. A graceful
SIGTERM after a native LZ11 job was observed unfinished during loading exited
0 without a hang/fault. A separate window-close-during-loading path was not
tested. Long-session stability and full fountain-sequence acceptance remain open.

## Verified performance and visual/audio observations

- Opening input and movie were good in the user's manual fresh-start run.
- Dock arrival ~29 FPS; after the ship arrives ~20 then 25.
- Dialogue ~23–24, then ~20 after the first introduction.
- Character introductions ~18–20; static-like audio remains after arrival.
- Hammer route ~26–30; hammer dialogue/pickup ~29–30; stairs ~27–30.
- Fountain introduction/first dialogue ~15; moving around ~15–20.
- Focused/unfocused FPS was reported unchanged in that manual run.
- User confirms the particle artifact projecting toward screen centre is gone.
- A later early-scripted first press was slower and audio glitchy while reuse
  was still disabled. Its cause is unconfirmed; do not dismiss or attribute it
  to a reuse feature that had not been enabled.

Matched unchanged-pinned versus safety control, same save/view/settings and
warm cache: both median **20.0 FPS** beside the save block. Four clean focused
reports per variant; later mixed-focus windows excluded. Captures showed the
same real scene and draw counts were comparable. This establishes no median
regression in that view, not equivalence across the entire game.

The fountain itself was visually confirmed and profiled at ~15 FPS (~67 ms
frame period). Thirty FPS requires ~33 ms frame periods; the entire 67 ms is
not CPU work, and vblank quantisation can hide a small improvement.

Measured renderer wall-time scopes in the stationary fountain:

| Scope | ms/frame | Note |
| --- | ---: | --- |
| Total GPU draw handling | 16.49 | Parent scope |
| Uniform preparation | 1.09 | Inside draw |
| Backend recording/submission | 7.66 | Inside draw, includes batch flushes |
| Remaining per-draw work | 7.74 | Residual, not separately timed |
| Scan/conversion/upscale | 3.17 | Separate event; includes MetalFX |
| Swap handler | 0.16 | Separate event |

About 1,207 draws, 10 batches and 47 render passes per frame. Prepared geometry
reuse is already ~99%. Steady texture decoding/shader translation timings are
near zero. Do not add child scopes to parents or add guest-slice time to draw
time. Host timers do not measure GPU execution alone.

## Investigations already done: do not restart them broadly

- Extra timing diagnostics off did not restore the recalled higher FPS.
- Three host threads plus async rendering was worse in a short probe (~13–14).
  Current upstream launcher defaults to cooperative synchronous rendering.
- `NWIIU_TEX_SIG_FAST=1` retained ~20 FPS in the matching save view; leave opt-in.
- Existing immutable vertex-upload reuse originally only ran in async mode.
  A small uncommitted change in `wwhd_renderer.h::execute` now exposes existing
  control-file modes `stage-profile` and `stage-reuse` in synchronous mode.
  Both enable timing/traffic diagnostics; baseline/no control file keeps reuse off.
- A completed focused fountain baseline/profile/reuse/profile/baseline comparison
  gave medians 14.98 / 14.985 / 14.98 / 14.99 / 14.985 FPS. Reuse saved ~2.2 MB/frame
  and measured ~0.3 ms lower draw handling, but no FPS improvement. Do not promote
  it or spend the next session tuning this small result.

## Host sample mapping: the important larger lead

Twelve hot generated shards were separately compiled with line tables and
original optimisation/PIC flags. All twelve have byte-identical Mach-O `__text`
and matching guest/dispatcher symbol offsets to the profiled objects. They were
not linked into the game. Existing samples can therefore be mapped accurately.

Several prominent sites map to the generated **instruction-budget/PC-switch
dispatch loop**, not to the first guest function in the shard. Examples include
dispatchers 3078, 1699, 2385, 3069, 1630 and 2735. The emitter is
`nWiiURecomp/src/project_generator.cpp` around lines 725–782. Runtime dispatch
selection is in `nWiiURuntime/src/executor.cpp`.

Actual sampled guest code also includes a nested numerical loop at
`0x025BD28C`, with return edges from blocks `0x025BD2D0` and `0x025BD308`, and
outer edges `0x025BD330 → 0x025BD244` and `0x025BD348 → 0x025BD22C`. It processes
words with floating conversion/arithmetic, bounds checks and state updates.
Its subsystem is unconfirmed. Another sampled routine starts at `0x025E1F04`
and contains `0x025E2010 → 0x025E1FE0` state/table traversal. Do not call either
audio, memcpy or a transform without caller/buffer evidence. RPX symbols do
not provide useful names there.

Apple sample output collapses some offsets (`+a,b,...`), losing their individual
weights. Do not assign a precise cost percentage to all switch instructions
from the displayed addresses or add overlapping inclusive stack counts.

## Reference research: user's two repositories

Both were inspected read-only. Pinned source revisions:

- [patchzyy/Wiicompiled](https://github.com/patchzyy/Wiicompiled/tree/8ad99be22fd8fb4b6262a92afe1f6451b54632b1)
  - `translator/src/Translator.Core/CodeGen/CxxLinearCodeGenerator.cs`:
    local jump/branch lowering around lines 536–573; label emission around 990.
  - `CxxLinearCodeGenerator.EmitInstruction.cs`: direct typed calls around
    425–431 and explicit flush/reload boundaries.
  - `CxxLinearCodeGenerator.RegisterResidency.cs`: guest registers represented
    as host locals, synchronised at call/helper boundaries.
  - `runtime/include/guest_abi/dispatch.h`: indirect dispatch tables/caches.
  - Graphics uses Aurora for GameCube/Wii; this is not a drop-in GX2 renderer.
- [Zontex/wii-recomp](https://github.com/Zontex/wii-recomp/tree/f4b48b4aa23ef4cdae42d653eec4744139a2b4b4)
  - `recomp/translate/emit.py` lines 651–679: direct local `goto` branches and
    calls, with polling on backward edges; `tail_text` around 706–712 handles
    cross-function jumps.
  - `recomp/runtime/dispatch.c` around 131: table lookup for remaining indirect
    targets, then untranslated fallback.
  - Its README describes different/incomplete timing policies in some modes.
    Do not copy its clock, scheduler or uncapped-speed assumptions into this game.

These support investigating direct control flow and register residency rather
than repeated full PC dispatch. They do not prove a speedup for this runtime or
guarantee 30 FPS. Their native ABIs/interrupt strategies differ. Do not blindly
copy compiler-specific `musttail` into this branch's portable C++20 generator.

The previous agent was **planning**, but had not implemented, a direct-branch
prototype. There is no dispatch optimisation or benchmark result to claim yet.
Research tool stores/chat history may not carry to a different account; use
these pinned links and re-read targeted source, rather than repeating broad web
searches or cloning/updating our game repo.

## Exact first task and next larger steps

1. Inspect local status, preserve everything, and re-read the named reports.
2. Create a temporary guarded direct-local-edge prototype for a small selection
   of the hot shards, outside the generated production export. Retain every
   target's patch/code/hook guards and instruction endpoint checks, including
   overflow/underflow-safe handling when a direct edge bypasses the outer loop.
   Unknown/indirect edges must retain the existing fallback. Do not simply skip
   scheduler, interrupt or self-modification checks.
3. Validate control-flow state and budget/patch boundaries with meaningful
   baseline-versus-candidate comparisons before gameplay. The old basic-block
   bodies should remain unchanged. Do not remove game work or the 30 FPS cap.
4. Measure the limited candidate; only consider a general generator change and
   full rebuild if it shows a useful benefit. Replacing selected object files
   and relinking can avoid rebuilding all 3,081 shards for an early experiment.
5. The next large rendering target is synchronous display-list/draw submission:
   split recording from flush/upload/encoding costs, and consider coherent
   prepared-command reuse or function/region-level work reduction. The current
   128-entry batch flush policy may be worth a controlled comparison; larger
   batches are not automatically better because overlap can change.
6. Longer term, function/region-based lifting with register residency has more
   potential than copying one tiny caching toggle after another. It is a larger
   correctness project and not yet implemented.

## Local artifacts and launches

- Game RPX:
  `/Users/kavi/Downloads/Games/Paper Mario Color Splash [Game] [000500001f600b00]/code/main.rpx`
- Active native runner: `build/color-splash/paper-mario-color-splash-native`.
- Temporary UI-selectable app: `build/color-splash/Color Splash Safety.app`.
  Its executable was refreshed after the synchronous experiment. Launch with
  explicit RPX/save arguments; Finder double-click alone is not a complete launcher.
- Persistent shader cache:
  `/Users/kavi/Library/Caches/nWiiURecomp/color-splash/shaders` — preserve it.
- Save seed/per-run copies:
  `/Users/kavi/Library/Application Support/nWiiURecomp/playtests/safety-2026-12-01`.
  Seed is `post-fountain-seed/slot-1` and comes from `SavefilePortPrisma.zip`.
  Restore copies for comparisons; never overwrite personal saves. This save is
  after the fountain cutscene, left of the fountain.
- Test harnesses and manifests:
  `/private/tmp/colorsplash-safety-runs/`,
  `/private/tmp/colorsplash-matched-perf.py`,
  `/private/tmp/colorsplash-fountain-stage.py`,
  `/private/tmp/colorsplash-sync-stage-compare.py`.
  Inspect their paths/environments before reuse; the scripted route was not reliable.
- Profiles:
  `/private/tmp/colorsplash-fountain-coop-sample.txt`,
  `/private/tmp/colorsplash-hot-shards/`, and
  `fountain-sync-stage-live/sync-stage-results.json` under the run directory.
- `NWIIU_CAPTURE_EXPERIMENT_FILE` in the latest harness points at
  `/private/tmp/colorsplash-matched-control.mode`, currently `baseline`.

Normal configuration is `color-splash-fast`, Metal, native movie mode 2,
BT.601 full/gamma 2.2, shader cache/prewarm/hold, 30 FPS cap, no forced host-thread
or async-render override. The frame-cost/PC-sampling and stage diagnostics are
opt-in and can perturb timing. Compare matching scenes/configurations.

**Stopped state:** both fountain processes have exited 0, all comparisons are
finished, and the controller is restored to baseline. No game boot is in progress.

## Tone and work style

Work in substantial, structured blocks. Give concise updates at meaningful
checkpoints and before a long operation; silence has repeatedly made the user
think the agent stalled. Use logs and targeted profiles, not constant screenshots.
Use a screenshot to establish the scene when needed; swap counts alone are not
visual proof. Ask for user navigation only when necessary. Keep tests short,
bounded, and relevant, verify processes stop, and do not claim an FPS gain from
traffic reduction alone. Prioritise larger targets, preserve the 30 FPS timing,
and report uncertainty plainly. No percentage-complete or success-date guesses.

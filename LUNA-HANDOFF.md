# Luna handoff — 2026-11-30

## Requested stopping point

The user stopped engineering work because usage is low. This checkpoint is for
documentation, review and later commit preparation. Do not start another boot,
profile, experiment or build unless the user resumes that work. Nothing was
committed, fetched or pushed during this wrap-up. Preserve all uncommitted work.
Read AGENTS.md and this short file first; CONTINUE-LOCAL-AI.md and
RENDERING-HANDOFF.md contain the longer investigation history.

## Live game

Checkout: /Users/kavi/Downloads/Paper-Mario-Color-Splash-Recomp-playtest
Branch: wiiu/pm-handoff-2026-11-28
PID at handoff: 64929, normal build/color-splash/paper-mario-color-splash-native.
The user returned to the fountain. Game stays open with keyboard controls and
muted audio (SDL_AUDIO_DRIVER=dummy). No comparison wrapper is running.
/private/tmp/colorsplash-capture-experiment.mode is restored to baseline.
Recheck process/mode before any future measurement; these are temporary state.
Launch metadata: /private/tmp/colorsplash-current-manual.json
Log: /private/tmp/colorsplash-stage-control-manual.log
Preserve /Users/kavi/Library/Caches/nWiiURecomp/color-splash/shaders.

## What the latest run established

- Stable 30 FPS remains unresolved at the fountain (normal-build baseline about
  15.3 FPS). The user reports much of the earlier area reaches 28–30 FPS, with
  heavier scenes lower. These are different scenes, not matched before/after tests.
- A Metal System Trace shows substantial GPU work: regular-frame median active
  union 52.67 ms, fragment 41.02 ms, vertex 28.86 ms, compute 11.86 ms. Channels
  overlap; never add them. These traced intervals include stalls/scheduling and
  are not normal-play FPS or pure shader cycle counts. The trace was collected
  on the rejected CPU-dispatch candidate with the same renderer configuration.
- Expensive trace labels include fragment command buffer 6/render command 2,
  fragment buffer 7/render command 1 and compute buffer 7/blit command 0. These
  are submission positions; actual shader/asset identities remain unestablished.
- Final baseline upload collection completed for 120 focused fountain swaps.
  Excluding its partial first window, medians are 38.04 MB total staged/frame,
  31.51 MB immutable vertex requests/frame and 6.02 MB repeated immutable vertex
  data/frame. Repeats are about 15.8% of all uploads. Saved bytes were ZERO:
  measurement deliberately kept baseline copying enabled. This is an opportunity,
  not a measured optimization or FPS gain. About 12 batches and 47 passes/frame.
- Pass metadata shows a transition from one to five color attachments near the
  expensive submission positions. Correlation only: do not remove attachments,
  depth operations or shaders without tracing dependencies and identifying them.
- No new fault was observed during this collection. It does not establish longer
  transition stability. Audio was muted, so this run says nothing about glitches.

## Implementation and verification already done

An opt-in within-batch immutable vertex staging cache is built. It retains up to
256 shared vector owners, reuses aligned offsets for the SAME immutable owner,
fallback-copies distinct/mutable/overflow inputs, and clears at batch reset.
Guest content validation remains in place; draws, uniforms and indices execute.
It is separate from the unsuccessful guest snapshot vertex-reuse experiment.
Modes: stage-reuse (candidate), profile (baseline opportunity counting),
stage-profile (candidate plus diagnostics). Candidate is off in baseline and
has NOT been game A/B tested. Do not promote it into launcher defaults yet.

Native target built successfully. Five focused tests passed (~0.81 s):
gpu_submit_test, gpu_stream_test, async_render_test,
async_render_lookup_cache_test, gx2_draw_prep_test. New tests cover exact-owner
reuse, distinct owners, retained lifetime, reset, staging growth and bounded
fallback. git diff --check passed. Documentation-only work needs no long rebuild.

Guest shader reuse, guest vertex snapshot reuse, uniform reservation and a
separate temporary grouped CPU dispatcher reduced isolated costs/copy traffic
but demonstrated no gameplay FPS gain. Keep optional experiments disabled.
Temporary guest dispatch profiling hooks were removed; executor.cpp is clean.
Do not adopt /private/tmp/colorsplash-queue-merged-native or edit generated code.
The index scratch path helped pass the previously failing area transition, but
longer arena/descriptor stability is still unproven. Movie/audio glitches and
remaining visual artifacts are unresolved.

## Evidence and next engineering steps (when resumed)

Evidence is outside Git:
- /private/tmp/colorsplash-stage-opportunity-results.json (complete=true,
  focus_lost=false, final_mode=baseline), and the current manual log above.
- /private/tmp/colorsplash-fountain-metal.trace and
  /private/tmp/colorsplash-metal-frame-summary.json; detailed references in
  RENDERING-HANDOFF.md. Temporary files can disappear; key results are saved here.

1. Compare baseline / stage-reuse / baseline at the same focused stationary
   fountain with matched settings, warm cache and normal 30 FPS pacing. Inspect
   /private/tmp/colorsplash-stage-reuse-compare.py before reuse. Exclude profile,
   focus loss, input and compilation windows. Restore baseline afterwards.
2. Keep staging reuse off if inconclusive. If helpful, verify actual saved bytes,
   matching output, movement and transitions; then compare GPU traces.
3. Identify the heavy fragment passes by shader IDs and attachment dependencies.
   GPU work is now a supported investigation target; upload reductions alone
   cannot promise 30 FPS. This needs technical renderer review, not guessed edits.

Luna can first reconcile documentation, summarize evidence and review the commit
scope. Do not spend another run on failed caching/dispatcher ideas merely because
synthetic timings improved. Older notes below the latest checkpoint describe
superseded PIDs and priorities.

## Commit / publishing checklist for a later explicit request

The 14 tracked modifications and 3 new Markdown files are all part of the
current working checkpoint. Keep code/tests separate from the handoff prose if
the user requests commits:

1. Runtime experiment commit: all seven changed runtime files under
   nWiiURuntime/include/runtime and nWiiURuntime/src, all four changed runtime
   tests, and docs/env.md (it documents the new runtime controls). Suggested
   message: `perf: add opt-in Color Splash renderer experiments`. This groups
   index scratch, bounded arena/capture diagnostics, and opt-in cache/profile
   paths; none is demonstrated to deliver 30 FPS. Review the entire diff before
   staging because wwhd_renderer.h contains several related modes.
2. Findings commit: RENDERING-HANDOFF.md, TODO.md, CONTINUE-LOCAL-AI.md,
   FRAGMENTATION-INVESTIGATION.md and LUNA-HANDOFF.md. Suggested message:
   `docs: record Color Splash performance findings`.

Stage these explicit paths only. Exclude game dumps, keys, generated code or
manifests, builds, binaries, caches, temporary scripts and raw traces. Preserve
all existing working changes. No files are staged by this handoff.

Verify the configured commit author is Kavsta and the intended private/noreply
email before committing; do not invent an email or rewrite history. Two prior
local commits already exist: a86ae66 (deferred display-list reservations) and
d3ba168 (capture/copy optimizations), above ac47510. Inspect them before deciding
what a publication includes.

CAUTION: local origin points to the FRIEND's computerguy526 repository.
Local upstream points to Kavsta/Paper-Mario-Color-Splash-Recomp (the user's repo).
Do not push origin blindly. Only contact GitHub when the user explicitly asks;
verify destination, ancestry and collaborators' changes then. No force push,
automatic synchronization or overwriting work. This handoff does not itself
authorize a commit or publication.

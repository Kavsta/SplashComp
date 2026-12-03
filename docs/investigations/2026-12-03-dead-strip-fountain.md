# Link-only fountain comparison, 2026-12-03

The prepared `-Wl,-dead_strip` executable boots and reaches the saved fountain,
but does **not** improve measured fountain performance. Keep it private; no
production linker flag or source change was made. Stable 30 FPS remains
unresolved. Repaired real-time music, independent stream bases and the
Mute/Unmute button are preserved. **No game is running.**

This completes the pending test in the
[previous follow-up](2026-12-02-normal-fountain-followup.md). Its statements that
the smaller executable was unbooted describe the December 2 checkpoint only.

## Controlled comparison

Both archived apps were hash-checked before launch. They use the same original
objects; the candidate differs by the dead-strip linker option. The normal
control's machine-code section matches the protected working app byte for byte;
whole-executable hashes differ. Existing symbol/size proofs retain all 3,081
dispatchers and all 3,081 registration functions. No rebuild was needed today.

Each run used a fresh copy of the same post-fountain seed, Metal,
`color-splash-fast`, `NWIIU_SHADER_OPTIMIZE=1`, host threads zero, synchronous
normal rendering, a 30 FPS cap, warm/prewarmed shaders and full repaired
wall-clock audio. Run manifests agree on all fixed environment settings.

The coloured save-block position was visually confirmed before holding S for
1.33 seconds and D for 2 seconds **once**. Each fountain camera was then visually
confirmed: Mario on the left entrance steps, tree and flattened Toad near the
centre, lamps/fountain on the right, HP 50 and five coins. Scripted input was
cleared. All accepted windows were focused and idle, with eight seconds settling
and twenty seconds measurement; no profiling or building ran during them.

| Order | Executable | Median FPS | Report range | Reports |
| --- | --- | ---: | ---: | ---: |
| A1 | Normal | 19.950 | 19.08–20.06 | 20 |
| B | Smaller | 19.685 | 18.86–20.01 | 20 |
| A2 | Normal | 19.975 | 19.26–20.08 | 20 |

All three windows passed on the first attempt, with no focus/input changes,
shader compilation, heavy diagnostics or reported guest fault/arena exhaustion
inside them. These are pace flip-throughput reports, not proof of unique images.
The candidate is 0.278 FPS below the mean of its surrounding normal controls
(about 1.39%). Overlapping ranges and one candidate process do not establish a
general regression; they supply no reason to promote this as an FPS improvement.

The approximately 28.6 MB reduction in machine code remains real. It is a size
result, not a frame-rate result. Today's normal controls near 20 FPS also do not
establish a gain over yesterday's roughly 18 FPS: the unchanged apps were tested
in separate sessions.

## Correctness and preservation limits

The smaller app reached title, map, saved gameplay and the confirmed fountain.
Visual checks found the expected scene; no pixel-by-pixel equivalence or broad
movement/transition acceptance was performed. All runs reported zero missing HLE
imports, had no logged guest fault/arena exhaustion/input error, and stopped
normally after the stop script requested SIGTERM, exit zero. Their shutdown
summaries retain the runner's `STOP instruction_budget` label; it is not counted
as a gameplay crash. This bounded route is not a whole-game compatibility proof.

All 20 pre-existing authored dirty/untracked files matched their starting hashes
before documentation edits, and the protected working executable hash remained
unchanged. Source remains `ed6b645` plus the preserved local work. No runtime,
export, generated code or build was changed. No GitHub access, fetch, merge,
commit or push occurred. Game files, apps and raw traces remain outside Git.

## Next direction

Stop tuning executable size for FPS without new evidence. The more substantial
remaining work is normal-renderer binding/uniform/target preparation, or actual
per-register CPU promotion. Neither is implemented by this link experiment.
For renderer work, first identify repeated preparation and its complete dynamic
dependencies, then test bounded reuse against the original path with output,
invalidation and fault proofs. Require a focused full-audio fountain gain before
promotion. Do not revert correct audio cadence or re-enable the slower async
control to manufacture a comparison gain. Movie work remains deferred.

## Persistent evidence

Under `~/Library/Application Support/nWiiURecomp/playtests/normal-fountain-2026-12-02/link/`:

- `comparison-2026-12-03/results.json`: accepted samples, route/scene checks,
  environment agreement, hashes, exits and the comparison calculation.
- `comparison-2026-12-03/starting-state.json` and
  `pre-documentation-preservation.json`: original dirty-file/protected-app checks.
- `normal-20261203-1/`, `smaller-20261203-1/`, `normal-20261203-2/`: launch,
  scene/route, FPS and exit manifests, control files and local logs.

Read the parent `CONTINUE.md` before restarting. All three runs are stopped;
last PID 89075. Check process identity rather than reusing recorded PIDs.

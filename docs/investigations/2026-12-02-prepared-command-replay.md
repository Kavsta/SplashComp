# Prepared display-list commands: first bounded proof — 2026-12-02

## Result

The first B1 implementation passes differential correctness checks and renders
the full fountain view, but **does not demonstrate an FPS improvement**.
Keep it opt-in (`NWIIU_PREPARED_DL=1`); all profiles and normal launch defaults
remain unchanged. Stable 30 FPS is unresolved.

This tests bypassing repeated guest-ABI reconstruction for selected state
commands. It is **not the whole prepared graphics pipeline**: raw PM4 decoding,
shader synthesis, renderer binding/uniform/texture preparation, geometry
validation and backend staging still run. A higher count of typed commands
alone is not a reason to expand this approach indiscriminately.

## Implementation and preserved behavior

- Registration classifies ten **builtin** command families: vertex/pixel/fetch
  shaders, vertex/pixel uniform registers and blocks, vertex/pixel textures,
  and attribute buffers. Recorded commands retain their existing representation;
  the stable handler index selects a typed operation at replay.
- Eligible replay directly invokes the same checked scalar-argument helpers
  used by normal HLE handling. It skips creating/filling a CPUContext and calling
  a generic handler for those commands.
- Payload reservation, alignment, guest scratch writes, stored descriptor
  addresses and lifetime/retirement remain unchanged. Uniform payloads still
  pass through the original checked guest-memory path. No write generation or
  address-only cache is assumed.
- Draw calls, nesting, partial-list bounds and other commands keep the generic
  path. Same-name custom handlers registered outside builtin setup remain
  generic. Uniform/render/shader/alpha diagnostics force generic handling so
  their logging and extra memory reads retain the original behavior.
- No shader math, timing, instruction accounting, arena policy or GPU submission
  order was changed. This does not complete reusable renderer draw recipes.

New switches are documented in [the environment guide](../env.md), including
an optional file controller for in-process comparisons and typed/generic counts.
The controller is read at most once per swap during replay. Missing or invalid
content keeps the preceding mode. Both modes render the complete scene.

## Verification

`gx2_prepared_replay_test` runs twelve scenarios against the generic path, typed
path and forced-diagnostic fallback (36 fixture executions). It compares the
complete final Gx2State, ordered draw-visible states, replay payload bytes and
guest-fault message/address/width/PC/access. Cases include:

- nested/repeated lists and command-aligned/unaligned prefixes;
- recorded uniforms/pixel descriptors surviving later source-memory changes;
- live block/vertex bindings and zero-count/null texture cases;
- invalid shader addresses, attribute indices, uniform ranges, block sizes and
  texture units, including earlier effects before faults;
- custom same-name handlers remaining callable through generic replay.

Existing `gx2_runtime_test` also passes with prepared replay **off and on**.
`cafe_runtime_test`, `machine_test` and `gx2_pm4_resource_test` pass after the
runtime/header changes. The final focused set runs in approximately one second;
no full generated-game rebuild was needed. `git diff --check` passes.

The test app recompiles canonical main against the updated runtime and reuses
the unchanged generated shard objects. Only generated main includes the changed
Machine/CafeRuntime layout. The initial manual link used the wrong object working
directory and failed before producing an app; correcting it to `build/color-splash`
linked in **1.04 seconds**. No game run occurred from the failed link. The usual
game binary's hash is unchanged.

## Matching fountain comparison

Separate app:
`/private/tmp/colorsplash-prepared-replay-20261202/ColorSplashPreparedReplay.app`.
Same copied save, retained optimized fragments, warm cache, Metal, host threads
0, async rendering 0, 30 FPS cap and full 1280×720 scene / MetalFX output as the
[critical-path profile](2026-12-01-optimized-critical-path.md). A fresh copied
seed was used; no authoritative save was changed.

From the confirmed save block, S 1.33 seconds and D 2 seconds **once** reached
the usual left fountain entrance. The loaded view was verified visually before
measurement; no extra Right input was sent.

Each window had two seconds settling and eight seconds measuring. All five
windows were focused, had no input, no mode change during measurement and no
logged shader compilation. No builds ran during them.

| Window | Median FPS |
| --- | --- |
| Generic baseline 1 | 19.985 |
| Prepared 1 | 19.990 |
| Generic baseline 2 | 19.985 |
| Prepared 2 | 19.990 |
| Generic baseline 3 | 19.980 |

The 0.005–0.010 FPS difference is too small to establish a useful gain. Two
candidate counter reports show about **995,000 typed / 1,407,000 generic**
commands per 100 swaps: roughly **41% of replayed commands** used the new path.
That is a command-count share, **not** a CPU-time saving. It confirms the
candidate was exercised rather than silently falling back everywhere.

A subsequent prepared-mode visual check showed the complete same fountain
view with no obvious new corruption. This is not a byte-identical animated
frame comparison or audio-continuity/whole-game acceptance. No broader playtest
is justified solely by this inconclusive performance result.

## Next substantial work

Do not widen typed coverage merely to increase its command count. The measured
result does not establish ABI reconstruction as the dominant remaining cost.
The prior profile's 51% graphics category includes expensive preparation and
backend descendants that this first proof deliberately leaves intact.

Continue B1 by separating **structural draw preparation from dynamic resource
contents**: identify expensive repeated shader/descriptor/uniform preparation
and define its complete dependency contract before caching a reusable recipe.
Keep live content validation wherever generated stores/DMA/HLE writes are not
tracked. A raw-PM4 decoder cache alone is not the entire large target either.
Use exclusive cost to select the next scope; check images/state before another
short same-scene comparison. No broad recipe cache is implemented yet.

Track C's actual per-register function lowering remains an independent large
opportunity; the earlier broader regions and whole-array copies did not establish
that optimization. Do not report it as completed by this replay work.

## End state and artifacts

Game PID 28572 stopped normally via SIGTERM, wrapper exit **0**. Controller
restored to `baseline`. Final log: zero missing HLE imports, no guest fault or
arena exhaustion. The existing structured instruction-budget stop label on
requested termination is not a crash. Usual app, saves and shader cache remain.

Local-only artifacts under `/private/tmp/colorsplash-prepared-replay-20261202`:
`build.json`, `compile.log`, `link.log`, `live/manifest.json`, `live/game.log`,
`comparison.json`, `compare.py`, `run.py` and the separate app. Do not commit
binaries, generated objects, saves or game-derived logs. All source/docs remain
uncommitted; no GitHub check, fetch, merge, commit or push occurred.

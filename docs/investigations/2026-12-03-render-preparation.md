# Normal renderer preparation, 2026-12-03

The preparation investigation identifies a modest saving from the existing
direct texture-signature path, `NWIIU_TEX_SIG_FAST=1`. A new bounded sample-cache
layer adds little and does not improve FPS; keep it private. Stable 30 FPS is
unresolved. **No game is running.** Repaired real-time music, independent stream
bases and the Mute/Unmute button are preserved.

No production source, export, linker flag or profile default changed. The
protected working executable remains unchanged. All new implementation and
diagnostic code is outside the checkout; repository edits are documentation.
No GitHub access, fetch, merge, commit or push occurred.

## Measured preparation costs

A private probe splits the earlier broad backend/texture scopes, subtracting
nested scopes. Timing is opt-in, bounded to eight reports of twenty swaps each,
and disabled for FPS measurements. The normal-renderer fountain is visually
confirmed before either kind of measurement. Representative median wall costs
on the final probe are:

| Exclusive scope | ms/frame |
| --- | ---: |
| Geometry preparation | 2.773 |
| Staging vertex/index bytes | 2.061 |
| Flush encoding | 1.746 |
| Texture content signatures, full-copy control | 1.667 |
| Flush upload | 1.170 |
| Uniform construction | 1.053 |
| Surface descriptor reads, across callers | 0.506 |
| Staging uniforms | 0.475 |
| Sample routing | 0.371 |
| Target preparation | 0.361 |
| Pipeline cache lookup | 0.095 |
| Depth sample resolution | 0.062 |

These instrumented CPU wall scopes are not guaranteed recoverable frame time
and must not be added to earlier GPU activity measurements. This does not
establish that all staging time is vertex copying: index versus vertex byte/cost
attribution is still needed. Pipeline/depth lookup alone has little room for a
large gain. The texture signature scope, rather than depth-map scanning, explains
most of the previously measured texture-resolution cost.

The current fast game profile does not enable direct signature reads. Its normal
path copies the image into a temporary buffer before hashing sampled words.
The existing direct path visits checked guest-memory spans and computes the same
signature without that full-image copy. It retains the once-per-swap gate,
invalidation handling and original fault/callback fallback.

## Bounded sample-reuse candidate and correctness

The new private layer applies the existing `TextureSampleSignature` helper to
normal rendering. A bounded 256-entry table owns only sampled CPU words, with
least-recently-used eviction. It owns no GPU resources or guest pointers. Before
reusing a hash, the helper compares every word and tail byte sampled by the
original algorithm. Shader data, target/sampler state, uniforms, guest write
cadence and audio work are unchanged. No incomplete guest write-tracking scheme
is used.

Fresh compilation with `-Wall -Wextra -Werror` passes the existing texture
signature/memory suite plus **8,064** bounded-table comparisons. Cases exercise
mutation, unchanged data, size changes, tiny/empty inputs and 501 evictions.
The existing suite covers direct/chunked signatures, guest-memory reads and
same-swap invalidation. At the fountain, **1,152** live cached-versus-direct
signature checks match, zero mismatches; direct reads are enabled, with 194
table entries and no eviction in that bounded route. Copy-versus-direct equality
is covered synthetically, not by a separate live dual-read check. This is bounded
signature evidence, not pixel equality or whole-game rendering proof.

An initial setup run found `fast=0`: the direct path was disabled, so the new
helper was not engaged. That attempted comparison was stopped and explicitly
excluded. The revised app has independently switchable full-copy, direct-read
and direct-read-plus-cache modes; its live checker requires the direct gate on.
Do not count matching fallback hashes from the excluded setup as active-cache
evidence.

## Focused full-audio comparison

One revised app, normal synchronous rendering, fixed Metal/fast-profile/shader
settings and the same focused fountain left-entrance camera:

| Order | Mode | Median FPS |
| --- | --- | ---: |
| 1 | Original full-copy signatures | 19.350 |
| 2 | Direct reads | 19.670 |
| 3 | Direct reads plus sample cache | 19.455 |
| 4 | Direct reads | 19.570 |
| 5 | Direct reads plus sample cache | 19.560 |
| 6 | Direct reads | 19.840 |
| 7 | Original full-copy signatures | 18.360 |
| 8 | Direct reads | 19.410 |
| 9 | Original full-copy signatures | 18.975 |
| 10 | Direct reads | 19.950 |

All ten accepted windows passed on the first attempt: eight seconds settling,
twenty seconds measurement, with no focus/input/mode changes, shader compilation,
heavy diagnostics or faults inside the windows. No profiling or building ran
during FPS collection. These are pace flip-throughput measurements, not proof
that every presented image is unique.

The cache layer loses **0.165 / 0.145 FPS** against its neighboring direct-read
means. Do not promote it. Direct reads show a modest signal relative to full
copy, including both reverse checks, but varying controls and few repetitions
preclude a precise broad FPS percentage. Do not compare this session's absolute
rates with unrelated historical scenes/apps as one optimization result.

Separate diagnostic windows measure signature work at **1.667 ms full-copy /
1.194 ms direct / 1.163 ms direct-plus-cache**. Direct reads save about **0.47
ms/frame** in that scope. The extra cache saves only about 0.03 ms there, with
additional table/refresh overhead and no FPS gain. Neither removes the need to
read the original sample set; do not reduce validation cadence to inflate FPS.

## Original executable route acceptance

A separate bundle copies the original working executable exactly, SHA-256
`842210c60e6e6bfd954359932d48d7a73cbe66cdcd69d38ab390bb41d7cfbe28`, with
`NWIIU_TEX_SIG_FAST=1` enabled from process start. It contains no new probe/cache
code. It reaches title, map, saved gameplay and the visually confirmed fountain,
with no newly observed visual issue. Its accepted focused fountain window is
**19.965 FPS** with full repaired audio. This single later window is route and
throughput acceptance, not a new matched A/B gain.

All runs use Metal, `color-splash-fast`, `NWIIU_SHADER_OPTIMIZE=1`, host threads
zero, async rendering zero and a 30 FPS cap. Each starts from a fresh copy of the
same post-fountain seed. The coloured save block is visually confirmed, followed
by S for 1.33 seconds and D for 2 seconds once. The fountain camera shows the left
steps, tree/flattened Toad, lamps/fountain edge, HP 50 and five coins. Future
scripted input is cleared before measurement. Direct-read output is also
visually checked after the private comparisons.

All five game processes stop normally, exit zero; last PID 90753. No logged guest
fault, arena exhaustion or input error is observed, and runs report zero missing
HLE imports. Shutdown retains the runner's `STOP instruction_budget` label after
requested SIGTERM; it is not a gameplay crash. Longer movement, transitions,
introductions and broad visual acceptance remain outstanding. Movie work stays
deferred.

## Next and preservation

Keep the new cache private. The existing direct-read flag is a useful opt-in
candidate for subsequent controls and needs no rebuild; defaults remain intact.
Do not present this small saving as stable 30 FPS.

Next attribute the roughly 2.1 ms staging scope to vertex versus index data,
then select reuse only where immutable input identity and batch/resource lifetime
are proven. Previous vertex-only reuse/residency and exact-index geometry lookup
were FPS-neutral; do not repeat those unchanged. Broader binding/uniform/draw
recipes remain unimplemented and need complete live-data dependencies,
invalidation/fault/output proofs and a focused full-audio gain.

All 21 pre-existing authored dirty/untracked files and the protected executable
matched starting hashes before documentation edits. Source remains `ed6b645`
plus preserved local work. Private main/probe rebuilds took about 8.3–8.6 seconds
each, with no full generated-game rebuild or protected-app replacement.

Persistent scripts, apps, source/header variants, hashes and results are under:

`~/Library/Application Support/nWiiURecomp/playtests/render-preparation-2026-12-03/`

Read `CONTINUE.md`. `results.json` retains samples, profiles and limitations;
`candidate2/` has the live proof, seven-window comparison, reverse check and three
profile windows. `original-fast1/` records original-app route/FPS/exit acceptance.
`candidate1/excluded.json` explains the rejected setup. All apps, generated
material, saves and raw logs remain private and outside Git.

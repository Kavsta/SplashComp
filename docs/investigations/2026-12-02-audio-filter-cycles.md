# DRC filter cost: checked memory and exact zero-input cycles

2026-12-02. Source `ed6b645` plus the existing uncommitted music/mute/stream
repairs. Two isolated experimental apps were built; no production runtime,
generator or generated export was changed. The preserved music app is unchanged.

## Result

The DRC final callback `0x025BD190`, especially its loop at `0x025BD28C`, contains
recoverable work. A checked-memory prototype alone did not establish a gameplay
gain. Adding an exact repeating-state shortcut for zero input greatly reduces
the sampled filter scope, with a **small preliminary 0.2–0.3 FPS signal** in
two bracketed fountain comparisons. This does **not** recover the whole known
~1.3 FPS cost of real-time audio, or establish stable 30 FPS.

Keep the cycle prototype outside production pending broader coverage and a
stronger performance comparison. Keep repaired music, the mute button and full
real-time supply. No callback was omitted and no audio clock was slowed.

## Source and correctness evidence

The original loop spans six generated blocks from `0x025BD28C` through
`0x025BD32C`, 41 guest words. It converts an integer sample using a bias double
and stack scratch, applies floating-point filter sections, clamps/converts the
result, updates histories and decrements CTR. Ordinary iterations execute 29
guest instructions; the lower-clamp path takes 27 and upper-clamp path 30.
The lower-clamp loop exits through `0x025BD2F8`; the other path exits at
`0x025BD330`. These details must survive any acceleration.

PPC floating-point helpers are already inline host operations; the sampled
work is not evidence of a heavyweight software FPU. The first prototype reuses
the generated arithmetic/conversion/branch statements and full CPU state, but
validates contiguous sample/scratch/bias spans once before using raw big-endian
accesses. It requires fast memory, a native executor, CTR 1–144, sufficient
instruction budget, bounded finite operand bits and the expected bias. Aliases,
wrap, permissions, registered patches and tracing cause fallback. Validation
failure returns to the original blocks so precise faults are retained.

An early broad prototype produced an extra host invalid-operation flag for an
exceptional random case despite matching guest registers and bytes. Integer
bit-pattern eligibility checks were introduced before floating-point work;
host exception flags remain part of the differential oracle. This is not
permission to relax exceptional-input handling.

The second prototype first verifies that the complete planned input span is
zero. It executes original iterations and records the exact bits of all mutable
paired FPRs (7, 9, 11, 12, 27–30), CR0, GPR0/GPR5 and the exit path. Only after
an identical state repeats, with zero outputs throughout, does it advance whole
cycles. Sample pointer, CTR, PC and the exact observed guest instruction count
advance; the repeating history and scratch bytes remain identical. Budget
boundaries retain the original fallback. A cache of eight states bounds the
search. Zero input alone is insufficient: signed-zero histories can cycle rather
than remain fixed after two iterations. No signed zeros are normalized and no
filter arithmetic is replaced.

The checked-memory version passed **112,652** synthetic comparisons; the cycle
version passed **204,812**, including zero input with nonzero histories,
exceptional values, all four host rounding modes, partial instruction budgets,
precise faults, permissions, aliases and code-patch rejection. Comparisons cover
every CPUContext field, memory bytes and host floating-point exception flags
against the original generated blocks. Cycle advancement was exercised in each
rounding mode: 485,460 guest instructions per mode, 1,941,840 total. These are
finite differential tests, not an exhaustive mathematical proof or an
independent proof of the original PPC implementation.

Before performance testing, bounded mirror execution compared original and
candidate copies without changing the live game. The cycle version passed 64
whole-loop entry states (CTR 144), covering six distinct buffers and four
coefficient sets. All 64 exercised cycle advancement, totalling 204,856 guest
instructions. This covers a short passage, not every soundtrack or later DRC
state. The earlier memory-only live check sampled descending CTR states mostly
within one section, so its 64 cases have narrower coverage.

Both launchers explicitly use cooperative execution (`NWIIU_HOST_THREADS=0`).
This requirement is imposed by the experiment launcher, not enforced inside the
private kernel; do not transplant it into concurrent execution. A production
version would also need maintained code-identity/invalidation guards and a
supported integration point rather than a private generated-shard replacement.

## Focused fountain measurements

Both runs copy the same post-fountain save seed, use Metal, `color-splash-fast`,
`NWIIU_SHADER_OPTIMIZE=1`, a 30 FPS cap, held shader prewarm and synchronous
guest/render execution. Full audio and baseline rendering remain active.
Title/map Return inputs load the colored save block, verified visually; S is
held 1,330 ms and D 2,000 ms once. Mario idle on the fountain's left entrance
steps, tree, flattened Toad, HP 50 / coins 5 were verified before measuring.

Each window has eight seconds settling and twenty seconds measurement. Focus,
input, compilation, capture, mode/proof activity and fault markers invalidate a
window. Heavy capture, live verification and CPU sampling are absent from FPS
windows. One-second swap/presentation reports are correlated observations,
not independent benchmark trials or GPU completion measurements.

| Experiment, in order | Median FPS | One-second range |
| --- | ---: | --- |
| Memory-only baseline | 18.080 | 16.82–18.46 |
| Memory-only candidate | 17.380 | 12.45–18.11 |
| Memory-only baseline | 17.665 | 16.49–18.33 |
| Memory-only candidate | 18.090 | 17.41–18.91 |
| Memory-only baseline | 17.670 | 16.10–18.33 |
| Cycle baseline | 17.260 | 15.63–17.82 |
| Cycle candidate | 17.500 | 17.08–18.02 |
| Cycle baseline | 17.320 | 16.71–17.75 |
| Cycle candidate | 17.655 | 16.91–18.13 |
| Cycle baseline | 17.400 | 16.91–17.98 |

Memory-only's final baseline rejected a focus-changing attempt, then accepted
a clean retry. Its first candidate window has unexplained low reports despite
passing marker checks; retain that evidence. All five cycle windows passed on
their first attempts. Cycle candidate medians exceed the average of their
neighboring baseline medians by 0.210 and 0.295 FPS, about 1–2%. Ranges overlap;
warmup/drift and limited repetitions constrain the conclusion. Do not compare
absolute rates between these processes, or call their difference a new
regression from the historical 18.6–18.7 full-audio checkpoint.

Separate three-second main-thread CPU samples, original/candidate/original:

| Scope | Memory-only | Cycle |
| --- | --- | --- |
| Selected filter-shard/loop ancestry | 5.12 / 3.78 / 5.02% | 3.58 / 0.80 / 4.49% |
| Candidate kernel, subset of above | 0 / 3.32 / 0% | 0 / 0.34 / 0% |

The broader ancestry includes other work in shard 2385. Candidate shares are
subsets, not additional costs. These short sampled shares are not frame
milliseconds. Suspected codec shards 2735/2736 remain around 4.0–4.2% in the
cycle run; their precise algorithm/asset lineage is still unproven. Sampling
and heavy proof were off during performance windows.

Isolated nonzero-input kernel benchmarks were faster (median candidate/reference
time ratios 0.674 memory-only and 0.708 cycle). The reference wrapper calls
original blocks across translation units, whereas the normal dispatcher can
inline some calls. These figures are neither gameplay gains nor measurements
of the zero-cycle speedup.

## Checkpoint and next work

Temporary evidence: `/private/tmp/colorsplash-filter-20261202/`.
Persistent copy:
`~/Library/Application Support/nWiiURecomp/playtests/audio-filter-2026-12-02/`.
Read `CONTINUE.md` there. It contains private prototype sources, build inputs,
tests, FPS JSON including rejected attempts, logs, profiles, executable hashes
and the starting source checkpoint. Raw evidence/generated game code/apps stay
outside Git. Historical manifests retain their original temporary paths.

The original music app SHA256 remains
`842210c60e6e6bfd954359932d48d7a73cbe66cdcd69d38ab390bb41d7cfbe28`.
Memory-only test app: `5d9acd184bdc90efa3f8019220119669ebf8887127485be30072b84e70c61e1d`.
Cycle test app: `226a952d12030d2ca4f76bde8a8e0dca1426d1aec898aeca392b8ed1d29d2546`.
All pre-existing dirty/untracked files matched starting hashes before authored
documentation updates. Both tests stopped normally, exit 0 (PIDs 68672, 69364),
controller baseline, full audio, no input pending. No game is running. No guest
fault, arena exhaustion or live proof failure was logged. No GitHub/fetch/merge/
commit/push operation occurred.

Next: strengthen cycle performance/longer-state coverage before production
integration, and trace the remaining suspected decoder work with bounded PC/LR
and callback attribution. `recomp_02680128` is a sampled site in shard 2735,
not yet a proven decoder identity. Preserve exact coefficients/history, output,
fault behavior, instruction accounting and full audio cadence. Map/gameplay
PCM/underrun validation remains separate; title success does not close it.

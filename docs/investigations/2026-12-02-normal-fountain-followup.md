# Normal fountain FPS follow-up, 2026-12-02

Stopped at the user's usage-limit request. **No game is running.** All runs
in this block exited normally, zero. Stable 30 FPS remains unresolved; no
substantial new FPS improvement is established or promoted. Repaired real-time
music, independent stream bases and the Mute/Unmute button are preserved.

Source remains `ed6b645` plus the pre-existing dirty audio/runtime/docs work.
All new implementation experiments are private, outside the checkout. No
production source/export change, full title rebuild, GitHub access, fetch,
merge, commit or push occurred. Starting hashes of all 19 pre-existing authored
files and the protected working app matched before these documentation edits.

## Normal-renderer geometry lookup

The normal renderer's existing prepared-geometry cache already hits about
98.5%, but constructs a full content key and usually copies index bytes on
every lookup. A private additional tier uses exact structural words, a cheap
index sample for bucket selection, full index-byte comparison and the existing
live vertex-span validation. Index relocation retains identity; different
contents cannot produce a false hit. It owns immutable geometry and has bounded
entry/byte limits. Texture state is excluded because this cache stores decoded
geometry, not texture bindings or shader output. All later draw work remains.

The first smoke prototype included index addresses in identity. It was stopped
before gameplay measurement and revised to handle relocation. The revised
prototype passes 72 checks covering structural changes, forced hash collisions,
index changes, stale sources, eviction, ownership and checked memory views on
sparse, arena and fast memory. At the confirmed fountain, 512 same-draw
comparisons match the original geometry path exactly. These are bounded proofs,
not whole-game rendering equivalence.

Full-audio focused baseline / lookup / baseline / lookup / baseline medians:

**18.250 / 18.130 / 18.250 / 18.310 / 18.095 FPS.**

The candidate's differences from neighboring baseline means are -0.120 and
+0.138 FPS. There is no repeatable gain. Keep private and disabled; a high hit
rate or less key construction does not establish a frame-rate improvement.
One focus-changing attempt for the middle baseline was rejected and retained.

## Function regions with the current renderer and audio

The existing 327-region / 2,232-block prototype was checked again because its
earlier gameplay controls used the older rendering setup. Current export
reproduction matches all region sources byte for byte; all 54 wrapped shards
match the current original instruction bodies. Fresh oracle/test objects linked
against the current runtime pass **160,704 callback-memory cases and 160,704
checked-memory cases**. Earlier interpreter-fixture evidence remains historical;
that fixture was not rerun in this block.

A current-audio runner uses the unchanged production renderer, host threads
zero, optimized shaders, Metal and full real-time audio. The real-state checker
uses independent sparse overlays, compares CPU/access/write/fault outcomes and
restores host floating-point state. It passes **1,154 starting states / 131,548
instructions / 41,568 accesses**, with zero matched fault outcomes or mismatches.
The checker is explicitly disabled before FPS windows.

Focused baseline / regions / baseline / regions / baseline:

**18.120 / 18.210 / 17.930 / 18.105 / 17.960 FPS.**

The two candidate windows exceed neighboring baseline means by about 0.185 and
0.160 FPS. This is a small signal with overlapping sample ranges, not a material
gain or evidence for stable 30 FPS. Keep private; do not expand region coverage
or start a full generated rebuild on this result. Native arithmetic and audio
callbacks were not changed.

Both experiments use the visually confirmed left fountain entrance, copied
post-fountain seed, HP 50/five coins, S 1.33 seconds then D 2 seconds once.
Accepted windows settle eight seconds and measure twenty seconds of pace flip
reports. They are throughput measurements, not proof of unique rendered images.
Measurements from separate apps are not one larger historical A/B percentage.

## Ready, not gameplay-tested: smaller native executable

The original native executable contains **254,610,216 bytes of machine code**.
The export emits standalone block functions as well as dispatchers; a linker
experiment removes unreachable code without changing source, math or cadence.
Only relinking was needed (about 3.5 seconds including artifact/symbol checks).

| Link mode | Machine-code bytes | Whole executable bytes |
| --- | ---: | ---: |
| Normal control | 254,610,216 | 291,633,360 |
| `-Wl,-dead_strip` | 226,032,948 | 242,269,616 |

Both retain the same **3,081 dispatcher symbols and 3,081 registration symbols**.
Standalone block symbols decrease from 394,365 to 130,870. This does not imply
that every removed symbol was a duplicate or that size reduction improves FPS.
The relinked normal control's machine-code section is byte-identical to the
protected working app. Whole-file hashes differ, so do not call the entire
relinked executable byte-identical.

The normal control was launched and the established scripted A presses ran.
The user then requested a stop **before visually confirming or measuring its
fountain scene**. Do not use title, map, save-block-like log rates or its last
swap number as fountain evidence. The smaller executable has not been booted.

Next, if continuing this candidate, run a fresh focused normal / smaller /
normal comparison at the confirmed fountain, with the repaired audio and all
other launch settings fixed. Check startup, route, output and faults. Promote
nothing from binary size alone. No new linker flag was added to production.

## Persistent continuation

Read `CONTINUE.md` under:

`~/Library/Application Support/nWiiURecomp/playtests/normal-fountain-2026-12-02/`

It contains `prep/` (geometry and CPU experiments) and `link/` (link-only
candidate), apps, scripts, checked inputs, hashes, source identities, raw logs,
profiles and per-window results. These game-derived/private artifacts stay out
of Git. Archived launch scripts resolve their own directory; historical run and
build manifests retain temporary paths. Existing source/build archives and the
game dump remain prerequisites. Read the checkpoint before rebuilding or
restarting; use new run names and verify no game is already running.

If the link test is neutral, larger remaining directions include broader
binding/uniform/target preparation with complete dependencies, or actual
per-register promotion in coherent CPU regions. Neither is implemented here.
Earlier whole-context/whole-field local-state prototypes had mixed/worse kernel
results; do not treat another wider routing table as that compiler change.

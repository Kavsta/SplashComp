# Current Color Splash handoff

Updated 2026-11-30. This is the current engineering snapshot; archived reports
are listed in [the documentation index](../README.md).

## Current state

> Day 2026-11-30 (box b2): see [2026-11-30-day.md](2026-11-30-day.md).
> Late 2026-11-30: there is a native LZ11 loop hook (`NWIIU_HLE_LZ11=1|verify`). Verify passed with 0 mismatches over 173 MB. The A/B is NEUTRAL, so it is not promoted.
> The hook is not the cause of the swap-1000 spike.
> Finding: any registered HLE patch costs about 18 % of guest time in the dispatchers' `is_patched` lookup (this also hits WWHD's Yaz0). The fix belongs in the generator; see the day doc.
> Evening (hookcov, `74938e3`): the generator emits the patch test only at blocks that start at a profile hook, and the runtime refuses a hook the module does not cover (regenerate the export after any `[hle_hooks]` change). Mainline vs new is neutral or slightly better; LZ11 on is now a win (boot -7 ms c1, +0.13 ms/flip, scene 2 about 1 s earlier) and is **in `color-splash-fast`**. WWHD old vs new codegen is neutral at the 30 fps pace.
> Swap-1000 spike solved (fifth agent): it was not a busy poll. A census shows the 0x02119EC8 loop is an idle 100 µs sleep poll. The 42 ms core-2 slice is the first VideoToolbox session, created inside the movie's first H264DECExecute (34 ms).
> `NWIIU_H264_PREWARM=1` creates one session at boot. Cluster 250/256 to 198/199 ms, gt50 11 to 10, boot and headroom neutral, frames identical outside the movie phase. It is **in `color-splash-fast`**.
> New diagnostics: `NWIIU_IMPORT_CENSUS`, `NWIIU_PC_SAMPLE`.
> Late (sixth agent): the scene-load spikes are broken down; see the day doc.
> `NWIIU_TEX_COMP_FAST=1` is **in `color-splash-fast`**: texdec at the loads 26-37 to 10-12 ms, and the swap ~587 and ~2713 frames 79-86 to 56-70 ms.
> `NWIIU_MEMCPY_FAST` (in-place guest memcpy) was neutral and stays opt-in.
> The swap-1001-1003 remainder is game work: a codec-like routine on worker 4D899848, plus scattered main-thread code. New diagnostic: `NWIIU_PC_SAMPLE_TOP`.
> Scene-load spikes are cut about 20-30 ms by the shader content memo and fast texture decode.
> Prepared draws reuse 98-99 % of the draw geometry, with verify at 0 mismatches.
> All three are in `color-splash-fast`. Flat-span is NEUTRAL and parked.
> S block: the suspect draw is i=523 (rainbow ramp shader); narrow-BCn decode and mip causes are ruled out.
> Later: a Latte SIN/COS bug (turns, not radians) is fixed behind `NWIIU_LATTE_TRIG_TURNS=1` (in both profiles, `66680d1`); it changes only the rainbow block. The S is still missing (parked); Cemu issues the same draws.

> Overnight 2026-11-30: see [2026-11-30-overnight.md](2026-11-30-overnight.md).
> The crash past the fountain is fixed (arena pressure, `e64731c`), and the route now reaches the next area at 30 fps.
> Cutscenes hold 30 fps; the only spikes are at scene loads. The canal beam streaks are fixed (`f2779a7`).
> Toad grain is the lit paper-normal relief: decode verified, and it needs a hardware reference to judge.
> pad6 reaches an arch passage and the dock.

The native build has reached the fountain area. In the latest stationary
baseline window there, it ran at about 15.3 presented frames per second. The
user reports lighter parts of the earlier area can reach 28–30 FPS. These are
different scenes and are not a matched before/after comparison. Stable 30 FPS
in the fountain remains unverified.

The 120-swap baseline collection counted about 38.04 MB of staged GPU data per
frame, including about 6.02 MB of repeated immutable vertex data (roughly 15.8%
of all uploads). Baseline mode saved zero bytes by design. This measures an
optimization opportunity, not a performance gain.

A Metal trace showed substantial GPU activity. For regular traced frames, the
median active interval union was about 52.67 ms; Fragment, Vertex and Compute
channel medians were 41.02, 28.86 and 11.86 ms. The channels overlap and must
not be added. These traced intervals include possible scheduling and stalls and
are not a normal-play FPS measurement. The heavier passes have not yet been
mapped to specific game shaders or assets.

## Built but not validated in gameplay

An opt-in GPU staging cache can reuse a staged vertex vector when the same
immutable decoded vector appears again in a GPU batch. It keeps shared ownership
until the batch finishes and copies mutable, different or overflow inputs as
usual. Guest memory validation and draw execution remain unchanged. The option
is off in baseline mode and has not had a live gameplay A/B test.

The native target built and five focused runtime tests passed before this
documentation update. The cache must remain opt-in until a same-scene comparison
shows real saved bytes and a repeatable gameplay benefit without rendering
differences.

The opt-in display-list index scratch path helped the previously failing area
transition once. That single passage does not establish long-session stability
or fully resolve arena/descriptor fragmentation.

## Next steps

1. Compare baseline / stage-reuse / baseline at the same stationary fountain
   scene, with a warm shader cache, matched settings and no input or focus loss.
2. If the candidate saves uploads, check image correctness, movement and area
   transitions before considering broader use. If results are inconclusive, leave
   it disabled.
3. Identify the shader IDs and attachment dependencies behind the heavy fragment
   passes before changing render targets, depth behavior or shaders.
4. Continue transition-stability checks after the performance comparison. Movie
   audio/video glitches and remaining visual artifacts are separate open issues.

Older checkpoints and the fragmentation report are preserved in
[the archive](../archive/README.md) and
[the investigations folder](../investigations/2026-11-30-fragmentation.md).
Raw traces, game files and temporary run logs are local test artifacts and are
not stored in this repository.

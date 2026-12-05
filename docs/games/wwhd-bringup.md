# Wind Waker HD bring-up (second profile on the generic runtime)

WWHD (Wii U, EU v0, WUP-P-BCZP) runs on the same generic Wii U recompiler and
runtime (`nWiiURuntime`) as Color Splash. The game is a profile
(`configs/wwhd-eu-v0.toml`), not a fork: game-specific behaviour is either in
the profile or behind an `NWIIU_*` environment gate. No game content (dumps,
keys, textures, message data, screenshots) is part of this tree; supply your
own legally obtained dump.

## Build and run

Build the toolchain as in `../../README.md`, then use `tools/build-wwhd-port.sh` /
`[macOS build guide](../building/macos.md)` with `--config configs/wwhd-eu-v0.toml` and your own dump.
Export the gates below before launching the runner. Scripted input is
available through `NWIIU_PAD_SCRIPT=<file>`; sample scripts for WWHD are in
`tools/wwhd-pad-*.txt` (input scripts only: swap number, buttons, frames).
Script lines may hold the left stick as `<swap> LS:<x>:<y> <frames>`.

## Gates

Correctness set (needed for a correct picture / to progress):

- `NWIIU_IDLE_SKIP=1` skip idle sleeps in virtual time.
- `NWIIU_SWKBD=1` system keyboard HLE (New Game name entry waits on swkbd);
  `NWIIU_SWKBD_TEXT=<name>` pre-types the name, `NWIIU_SWKBD_TRACE=1` logs.
- `NWIIU_POS_INVARIANT=1` (or `=2`, vertex stage only) invariant position math;
  the depth pre-pass and colour pass must produce bit-identical z.
- `NWIIU_GPU_BATCH=2 NWIIU_TEX_SRGB=1 NWIIU_SCAN_SRGB=1 NWIIU_RT_MIP=1
  NWIIU_SHADER_MASK=1 NWIIU_CUBE=1 NWIIU_FETCH4=1 NWIIU_COMP_REPLICATE=1`
  rendering gates.

Speed set (frame-identical, cutscene 13.8 -> ~21+ fps):

- `NWIIU_SHADER_MEMO=1 NWIIU_TRANSLATION_CAP=8192 NWIIU_SCAN_SKIP_DRC=1
  NWIIU_BATCH_FLUSH=128 NWIIU_SCAN_ASYNC=1 NWIIU_VTX_RANGE=1 NWIIU_VTX_CACHE=1
  NWIIU_SYNTH_FAST=1 NWIIU_SCAN_COPY_TABLE=1`
- `NWIIU_SCAN_RGB10_TABLE=1` RGB10A2 sRGB scan encode via tables.
- `NWIIU_SCAN_SKIP_DRC_GUEST=1` skip the DRC guest scan copy.

## Shader list

Follow the generic [shader list bring-up step](bringup-shader-list.md): harvest
the WWHD journals into `configs/wwhd-eu-v0/` once the route is stable, then run
the cold rehearsal and the live-compile gate.

## What this branch adds on top of the shared base

- Profile gate documentation (correctness + speed sets).
- `NWIIU_SCAN_RGB10_TABLE`, `NWIIU_SCAN_SKIP_DRC_GUEST` (+ tests).
- Pipeline journal records carry `mrt_masks`/`mrt_blend`, so prewarm covers
  multi-render-target pipelines (+ test).
- `LS:<x>:<y>` analog stick lines in the pad script (+ tests).
- WWHD pad scripts under `tools/`.

(swkbd HLE, RT_MIP and POS_INVARIANT are already on the shared base.)

## State

Title -> file select -> name entry (SWKBD_TEXT) -> Outset cutscene renders
correctly; HUD / control is reached at about swap 3450. 21-26 fps on an
M5-class machine with the speed set.

Open:

- Walking out of the house is not yet shown.
- Layout placeholder text leaks the glyphs "no"/"ha" (hiragana) in place of
  real text.
- GuestMemory slow path (paged-memory accesses outside the fast mirror).

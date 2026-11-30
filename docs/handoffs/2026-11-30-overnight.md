# Color Splash overnight 2026-11-29 → 11-30

Branch `wiiu/main-sync-2026-11-29` (fork line, base `6a4d9c1`). Every run was on
b2 from a fresh copy of the USER's Port Prisma save. Route scripts are
`prisma-pad2` (canal Toad) and `prisma-pad5` (fountain and beyond).

## Commits

| Commit | What |
|---|---|
| `8d43d72` | gx2: addrlib micro-tile order for 8/16/64/128 bpp elements (`latte_tiling.h`, test `latte_tiling_test`) |
| `35d61bd` | gx2: opt-in upload of the guest's own mip levels, `NWIIU_TEX_GUEST_MIPS` (test in `latte_surface_test`) |
| `e64731c` | gx2: release idle replay blocks under arena pressure. Fixes the crash past the fountain (test in `display_list_retire_test`). |
| `775ea1f` | renderer: diagnostics `NWIIU_VISUAL_TRACE_FMT` and `NWIIU_TEX_DUMP_DIR` |

ctest passes 100/100 on b2 and 101/101 on the laptop.

## 1. Crash past the fountain plaza: fixed (`e64731c`)

- **Symptom.** Pressing A at the fountain and walking on (pad5) faulted at swap ~3917 with
  `GX2 display list replay arena exhausted`.
- **Cause: the arena was fragmented, not full.**
  - About 39k lists were all used within the 120-swap idle window, so the idle pass freed nothing.
  - 74 MB was free, but the largest free block was 199 KB; the failing list needed 209 KB.
- **Fix.** If the idle pass plus coalescing still can't place a list, every list
  not called in the last 2 swaps returns its block, the arena is coalesced, and
  the allocation is retried.
  - This is safe because replay payloads are re-staged on every call anyway.
  - The list being recorded is skipped, because its old block was already returned.
- **Result.** On the same route, the pressure pass fired once (39,014 blocks at swap 3923).
  - The game walks past the plaza into the next area (red walls, shuttered door) and ran until the cap (swap ~8700).
  - It holds 30.0 fps there. The only >60 ms frames fall on the frame-dump interval.
- **Note for Kav.** `retire_stale_display_lists()` can hit the same stale map entry
  (the list being recorded), in theory. The new path skips it explicitly; the old
  idle pass does not.

## 2. Toad grain: not fixed; two real decode bugs fixed along the way

- **Tiling (`8d43d72`).**
  - The renderer used the 32 bpp micro-tile order for 8/16 bpp texels.
  - GX2CopySurface/scan used it for 8/64/128 bpp, together with a 32 bpp macro-tile size.
  - Both now use one addrlib-checked function. `NWIIU_TILE_LEGACY=1` restores the old behaviour for A/B.
  - The Toad itself is BC1 + BC5 + BC4 + BC3, and its R8 inputs are render targets, so this does not change the Toad.
  - Grain metric (mean abs Laplacian, 1x cap): 2.67 → 2.67.
- **Guest mips (`35d61bd`, opt-in).** Uploads the title's own mip levels instead of generated ones.
  - Every 2D chain uploaded with 0 fallbacks.
  - Grain 2.67 → 2.64, i.e. no visible change. Not added to the profile.
- **What the Toad samples** (G-buffer, `ps 60010830`):
  - s0: BC1 sRGB art, aniso 4x, LOD bias -2;
  - s2: BC5 snorm paper normal;
  - s3/s4: BC4 64x64;
  - s15: BC3 noise;
  - s7: a 64x64 R8 per-character paint mask (rt, written by `ps 60012E10`);
  - s12: the 512x512 world paint mask.
- **G-buffer dump.** The per-pixel noise is in the normal buffer (c1, RGBA8 snorm); albedo is smooth.
- **Paint masks.**
  - Every character mask and the world mask are 1.0 (fully painted) in our build.
  - The mask shader reads a 32x512 BC4 step ramp at a per-character vertex UV, so the paint level comes from vertex data. Our decode of the ramp and of the BC5 offset texture looks correct.
- **Next lead.** The normal buffer: the BC5 snorm path (`TEX_SNORM`), the paper-normal tiling at the Toad's scale, and lighting precision.

### Cemu reference: available, but not usable for this Toad

- **Setup.**
  - Debug nightly build at b2 `~/cemunight/Cemu`. I patched it with left-stick pad tokens (LSU/LSD/LSL/LSR, `+` combos); the patch is saved at `work/pmrecomp/cemunight/cemudbg-full-2026-11-30.diff`.
  - The USER save is copied into Cemu's mlc by `~/cemunight/prisma-cemu.sh`.
  - Cemu reaches the canal at frame ~2400 (`pad_prisma2.txt`).
- **Problem.** At the canal, Cemu draws the Toads, flowers and ground spots as flat white silhouettes with no outline or face, which is not how drained objects look in the game.
- **Also:**
  - Its R8 pass dumps are texel noise (dumper issue), so its 0.40 world-mask mean is not real.
  - A real-hardware or release-Cemu capture of this spot is still needed.

## 3. Cutscenes: 30 fps confirmed (HEAD, no frame dumps)

- `cut.sh` (fresh save, pmgame-pad6), dump interval off: median 29.97 fps over 197 windows.
- 17 frames over 50 ms (35 in the earlier dumped run). All of them are at scene loads:

  | Swap | Worst frame |
  |---|---|
  | 6 (boot) | 607 ms |
  | 526-620 | 109 ms |
  | 992-1007 | 88 ms |
  | 2708-2726 | 129 ms |
  | 3254 | 52 ms |

- The earlier ">50 ms on every 150th swap" pattern was the dump interval.
- Open: profile the transition spikes. No shader-compile lines appear at those swaps.

## 4. Other findings

- **White streaks in the canal frame.** Our canal frame (swap 2480) shows two thin white diagonal streaks from the top-left across the scene. Not root-caused.
- **Kav's handoff item 1.** The stage-reuse capture cache belongs to the async capture path, which the profile no longer uses; the plaza is already at 30 fps.
- **Next route step.** pad5 reaches the shuttered-door area by ~swap 4000, and Mario then stands still. A pad6 that explores from there is next.

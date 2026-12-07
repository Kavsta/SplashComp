# Color Splash release notes

## macOS preview

The current candidate adds GamePad layout and MetalFX controls to the window
title bar. Color Splash can display its Wii U GamePad as a corner inset or a
separate window, with mouse and trackpad touch in either layout. USB and
Bluetooth controllers exposed to SDL use the shared runner's VPAD mapping.
The original Wii U GamePad can send input over the network from RWUG on a
powered Wii U. See the [controls guide](../README.md#controls).

The source build generates the runner locally from the player's game dump.
The Color Splash profile includes the LZMA decoder for resource loading,
card and GamePad battle fixes, and a 1,540-entry shader pipeline list. The
launcher keeps saves separate from the build and reuses a per-user cache.
See the [macOS build guide](building/macos.md).

## Verification

| Check | Result |
| --- | --- |
| Toolchain build with stock Homebrew SDL | Builds on Apple silicon. CTest passed 141 checks and skipped two optional SDL render checks. |
| Game project generation | 3,081 shards and all three profile generator options enabled. Regenerated guest source matches the sources behind the reused guest objects. |
| Published gameplay baseline | Cold and warm Port Prisma route and the cold Ruddy Road battle retry completed with zero live shader compiles. The final room sweep extended that same list to 1,540 records. |
| Combined macOS controls build | The live controls run completed 4,500 swaps. The installed build completed a separate 1,200-swap cold-cache smoke run. Both used private saves, prepared all 1,540 pipelines, and logged zero live shader compiles and zero missing HLE imports. |
| Display and controls | Changed all three GamePad layouts and switched MetalFX between native, 2× and 3× during play. Guest logs recorded the mouse press, drag and release. |
| Controller tests | Tested SDL hotplug, buttons, sticks, triggers and neutral input on disconnect with a virtual controller. Tested DSU subscriptions, buttons and analog sticks against a loopback source. Physical Wii U and Wii Remote hardware remain unverified on this Mac. |
| 4K pacing | The cap stayed active. Sustained 4K in the smoke route was about 22–25 FPS. Lower upscale levels reduce presentation cost. |

The covered routes do not represent every first-time cutscene, alternate
battle or effect. A first visit can still have shader or asset-loading
hitches. Windows, Intel Macs and full-game completion are unverified.

## Publication status

The controls update builds on the `951fc63` gameplay baseline. GitHub's
default branch is `main`. At the December 8 release review, the repository
was private and had no published GitHub release, tags, or Actions workflows.

Before public distribution, confirm the [MPL 2.0 transition and asset rights](licensing.md)
and finish a publication review of the history, release files and binaries.
The release review found no game archives, title keys or common credential
patterns in its file-name and text-pattern checks. Three tracked notes
contained user-specific paths. Those paths have been generalized in this
candidate and remain in earlier commits. Record the source commit and
include the applicable notices with any future binary.

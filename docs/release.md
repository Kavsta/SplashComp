# Color Splash release notes

## macOS release candidate

The macOS menu bar shows **GamePad** and **Upscaler** next to **Window**.
Color Splash can display its Wii U GamePad as a corner inset or a separate
window, with mouse and trackpad touch in either layout. USB and
Bluetooth controllers exposed to SDL use the shared runner's VPAD mapping.
The original Wii U GamePad can send input over the network from RWUG on a
powered Wii U. See the [controls guide](../README.md#controls).

The source build generates the runner locally from the player's game dump.
The Color Splash profile includes the LZMA decoder for resource loading,
fixes for unpainted spots and battle card colors, and a 1,337-entry shader
pipeline list. The catalog comes from New Game and early-story checkpoints.
The runner scans the player's dump and prepares the known pipelines on
first launch. Repainting progress follows the save. See the
[macOS build guide](building/macos.md).

## Shader coverage

The room sweep logged 549 coordinate samples across 41 zones. With its
follow-up checks, early-save runs showed rendered geometry in 265 of 267
direct-warp rooms. The remaining two only had completed-save render
evidence, which was excluded from this catalog. Normal play contributed
additional captures from the opening, Port Prisma fountain and Blue
District. The Theater room is also covered by its authored doorway route.

The list stores pipeline metadata and signatures. First-time cutscenes,
alternate battles and effects can still trigger live compilation.

## Verification

| Check | Result |
| --- | --- |
| Clean toolchain at `53da7ab` | Built on an Apple M4 with stock Homebrew SDL. CTest recorded 142 passes and two optional graphics skips. |
| Clean game project generation | Generated 3,081 shards with chain blocks, batch accounting and the lean guard enabled. |
| Catalog scan from the clean toolchain | Resolved all 1,337 entries, 337 signatures and 10 register variants from the European version 0 dump. |
| Local 1,337-pipeline preview | An empty-cache New Game run prepared all 1,337 entries and logged zero live shader compiles through swap 1880. The prepare stage took 14.4 seconds on the test Mac. |
| Earlier 428-pipeline preview | Cold Blue District and Theater fixtures prepared all catalog entries and passed their zero-live-compile checks. |
| Display, audio and controllers | Earlier controls checks covered all GamePad layouts, mouse touch, MetalFX presentation, virtual SDL hotplug and loopback DSU. Physical Wii U GamePad and Wii Remote hardware are unverified. |
| 4K pacing | The launch target is 30 FPS. The earlier 4K smoke route sustained about 22–25 FPS on the test Mac. |

Windows, Intel Macs and full-game completion remain unverified.

## Publication status

The first public release is planned as a tagged source release. Players
build the toolchain and generate the native runner with their own game
files. The release package should contain the documented build entry
points, reviewed shader metadata and applicable notices.

Confirm the [MPL 2.0 transition and asset rights](licensing.md) before
publication. A local scan of the candidate history found personal paths
in five historical file paths. The current tree uses generalized paths.
Review the history planned for publication and confirm the rights to the
tracked artwork and imported material before changing repository visibility.

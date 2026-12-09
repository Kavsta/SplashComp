# SplashComp release notes

## v0.1.0-rc.1 macOS source prerelease

The [private GitHub prerelease](https://github.com/Kavsta/SplashComp/releases/tag/v0.1.0-rc.1)
is tagged `v0.1.0-rc.1` at commit `4c7463df99356283ea38e1c58b8681b1af510e0a`.
Its assets are source archives and a SHA-256 checksum. The repository currently
requires GitHub account access. Players build the toolchain and generate the
game runner locally from their own Wii U dump. Follow the
[macOS build guide](building/macos.md).

All 461 regular files in the local release archive match the tagged source
byte-for-byte. Its SHA-256 matches both GitHub's release asset digest and the
checksum file. The archive inventory contains zero game-data files and zero
`.pkg` installers. These release notes follow the existing tag. Its archive
uses commit `4c7463df99356283ea38e1c58b8681b1af510e0a`.

## Focus switching on main

The macOS runner at `b4f5b3f` skips window presentation while SDL reports
the window as covered, hidden, or minimized. Guest rendering and audio
continue, and a visible separate GamePad window can still present.

On an Apple M4, I switched the game to a placeholder app and back three
times each in a windowed Port Prisma run and a native fullscreen run.
The previous fullscreen run recorded five covered-window presentation
waits of 430–458 ms. The rebuilt runner recorded zero presentation waits
above 100 ms during both switch tests. One fullscreen switch still
coincided with a 209 ms audio queue gap during guest and render work.
The separate GamePad presented while the main window was minimized.
The minimize and restore animations still produced audio gaps in that
separate check.

## What has been exercised

The native Metal runner has reached the title screen, world map and gameplay.
Port Prisma, its adjoining route, shader-sweep rooms and a Ruddy Road card
battle have been exercised. Full-game completion testing remains open.

The macOS menu bar includes **GamePad**, **Upscaler** and **Audio** controls.
The GamePad appears as an inset or separate window, with mouse and trackpad
touch. The shared SDL path maps an SDL-exposed gamepad to VPAD channel 0, and
virtual SDL hotplug has been exercised. The RWUG network-input path has
loopback coverage. Physical Wii U GamePad and Wii Remote testing remains open.
MetalFX 2×/3× presentation and fullscreen 16:9 output have been exercised. The
launcher targets 30 FPS, and recorded demanding scenes have fallen below that
target.

## Shader coverage

The bundled list has 1,729 pipeline entries: the 1,337 captured from New Game
and early-story saves (53da7ab) merged with the earlier route, room-sweep and
battle harvests (nothing trimmed). The room sweep logged 549 coordinate samples across 41
zones. Early-save runs showed rendered geometry in 265 of 267 direct-warp
rooms. The remaining two had completed-save evidence only, which the catalog
excluded. Normal play contributed captures from the opening, Port Prisma
fountain and Blue District. The Theater room is covered by its authored
doorway route.

An empty-cache New Game preview prepared all 1,337 listed entries and logged
zero live shader compiles through swap 1880. One test Mac completed the
preparation stage in 14.4 seconds. This records that preview run. New cutscenes,
alternate battles, effects and other unrecorded draws can trigger live
compilation during play.

## Verification record

| Check | Result |
| --- | --- |
| Clean toolchain at `53da7ab` | Built on an Apple M4 with stock Homebrew SDL. CTest recorded 142 passes and two optional graphics skips. |
| Clean game project generation | Generated 3,081 shards with chain blocks, batch accounting and the lean guard enabled. |
| Catalog scan from the clean toolchain | Resolved all 1,337 entries, 337 signatures and 10 register variants from the European version 0 dump. |
| Earlier catalog preview | Cold Blue District and Theater fixtures prepared all listed entries and passed their zero-live-compile checks. |
| Display, audio and input | Earlier checks covered GamePad layouts, mouse touch, MetalFX presentation, virtual SDL hotplug and loopback DSU. Physical Wii U GamePad and Wii Remote testing remains open. |
| 4K smoke route | Recorded about 22–25 FPS on the test Mac. |

The build guide targets Apple silicon. Windows, Intel Macs and full-game
completion testing remain open. The evidence in this section comes from the
cited builds and runs.

## License and review status

The project's current governing terms remain in the root [LICENSE](../LICENSE).
They define non-commercial use, attribution, redistribution and AI-training
conditions. The proposed MPL 2.0 transition remains pending permission and
rights review. See the [licensing notes](licensing.md).

Broader publication still requires review of rights for the tracked project
and Studio images, the Studio import's provenance, and the scope of the
generated shader metadata. A historical path audit found six distinct source
paths with old `/Users/…` patterns across the available Git history. The
current tracked tree uses generalized paths. Review the planned history and
notices before changing repository visibility.

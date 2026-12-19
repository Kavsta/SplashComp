# SplashComp

SplashComp is an experimental native recompilation of Paper Mario: Color
Splash for Apple silicon Macs, built on the shared nWiiURecomp Wii U toolchain.
It is an independent fan project developed separately from Nintendo.
Players build the runner locally from their own Wii U game dump, which stays
on their machine.

## What has been exercised

- The native Metal runner has reached the title screen, world map and gameplay.
  Port Prisma, the adjoining route, shader-sweep rooms and a Ruddy Road card
  battle have been exercised. Full-game completion testing remains open. Wind
  Waker HD EU v0 is a separate experimental profile.
- Color Splash ships a 1,337-entry pipeline list captured from New Game and
  early-story saves. On first launch from a decrypted folder, the runner scans
  your game dump, prepares the listed pipelines and keeps a per-user cache.
  Your save tracks which objects you have repainted. This catalog covers
  captured draws. An unrecorded
  cutscene, effect or other draw can trigger live compilation during play.
- The macOS menu bar’s **GamePad** menu moves the Wii U screen between the
  corner inset, a separate window, and hidden. Click and drag in either
  visible GamePad display to touch it.
- The menu bar’s **Upscaler** menu selects native presentation, MetalFX 2×,
  or MetalFX 3×. With the game's 1280×720 TV image, 3× produces 3840×2160.
  The TV picture stays 16:9 in fullscreen and adds black bars where needed.
  The launcher's 30 FPS cap stays active at each scale. Demanding scenes
  can fall below 30 FPS.
- The menu bar’s **Audio** menu toggles mute for the game.

See [release notes and verification](docs/release.md) and the
[shader prewarm guide](docs/games/bringup-shader-list.md).

## Build and play on macOS

Allow roughly **25–45 minutes** for a first build on an M4 Mac after setup.
This is a planning estimate for the four-job build in the
[macOS guide](docs/building/macos.md#build-time). First-launch shader
preparation takes additional time. Open the existing runner to play again.

Install Xcode Command Line Tools and Homebrew, then use the
[macOS build guide](docs/building/macos.md) to build the tools and generate the
runner. Build the tools and run their synthetic tests without game files.
Use the game’s main RPX to generate the runner. At launch the runner can
read game data from the original decrypted folder or a `.wua` archive.

After building the runner, launch it with a persistent save path.

```sh
./tools/run-color-splash-macos.sh "/path/to/your/game" \
  --save-root "$HOME/Library/Application Support/nWiiURecomp/saves/color-splash"
```

The launcher accepts the game directory, `code/main.rpx` or a `.wua` file.
Reuse the same save root to continue your existing progress. The default
shader cache is `~/Library/Caches/nWiiURecomp/color-splash/shaders`.
See the [WUA build and launch instructions](docs/building/macos.md#optional-use-a-wua-archive).
Keep game dumps, keys, saves, private caches and generated game code out of Git.

## Controls

Open **Controls → Configure…** from the macOS menu bar while the game is
running. Choose Player 1's input source and connected controller, then click
a binding and press a key, controller button, or stick direction. If that
input already belongs to another action, the two bindings swap. Use
**Clear** to remove a binding or **Restore Defaults** to put the original
bindings back. Color Splash has one player slot.

The keyboard defaults are **A = Space**, **B = Enter**, **X = T**, and
**Y = Y**. **WASD** and **IJKL** control the left and right sticks.
The arrow keys are the D-pad, and **P** is Plus.

For manual edits, choose **Controls → Edit Bindings File…** to open
`~/Library/Application Support/nWiiURecomp/splash-controls.ini`. Save your
changes and choose **Controls → Reload Bindings** to apply them. Blank values
clear bindings. Wii U GamePad input through DSU uses the physical GamePad's
button layout.

### Mouse, trackpad and SDL gamepads

Use the mouse or trackpad for GamePad touch. A gamepad exposed to SDL uses the
VPAD mapping. By default, the first available gamepad maps to Wii U VPAD
channel 0. The right face button is Wii U A, and the bottom face button is Wii U B.

If SDL does not recognize a controller layout, use **Setup Mapping** and **Copy** in SDL's
[`testcontroller`](https://github.com/libsdl-org/SDL/blob/main/test/testcontroller.c)
tool. Save the copied mapping line in
`~/Library/Application Support/nWiiURecomp/controllers.txt` for the Color Splash
launcher, or set `NWIIU_CONTROLLER_MAPPINGS` for any shared runner.
See [SDL's mapping format](https://wiki.libsdl.org/SDL3/SDL_AddGamepadMapping).

For a Wii Remote or extension, macOS must expose it to SDL, such as through a
compatible HID adapter. Exposed Wii Remote buttons and axes can map to the
VPAD. Dolphin handles its direct Wii Remote mode internally. Guest Wii Remote
channels and IR pointing are outside the VPAD mapping.

### Original Wii U GamePad

Run [RWUG Client](https://github.com/Kneemund/RWUG-Client) on a powered Wii U
on the same network in **DSU** mode. Put the Wii U's IPv4 address on the first
line of `~/Library/Application Support/nWiiURecomp/dsu-server.txt`, or set
`NWIIU_DSU_SERVER` to the address in the shared runner's environment. The
default UDP port is 26760.

RWUG sends button, stick, touch and motion samples. The Mac displays the
GamePad screen, and mouse input remains available. The RWUG network-input path
has loopback coverage. Physical Wii U GamePad and Wii Remote testing remains
open. Direct Wi-Fi and video streaming with
[Cemu-GP](https://github.com/Towphy/Cemu-GP) require Linux and a compatible
Wi-Fi adapter.

## Current source release

The [`v0.1.0-rc.1` GitHub release](https://github.com/Kavsta/SplashComp/releases/tag/v0.1.0-rc.1)
provides source archives and a SHA-256 checksum. Build the toolchain and
generate the game runner locally from your own dump. The repository is
currently private and requires an account with access. See the
[macOS build guide](docs/building/macos.md) and
[release notes and verification](docs/release.md).

The runner stores saves, shader caches and controller settings in the
established `nWiiURecomp` application-support and cache directories.

## Project documentation

- [Build guide](docs/building/macos.md)
- [Release notes and verification](docs/release.md)
- [Changelog](CHANGELOG.md)
- [Supported configuration variables](docs/env.md)
- [Documentation index](docs/README.md)
- [Licensing and third-party attribution](docs/licensing.md)

SplashComp descends from nWiiURecomp, which originated with Volodymyr Vovchok
(BlackLine Interactive). See the current [project license](LICENSE) and
[licensing and attribution notes](docs/licensing.md). The Git history records
additional contributors, including computerguy526 and Kavsta.

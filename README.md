# Paper Mario: Color Splash Recomp

An experimental native recompilation of Paper Mario: Color Splash for Apple
silicon Macs, built on the shared nWiiURecomp Wii U toolchain. This fan project
is independent of Nintendo. Build the runner from your own Wii U game dump.

## What works

- The native Metal runner reaches the title screen, world map and gameplay.
  Port Prisma, the adjoining route, shader-sweep rooms and a Ruddy Road card
  battle have been exercised. Wind Waker HD EU v0 is a separate experimental
  profile.
- Color Splash ships a 1,337-entry pipeline list captured from New Game and
  early-story saves. On first launch, the runner scans your game dump, prepares
  the listed pipelines and keeps a per-user cache. Your save tracks which
  objects you have repainted. A new cutscene, effect or other unrecorded draw
  can still compile during play.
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

Install Xcode Command Line Tools and Homebrew, then use the
[macOS build guide](docs/building/macos.md) to build the tools and generate the
runner. No game files are needed to build the tools or run their tests.
The runner needs the game's main RPX and the rest of the associated game dump
in its original directory structure.

After building the runner, launch it with a persistent save path.

```sh
./tools/run-color-splash-macos.sh "/path/to/your/game" \
  --save-root "$HOME/Library/Application Support/nWiiURecomp/saves/color-splash"
```

The launcher accepts the game directory or the full path to `code/main.rpx`.
Reuse the same save root to continue your existing progress. The default
shader cache is `~/Library/Caches/nWiiURecomp/color-splash/shaders`.
Keep game dumps, keys, saves, private caches and generated game code out of Git.

## Controls

### Mouse and native USB or Bluetooth controllers

Use the mouse or trackpad for GamePad touch. A supported wired or Bluetooth
controller works through SDL in the shared runner. Xbox, PlayStation, Nintendo
Switch and other SDL-mapped controllers can be connected before launch or
plugged in while playing. The first available gamepad maps to Wii U VPAD
channel 0. Face buttons map by position. The right face button is Wii U A,
and the bottom face button is Wii U B.

To remap a controller, use **Setup Mapping** and **Copy** in SDL's
[`testcontroller`](https://github.com/libsdl-org/SDL/blob/main/test/testcontroller.c)
tool. Save the copied mapping line in
`~/Library/Application Support/nWiiURecomp/controllers.txt` for the Color Splash
launcher, or set `NWIIU_CONTROLLER_MAPPINGS` for any shared runner.
See [SDL's mapping format](https://wiki.libsdl.org/SDL3/SDL_AddGamepadMapping).

For a Wii Remote or extension, macOS must expose it to SDL, such as through
a compatible HID adapter. Wii Remote buttons and axes can map to the VPAD.
Dolphin handles its direct Wii Remote mode internally. Guest Wii Remote
channels and IR pointing are outside the VPAD mapping.

### Original Wii U GamePad

Run [RWUG Client](https://github.com/Kneemund/RWUG-Client) on a powered Wii U
on the same network in **DSU** mode. Put the Wii U's IPv4 address on the first
line of `~/Library/Application Support/nWiiURecomp/dsu-server.txt`, or set
`NWIIU_DSU_SERVER` to the address in the shared runner's environment. The
default UDP port is 26760.

RWUG sends button, stick, touch and motion samples. The Mac displays the
GamePad screen, and mouse input remains available. Direct Wi-Fi and video
streaming with [Cemu-GP](https://github.com/Towphy/Cemu-GP) require Linux and
a compatible Wi-Fi adapter.

## Project documentation

- [Build guide](docs/building/macos.md)
- [Release notes and verification](docs/release.md)
- [Changelog](CHANGELOG.md)
- [Supported configuration variables](docs/env.md)
- [Documentation index](docs/README.md)
- [Licensing and third-party attribution](docs/licensing.md)

nWiiURecomp originated with Volodymyr Vovchok (BlackLine Interactive).
See the [inherited license](LICENSE) and the
[proposed MPL 2.0 transition](docs/licensing.md). The Git history records
additional contributors, including computerguy526 and Kavsta.

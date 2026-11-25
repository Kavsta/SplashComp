# Paper Mario: Color Splash Recomp

This repository contains an experimental native recompilation of **Paper
Mario: Color Splash** for macOS, built on the nWiiURecomp Wii U analysis,
recompilation, and runtime toolchain. The project translates Wii U PowerPC
code into C++ and supplies the Cafe OS, GX2 graphics, input, filesystem, and
other runtime services the game expects.

The game is **not yet a complete or reliably playable native port**. The
current build has reached and rendered the title screen. After input, the
transition/movie rendering path still has a GX2 uniform-block issue. This
project is under active reverse engineering; a successful build does not mean
the game is fully working.

## Current status

As of 24 November 2026:

- The native Color Splash runner builds and starts on the development Mac.
- The title screen has rendered coherently in a recorded run.
- The VideoToolbox H.264 path decoded 607 frames during a game run, but visible
  movie playback has not been verified.
- Around draw 53,501, the renderer falls back because pixel uniform block 0
  is unbound. The leading investigation is whether uniform-resource state in
  raw PM4 display lists is missing from the native GX2 state; that cause has
  not yet been confirmed.
- A diagnostic run reached its configured instruction limit without the
  earlier guest-memory fault. Gameplay beyond the title/transition remains
  unverified.

See [`TODO.md`](TODO.md) for the active backlog and
[`RENDERING-HANDOFF.md`](RENDERING-HANDOFF.md) for the evidence and next steps
for the rendering issue. The macOS collaborator setup is in
[`MACOS_BUILD.txt`](MACOS_BUILD.txt).

## How the toolchain works

```text
Wii U RPX/RPL
    │
    ▼
nWiiUAnalyzer ── parses files, relocations, functions, and control flow
    │
    ▼
nWiiURecomp ──── emits C++ PowerPC instruction implementations and project files
    │
    ▼
nWiiURuntime ─── provides guest memory, Cafe OS services, GX2/Latte graphics,
    │             input, filesystem support, and the Espresso interpreter
    ▼
Color Splash native executable (SDL3 + Vulkan; MoltenVK on macOS)
```

The interpreter is also used as a fallback and debugging reference. The
recompiler and runtime are general-purpose components; game-specific settings
are kept in profiles under [`configs/`](configs/). The checked-in
[`configs/color-splash.toml`](configs/color-splash.toml) identifies the Color
Splash target. The same upstream toolchain has a separate Wind Waker HD
development path; that does not mean Color Splash has the same compatibility
or validation status.

## Repository layout

| Directory or file | Purpose |
| --- | --- |
| `nWiiUAnalyzer/` | Parses RPX/RPL files and recovers executable structure. |
| `nWiiURecomp/` | PowerPC-to-C++ lifter, generated-project writer, analyzer tools, and shader asset tools. |
| `nWiiURuntime/` | Guest memory, interpreter, Cafe OS HLE, GX2/Latte renderer, input, and platform services. |
| `configs/` | Per-game profiles; includes the Color Splash profile. |
| `tools/` | Build and Cemu-port helper scripts. |
| `MACOS_BUILD.txt` | macOS setup and Color Splash build guide for collaborators. |
| `TODO.md` | Known issues and planned work. |
| `RENDERING-HANDOFF.md` | Current uniform-block investigation notes. |

`nWiiUStudio/` contains an imported GUI prototype. It is off by default and is
not currently a supported build target.

## Quick start

```sh
# Paper Mario: Color Splash
NWIIU_PROFILE=color-splash-fast NWIIU_LOAD_OVERLAY=1 <your launch command>
# Wind Waker HD
NWIIU_PROFILE=wwhd-fast <your launch command>
```

`NWIIU_PROFILE` exports the recommended gate set for the game (variables you set
yourself are never overridden; `color-splash` / `wwhd` give the correctness set
without the speed gates). Without it the Color Splash display-list shader gate
(`NWIIU_DL_PATCH_SHADERS`) is off, so UI draws fall to the software path and the
title screen shows garbage; Wind Waker HD needs `NWIIU_POS_INVARIANT=1` or black
tiles appear on characters. `NWIIU_LOAD_OVERLAY=1` shows a loading card during
long loads.

## Build on macOS

You need Xcode Command Line Tools, Homebrew, CMake, a C++20 compiler, OpenSSL,
zlib, shaderc, SDL3, and Vulkan/MoltenVK for the graphical runner. The
collaborator guide has setup and troubleshooting details.

Install the Homebrew dependencies:

```sh
brew install cmake pkgconf openssl@3 zlib shaderc sdl3 molten-vk
```

Configure and build the analyzer, runtime, recompiler, and test executables:

```sh
export PKG_CONFIG_PATH="$(brew --prefix shaderc)/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
cmake -S . -B build \
  -DCMAKE_BUILD_TYPE=Release \
  -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)" \
  -DCMAKE_PREFIX_PATH="$(brew --prefix)"
cmake --build build -j4
```

These commands build the toolchain; they do not include a game executable.
Game files and title keys are not included in this repository. To generate and
build the experimental Color Splash runner, use your own legally obtained
dump and follow the complete steps in [`MACOS_BUILD.txt`](MACOS_BUILD.txt).
Keep game files, keys, generated shards, and build output outside version
control.

The general CTest suite can be run with:

```sh
ctest --test-dir build --output-on-failure
```

### Native movie path (optional)

`NWIIU_NATIVE_MOVIE=1` keeps each decoded H.264 frame on the host and lets the
game copy only a small tag through its own texture upload; the renderer then
builds the movie textures straight from the host frame. `NWIIU_NATIVE_MOVIE=2`
additionally presents the decoded frame directly when a game frame is nothing
but the movie (a matrix can be chosen with `NWIIU_NATIVE_MOVIE_MATRIX=bt601_full|bt601|bt709`).
The game keeps driving decode, timing, audio and end of movie. Default off.

## Scope and limitations

- This is an experimental recompilation project, not a drop-in Wii U emulator.
- Native game compatibility is incomplete. Graphics, movie playback, audio,
  controller configuration, and later gameplay still need validation.
- macOS H.264 decoding uses VideoToolbox; the current implementation does not
  provide an equivalent decoder on other operating systems.
- A Cemu installation is not needed to build or launch the native Color Splash
  runner. Cemu is a separate host path used by the upstream WWHD port.
- Do not commit or distribute game dumps, title keys, copyrighted assets, or
  generated game code. Users must provide their own game files.

## Related work

This project builds on [nWiiURecomp](https://github.com/BlackLineInteractive/nWiiURecomp).
The runtime and graphics investigation also refer to
[Cemu](https://github.com/cemu-project/Cemu),
[Decaf-emu](https://github.com/decaf-emu/decaf-emu),
[WiiUBrew](https://wiiubrew.org/wiki/Hardware/GX2), and
[CafeGLSL](https://github.com/Exzap/CafeGLSL).

## License and attribution

The repository's current `LICENSE` file is an invalid placeholder rather than
a usable license text. Confirm and replace it with the intended license before
redistributing this project. This repository does not include Nintendo game
data or SDK files.

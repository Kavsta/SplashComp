# Paper Mario: Color Splash Recomp (Wii U runtime, working line)

This repository is a generic Wii U static recompiler and runtime for macOS
(Apple Silicon), built on the nWiiURecomp analysis, recompilation and runtime
toolchain. It translates Wii U PowerPC code into C++ and supplies the Cafe OS,
GX2/Latte graphics, input, filesystem and other runtime services a game expects.
Games are **profiles** on one shared runtime (`configs/`), not forks. Two
profiles exist: **Paper Mario: Color Splash** (the primary target) and
**The Legend of Zelda: The Wind Waker HD** (bring-up).

The `main` branch of this repository is the publication line. See [`WORKING-LINE.md`](WORKING-LINE.md)
for its source history and [`CHANGELOG.md`](CHANGELOG.md) for published changes.
Neither game is a finished port: both are experimental and incomplete.

No game content is included. You must supply your own legally obtained game
files; keep dumps, keys, generated code and build output out of version control.

## Status

Local checkpoint, 2026-12-02: the pinned friend integration and four safety
fixes are present. Save → fountain → adjacent-area traversal has succeeded.
The optional fragment optimizer has a measured matched-scene benefit; later
canonical optimized entrance runs hold about **20 FPS**, with lower rates at
other angles. Stable 30 FPS is unresolved. Typed replay and staging/region
experiments did not establish additional gameplay FPS gains and remain disabled.
See the [complete local publication handoff](docs/handoffs/2026-12-02-publication.md)
for implemented changes, tests and remaining bugs included in this revision.

The table below records **earlier upstream benchmarks**, not current local
acceptance. Those figures were measured on Apple M5-class test machines (a 16 GB base M5 shared with other
jobs, so about +-20 % noise, and a second M5 machine). Frame-rate figures are
swaps (presented frames) per second.

| Game | What works (measured) | Speed | Known gaps |
| --- | --- | --- | --- |
| Paper Mario: Color Splash | Title screen renders and matches a reference renderer (Cemu) closely: grid mean difference about 3/255 at swap 600 with `NWIIU_SCAN_SRGB=1` (not pixel-exact). Opening movie plays (brighter and closer to the reference after the sRGB fixes; frame-exact comparison not possible). Port Prisma harbour renders about 2/255 from the reference except water, and reaches **controllable Mario** (HUD, walking, camera, "Read" prompt, hammer press) within 150 s. Paper characters no longer hatch or flicker with `NWIIU_POS_INVARIANT=2`. | With `NWIIU_SWAP_PACE=1`: held at 29.95-29.99 swaps/s (the console rate; interval 2) with the guest clock tied to wall time. Uncapped (`NWIIU_SWAP_PACE=0`), harbour: 20 swaps/s with no speed gates, 34-35 with the speed set, 39.0 with `NWIIU_GMEM_FAST=1`, 40.8 with `SCAN_GUEST_LAZY` + `VTX_VIEW` as well (M5 test machine; frames byte-identical across these sets). | First battle, painting/paint use and leaving the harbour have **not been reached** in a run yet (runs are 150 s capped and no save is available to continue from). First visit to a new area stutters while shaders compile (169 frames over 50 ms in a cold-cache run, 15 warm); boat close-up runs 22-25 swaps/s. Water and movie colour are close, not exact. |
| The Wind Waker HD (EU v0) | Title, file select, name entry (`NWIIU_SWKBD`), Outset cutscene and HUD render correctly with the profile gates. | With `NWIIU_SWAP_PACE=1`: 29.97-29.99 flips/s on a 16 GB base M5 (the slower of the two test machines). Uncapped Outset cutscene, 150 s: median 20.6 fps without `NWIIU_GMEM_FAST`, 32.4 with it (about +50 % swaps; +-20 % box noise). | Walking out of the house is not yet shown (the scripted pad scripts do not get past the dialogue). Placeholder glyphs ("no"/"ha") leak into some layout text. No 2x run done. `NWIIU_POS_INVARIANT=1` is required or black tiles appear on characters. |

Movie diagnostic run (2026-11-26): a controlled native run decoded 2,500
1280x720 frames through timestamp 83.416 s; H264DECEnd and H264DECClose returned
success. That run stopped in coreinit.OSLockMutex with a null mutex argument
before a post-movie scene appeared. Later manual/save-based runs reached the
fountain and the adjacent area; the historical stop is not the latest run state.
Unoptimized fountain comparisons were around 15 FPS; staging/reuse tests saved
traffic without increasing FPS. Optional shader optimization and later profiling
are summarized above. These different scenes/configurations are not interchangeable.
Separate opening-scene
observations include about 22–25 FPS in the initial dialogue view, 17–18 FPS in
the Mario/Peach introductions, and a black, misshapen silhouette-like artifact
near Mario in a Plaza capture. Its cause remains under investigation. See the
[current handoff](docs/handoffs/current.md) for measurement details and next steps.

Not verified: the first battle, painting mechanics, leaving the harbour, later
gameplay, other titles, non-macOS hosts and Intel Macs. A passing build does not
mean a game is fully playable.

## Requirements

- macOS on Apple Silicon (tested on M-series; the recommended speed gates were measured on M5).
- Xcode Command Line Tools, Homebrew, CMake, a C++20 compiler, OpenSSL, zlib,
  shaderc and SDL3 for the graphical runner. Color Splash defaults to direct
  Metal; Vulkan/MoltenVK is needed only when selecting that backend.
- Your own legally obtained game dump (see [`docs/building/macos.md`](docs/building/macos.md)).
- Optional: MetalFX (`NWIIU_UPSCALE=metalfx`) needs a macOS version that provides it.
- macOS H.264 movie decoding uses VideoToolbox; there is no equivalent on other systems.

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
| `configs/` | Per-game profiles (Color Splash, Wind Waker HD EU v0). |
| `tools/` | Build and Cemu-port helper scripts. |
| `docs/` | Build guide, runtime reference, game bring-up notes, handoffs, and dated archive. Start at [docs/README.md](docs/README.md). |
| `TODO.md` | Current issues and next work. |
| `RENDERING-HANDOFF.md` | Compatibility pointer to the current handoff and archived rendering history. |
| `CHANGELOG.md` | Dated changes on the working line. |
| `WORKING-LINE.md` | How this repository relates to its source branch. |

`nWiiUStudio/` contains an imported GUI prototype. It is off by default and is
not currently a supported build target.

## Quick start

After building the toolchain and generating your game runner (see Build below),
launch the runner with one of:

```sh
# Paper Mario: Color Splash
NWIIU_PROFILE=color-splash-fast NWIIU_LOAD_OVERLAY=1 <your launch command>
# The Wind Waker HD
NWIIU_PROFILE=wwhd-fast <your launch command>
```

`NWIIU_PROFILE` exports the recommended gate set for the game before any gate is
read; variables you set yourself are never overridden (an explicit `NWIIU_X=0`
wins). `color-splash` / `wwhd` give the correctness set; the `-fast` variants add
the speed set. Both game profiles include `NWIIU_SWAP_PACE=1` (30 fps pacing).
`NWIIU_LOAD_OVERLAY=1` shows a loading card instead of unusable frames during long
loads and shader builds. The full gate list is in [`docs/env.md`](docs/env.md).

For uncapped benchmarking add `NWIIU_SWAP_PACE=0`; `NWIIU_SWAP_PACE_STATS=1`
prints flips per second and a flip-interval histogram.

### Optional quality (all default off)

- `NWIIU_RES_SCALE=2`: native 2x scene targets (colour, G-buffer, depth). Sharpest,
  but heavy: on a base M5 the Color Splash harbour dropped from 68.7 to 21.4 fps
  (same scene, 1x vs 2x), so use it on Pro/Max-class chips that hold well above
  30 fps at 1x. It is mutually exclusive with MetalFX (RES_SCALE wins).
- `NWIIU_UPSCALE=metalfx NWIIU_UPSCALE_SCALE=2`: MetalFX spatial upscale of the
  presented frame. Smooths edges but not texture detail; costs about 9 ms per
  frame (a CPU round trip; 41.8 fps in the same scene on the base M5).

### Troubleshooting

- **Garbled title screen (a full-screen glyph atlas or a huge GamePad icon, tearing
  lines):** the game's display-list shader gate is off because no profile is set.
  Launch with `NWIIU_PROFILE=color-splash` (or `-fast`). The runtime also prints a
  one-line hint to stderr, and `NWIIU_LOAD_OVERLAY=1` shows the loading card instead.
- **Black 32x32 tiles or blotches on Wind Waker HD characters:** `NWIIU_POS_INVARIANT=1`
  is missing; use `NWIIU_PROFILE=wwhd`.
- **Hatched or flickering paper characters in Color Splash:** `NWIIU_POS_INVARIANT=2`
  is missing; use `NWIIU_PROFILE=color-splash`.
- **Runs faster than the console:** set `NWIIU_SWAP_PACE=1` (included in the profiles).
- **Stutter when entering a new area:** shaders compile on first sight; a warm shader
  cache removes most of it.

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
dump and follow the complete steps in [`docs/building/macos.md`](docs/building/macos.md).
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

For a standard macOS launch with the Color Splash profile, use the helper after
building the native runner:

    ./tools/run-color-splash-macos.sh /absolute/path/to/the/game

It accepts either the game directory or the full path to code/main.rpx. Add
runner options after the game path when needed.

## Scope and limitations

- This is an experimental recompilation project, not a drop-in Wii U emulator.
- Native game compatibility is incomplete. Audio, controller configuration, and
  later gameplay still need validation.
- macOS H.264 decoding uses VideoToolbox; there is no equivalent decoder on other
  operating systems.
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

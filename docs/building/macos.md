# Build SplashComp on macOS

Use an Apple silicon Mac with Xcode Command Line Tools and Homebrew. The
standalone game runner uses SDL3 and Metal. MetalFX is optional and requires
macOS 13 or later with system support for the scaler. The toolchain builds
without a game dump.

## Build time

Budget **25–45 minutes** for the first build on an Apple M4 with 16 GB of
memory using `--parallel 4`. This estimate uses WiiURecompMac as a
reference. Its Color Splash builds took about 22 minutes for EU v0 and
27 minutes for USA v16. The standalone commands below target EU v0.
Allow additional time to install dependencies and prepare shaders when
the game first starts.

Most of the wait is in step 3, where Ninja compiles thousands of generated
C++ files. Its `[completed/total]` counter tracks build steps, and some
take longer than others. Fewer parallel jobs or other apps using memory
can increase the time. Keep `build/` and `export/color-splash/` to reuse
unchanged work on later builds. You only need the launch command to play
again.

## 1. Install dependencies

```sh
xcode-select --install
brew install cmake ninja pkgconf openssl@3 shaderc spirv-cross spirv-tools sdl3 zstd python
```

Xcode provides the zlib headers and libraries. SPIRV-Cross supplies the
Metal shader translator. SPIRV-Tools enables the optional shader optimizer.
Zstd enables WUA archive support.
Install MoltenVK separately if you plan to select the Vulkan backend.

## 2. Clone and build the toolchain

```sh
git clone --branch main https://github.com/Kavsta/SplashComp.git
cd SplashComp
export PKG_CONFIG_PATH="$(brew --prefix shaderc)/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)" \
  -DCMAKE_PREFIX_PATH="$(brew --prefix)"
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

The GitHub repository is currently private. Use an account with access.
The `v0.1.0-rc.1` release provides source archives and a SHA-256 checksum.
Follow these steps to build the toolchain and generate a runner locally.
Studio is a separate prototype and its build option stays off for these
commands. The CTest suite uses synthetic fixtures. The graphical tests
need access to a macOS graphics session and can skip when a backend or
optional SDL feature is unavailable.

## 3. Generate and build Color Splash

Keep your own decrypted Wii U dump outside the clone. Preserve the
`code/`, `content/` and, if present, `meta/` directories. Point
`GAME_RPX` at the game's main executable. The tested dump is the
European Color Splash release, title ID `000500001F600B00`, version 0.

```sh
export GAME_RPX="/absolute/path/to/your/game/code/main.rpx"
./build/nWiiURecomp/nwiiu-recompile \
  --config configs/color-splash.toml "$GAME_RPX" export/color-splash
cmake -S . -B build/color-splash -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)" \
  -DCMAKE_PREFIX_PATH="$(brew --prefix)" \
  -DNWIIU_GENERATED_PROGRAM="$PWD/export/color-splash" \
  -DNWIIU_GENERATED_PREFIX=paper-mario-color-splash
cmake --build build/color-splash --target paper-mario-color-splash-native --parallel 4
```

A successful generation reports `chain-blocks=on`,
`batch-accounting=on` and `lean-guard=on`. Regenerate if you switch game
revision or use a stale export. The output contains thousands of C++ shards
and takes several GB to build. Reduce to `--parallel 2` if memory is tight.

### Optional patched SDL for faster MetalFX

Stock Homebrew SDL works for standard presentation. This project's SDL
patch exposes Metal handles so eligible 2× and 3× presentation can avoid
a GPU-to-CPU readback. Build it locally before configuring the game target.

```sh
./tools/sdl-patched/build.sh "$PWD/build/sdl3-patched-install"
```

Add `-DSDL3_DIR="$PWD/build/sdl3-patched-install/lib/cmake/SDL3"` to
the game CMake configure command and rebuild. The launch log prints
`SDL-METAL-HANDLES patched=1` with the patched build.

### Optional SDL controller mapping tool

After the patched SDL build above, its source directory is available under
`build/sdl3-patched-src`. Build the upstream mapping utility from that source.

```sh
cmake -S build/sdl3-patched-src/SDL3-3.4.20 -B build/sdl3-controller-mapper -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DSDL_TESTS=ON -DSDL_TEST_LIBRARY=ON
cmake --build build/sdl3-controller-mapper --target testcontroller --parallel 4
SDL_JOYSTICK_HIDAPI_WII=1 ./build/sdl3-controller-mapper/test/testcontroller
```

Use **Setup Mapping** and **Copy**, then paste the line into the mappings file
described in the [controls guide](../../README.md#controls).

## 4. Launch with a persistent save

```sh
./tools/run-color-splash-macos.sh "$GAME_RPX" \
  --save-root "$HOME/Library/Application Support/nWiiURecomp/saves/color-splash"
```

Use the same save root for future runs. Use a copy of that directory for
test builds, or point the launcher at a new empty directory to start a fresh
playthrough. The helper sets the Color Splash fast profile and cache paths.
A loading card can appear while the runner prepares the 1,337 bundled
pipeline entries from your game data. Repainting progress follows the save
directory. Describe any launch failure using the terminal output. Omit
personal paths and keep game files and saves local.

Normal launches clear inherited draw tracing, shader diagnostics, and the
frame dump interval to avoid stalls during play. For an intentional
diagnostic run, pass `--debug-env` before `"$GAME_RPX"` and set the runtime
diagnostic variables you need.

The helper can optionally use a Wii U shared font from an existing Cemu
installation, or from a path set in `NWIIU_SHARED_FONT`. The native
runner does not require Cemu. See the [controller and GamePad setup](../../README.md#controls)
and [runtime settings](../env.md) for additional options.

### Optional: use a WUA archive

If your decrypted dump is already in a `.wua` file, use the tool from step 2 to
extract its RPX for generation. The tool prints the path of the cached file.

```sh
export GAME_WUA="/absolute/path/to/your/game.wua"
GAME_RPX="$(./build/nWiiURuntime/nwiiu_wua extract-rpx "$GAME_WUA")"
```

Use that `GAME_RPX` for the generation and build commands in step 3. Launch
with the archive path so the runner reads the game content directly from it.

```sh
./tools/run-color-splash-macos.sh "$GAME_WUA" \
  --save-root "$HOME/Library/Application Support/nWiiURecomp/saves/color-splash"
```

For an archive with multiple base titles or executables, use `NWIIU_WUA_TITLE`
to select a title directory such as `000500001f600b00_v0`, and
`NWIIU_WUA_RPX` to select the executable filename. Set the same values for
extraction and launch. The runner reads matching update files before base
files. `NWIIU_WUA_CACHE` optionally sets the cache directory for the RPX.

WUA launches skip the folder-based first-launch shader scan. The same
first-visit pipeline list and signatures ship with either input. Prewarming
depends on the available shader data, so a cold archive launch can still
compile pipelines during play. Archive support has been tested with synthetic
data. A retail WUA playthrough remains unverified. If you have a decrypted folder and want the
first-launch scan, launch it with the same shader cache path.

To create an archive from decrypted title folders with metadata, use
`tools/wiiu_pack_wua.sh` with a `zarchive` executable and the built
`nwiiu_wua` tool. The packer checks the archive and each file's SHA-256.

```sh
./tools/wiiu_pack_wua.sh --zarchive /path/to/zarchive \
  --wua-tool ./build/nWiiURuntime/nwiiu_wua "$GAME_WUA" /path/to/title-folder
```

Wind Waker HD (EU v0, experimental)
-----------------------------------

The same tool build can also generate The Legend of
Zelda: The Wind Waker HD (WUP-P-BCZP, EU v0 dump). Use its main RPX
(`cking.rpx` in the dump's `code` directory), the `configs/wwhd-eu-v0.toml`
profile and the `wwhd` target prefix (also the CMake default):

    export GAME_RPX="/absolute/path/to/cking.rpx"
    ./build/nWiiURecomp/nwiiu-recompile \
      --config configs/wwhd-eu-v0.toml \
      "$GAME_RPX" export/wwhd

    cmake -S . -B build/wwhd \
      -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)" \
      -DCMAKE_PREFIX_PATH="$(brew --prefix)" \
      -DNWIIU_GENERATED_PROGRAM="$PWD/export/wwhd" \
      -DNWIIU_GENERATED_PREFIX="wwhd"
    cmake --build build/wwhd --target wwhd-native -j4

The executable is `build/wwhd/wwhd-native`. Run it like the Color Splash runner
(RPX, `--max-instructions`, `--save-root`) with `NWIIU_PROFILE=wwhd` (or
`wwhd-fast`) and the runtime title config:

    NWIIU_TITLE_CONFIG="$PWD/configs/wwhd-eu-v0.toml" NWIIU_PROFILE=wwhd \
      ./build/wwhd/wwhd-native "$GAME_RPX" \
      --max-instructions 4000000000 --save-root "$HOME/nwiiu-saves/wwhd"

Generation writes about 3750 shards (~700 MB) and the build needs several GB of disk; keep Color Splash and WWHD
in separate `export/` and `build/` subdirectories as above.

Preview runner without the shard build (`--interpreter-only`)
--------------------------------------------------------------

For a first look at a title (menus, the first scenes) before the multi-GB
native build exists, generate the project without recompiled blocks. The
runner keeps the renderer and the profile; every guest instruction runs in the
interpreter, so 3D scenes are slow (WWHD: menus at 30 fps, Outset cutscenes at
6-9 fps on an M5), but the build takes about 20 s and 40 MB:

    ./build/nWiiURecomp/nwiiu-recompile --interpreter-only \
      --config configs/wwhd-eu-v0.toml "$GAME_RPX" export/wwhd-preview
    cmake -S . -B build/wwhd-preview -DCMAKE_BUILD_TYPE=Release \
      -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)" \
      -DCMAKE_PREFIX_PATH="$(brew --prefix)" \
      -DNWIIU_GENERATED_PROGRAM="$PWD/export/wwhd-preview" \
      -DNWIIU_GENERATED_PREFIX="wwhd"
    cmake --build build/wwhd-preview --target wwhd-native -j8

Run it like the native runner, with `--window` and the same `NWIIU_PROFILE`
and `NWIIU_TITLE_CONFIG`.
A preview that renders below the game's frame rate can starve lower-priority
guest threads (Twilight Princess HD stalls after its Controller Selection);
add `NWIIU_STARVE_GUARD_MS=20` to such preview runs.

Optional: PGO + ThinLTO build of the runner
-------------------------------------------

The default build is unchanged. Two opt-in CMake options build the runner (and
the runtime it links) with profile-guided optimisation and ThinLTO. On the Color
Splash gate routes it lowered main-thread frame cost by about 10 percent
(a measurement on one M-series machine; it is informational, not a release gate).

    -DNWIIU_PGO=gen -DNWIIU_PGO_PROFILE=<dir>        instrumented build; each run writes <dir>/nwiiu-<pid>.profraw
    -DNWIIU_PGO=use -DNWIIU_PGO_PROFILE=<file>       optimise with a merged .profdata
    -DNWIIU_LTO=thin                                  ThinLTO, with or without PGO

`tools/pgo-regen.sh <game dir or main.rpx>` runs the whole recipe against the
generated program (`export/color-splash`): instrumented build, training on two
routes (a pad-script gameplay route on a warm shader cache, and a cold-cache
resume in a second room), `llvm-profdata merge`, then the PGO + ThinLTO build.
Set `PGO_ROUTE_PAD` and `PGO_ROUTE_SAVE_ROOT` (or your own
`PGO_ROUTE1_CMD` / `PGO_ROUTE2_CMD`); the header of the script lists every
variable. The result is `build/pgo-regen/use/paper-mario-color-splash-native`.

Profile data is specific to the machine, toolchain and source revision. It is
regenerated with the script and never committed: the script refuses a work
directory that is not git-ignored. A profile older than the source only loses
the optimisation for the functions that changed.

## Troubleshooting

- **CMake cannot find shaderc.** Check that `pkg-config --modversion shaderc`
  prints a version.
- **CMake cannot find SDL3 or SPIRV-Cross.** Re-run the corresponding Homebrew
  install, and pass Homebrew's prefix to each CMake configure command.
- **SDL cannot create a GPU device.** Use the Metal backend from an active
  macOS desktop session. Install MoltenVK if selecting the Vulkan backend.
- **Game or save files are inaccessible from a packaged app.** In macOS,
  grant the application access to the folder containing your own dump.
  You can also run the launcher from Terminal.
- **New room has a hitch.** Startup prewarms observed pipelines from the
  shipped list. A new variant or game asset load can still cause a hitch.

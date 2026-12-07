# macOS build guide

This guide builds the command-line tools and, optionally, generates and builds
the experimental Paper Mario: Color Splash native runner. The project is still
under development: a successful compile does not mean the game currently boots
or renders correctly.

1. Requirements
---------------

- A Mac with Xcode Command Line Tools and Homebrew.
- GitHub access to Kavsta/Paper-Mario-Color-Splash-Recomp if the repository is
  private.
- A legally obtained Wii U game dump for the optional game build. Game files,
  keys, shader caches, and generated game output are not part of this repository
  and must not be committed or shared through it.
- A Metal-capable Mac for the graphical runner. The Color Splash profile uses
  SDL3's direct Metal backend; Vulkan through MoltenVK remains an optional
  backend selection.

Install the development tools and libraries:

    xcode-select --install
    brew install cmake pkgconf openssl@3 zlib shaderc sdl3
    brew install molten-vk   # only if you plan to use the Vulkan backend

If Command Line Tools are already installed, macOS may report that they are up
to date. Homebrew's `molten-vk` provides Vulkan through Metal. If SDL cannot
create a GPU device at runtime, check which backend the profile selects and
install the matching macOS graphics runtime.

2. Get the source
-----------------

Clone the user's publication repository from its main branch. If it is
private, the collaborator needs access to Kavsta/Paper-Mario-Color-Splash-Recomp.
The friend repository supplied the base history for this line; it is not the
clone or push destination. See [WORKING-LINE.md](../../WORKING-LINE.md) for
details.

    git clone https://github.com/Kavsta/Paper-Mario-Color-Splash-Recomp.git
    cd Paper-Mario-Color-Splash-Recomp

Do not clone the upstream nWiiURecomp repository for this game-specific work;
it does not contain this project's current Color Splash changes.

3. Build the project tools
--------------------------

These commands build the analyzer, runtime, recompiler, and test executables.
They do not need game files or the graphical Vulkan runtime:

    export PKG_CONFIG_PATH="$(brew --prefix shaderc)/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
    cmake -S . -B build \
      -DCMAKE_BUILD_TYPE=Release \
      -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)" \
      -DCMAKE_PREFIX_PATH="$(brew --prefix)"
    cmake --build build -j4

Run the current CTest suite. Test count and run time change as the project
evolves:

    ctest --test-dir build --output-on-failure

`memory_fast_test` contains a wall-clock microbenchmark; it only fails the
build when `NWIIU_BENCH_GATE=1` is set (use that on an otherwise idle machine).

If CMake cannot find shaderc, check that this prints a version and that
`PKG_CONFIG_PATH` includes Homebrew's shaderc pkg-config directory:

    pkg-config --modversion shaderc

4. Generate and build the Color Splash runner (experimental)
------------------------------------------------------------

Put the game dump somewhere outside the repository. Find the main game RPX in
its `code` directory; do not select an RPL library. Set `GAME_RPX` to its full
path. For example:

    find /path/to/your/game/code -maxdepth 1 -name '*.rpx' -print
    export GAME_RPX="/absolute/path/to/the/main/game.rpx"

Generate the native project using the checked-in game profile:

    ./build/nWiiURecomp/nwiiu-recompile \
      --config configs/color-splash.toml \
      "$GAME_RPX" export/color-splash

The profile's `[generator]` table turns on `--chain-blocks --batch-accounting`
(the summary prints `Options: chain-blocks=on batch-accounting=on`), which the
`color-splash-fast` runtime profile uses. Exports generated before 2026-12-05
must be regenerated to get them; `--no-chain-blocks --no-batch-accounting`
generates the plain output for comparisons. See
[the evaluation guide](../handoffs/2026-12-05-evaluate-fast-profile.md).

Configure and compile its native executable:

    cmake -S . -B build/color-splash \
      -DCMAKE_BUILD_TYPE=Release \
      -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)" \
      -DCMAKE_PREFIX_PATH="$(brew --prefix)" \
      -DNWIIU_GENERATED_PROGRAM="$PWD/export/color-splash" \
      -DNWIIU_GENERATED_PREFIX="paper-mario-color-splash"
    cmake --build build/color-splash \
      --target paper-mario-color-splash-native -j4

The generated executable is normally at:

    build/color-splash/paper-mario-color-splash-native

Run it from Terminal so startup errors are visible. The runner needs the game
RPX and an instruction budget (it exits with "--max-instructions is required"
otherwise), plus a save directory outside the repository:

    NWIIU_PROFILE=color-splash ./build/color-splash/paper-mario-color-splash-native \
      "$GAME_RPX" --max-instructions 4000000000 --save-root "$HOME/nwiiu-saves/color-splash"

For the standard Color Splash profile, cache, and movie settings, the
repository also provides a launch helper:

    ./tools/run-color-splash-macos.sh "/absolute/path/to/the/game"

Pass the game directory or the full path to code/main.rpx. Runner options can
follow the game path. Run it from Terminal to keep startup and guest-stop
messages visible.

The target needs substantial disk space and compile time because it generates
and compiles many C++ source shards. Use fewer parallel jobs (`-j2`) if the Mac
runs low on memory. Generated code and builds live under ignored `export/` and
`build*/` paths; do not add them to Git.

Wind Waker HD (EU v0, experimental)
-----------------------------------

The same clone and the same section 3 tool build also generate The Legend of
Zelda: The Wind Waker HD (WUP-P-BCZP, EU v0 dump). Use its main RPX
(`cking.rpx` in the dump's `code` directory), the `configs/wwhd-eu-v0.toml`
profile and the `wwhd` target prefix (also the CMake default):

    export GAME_RPX="/absolute/path/to/cking.rpx"
    ./build/nWiiURecomp/nwiiu-recompile \
      --config configs/wwhd-eu-v0.toml \
      "$GAME_RPX" export/wwhd

    cmake -S . -B build/wwhd \
      -DCMAKE_BUILD_TYPE=Release \
      -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)" \
      -DCMAKE_PREFIX_PATH="$(brew --prefix)" \
      -DNWIIU_GENERATED_PROGRAM="$PWD/export/wwhd" \
      -DNWIIU_GENERATED_PREFIX="wwhd"
    cmake --build build/wwhd --target wwhd-native -j4

The executable is `build/wwhd/wwhd-native`. Run it like the Color Splash runner
(RPX, `--max-instructions`, `--save-root`) with `NWIIU_PROFILE=wwhd` (or
`wwhd-fast`) exported, see [README.md](../../README.md):

    NWIIU_PROFILE=wwhd ./build/wwhd/wwhd-native "$GAME_RPX" \
      --max-instructions 4000000000 --save-root "$HOME/nwiiu-saves/wwhd"

Generation writes about 3750 shards (~700 MB) and the build needs several GB of disk; keep Color Splash and WWHD
in separate `export/` and `build/` subdirectories as above.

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

5. Troubleshooting
------------------

- `Could NOT find PkgConfig` or `shaderc`: install `pkgconf` and export the
  `PKG_CONFIG_PATH` shown above before configuring.
- `Could NOT find OpenSSL`: pass `-DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)"`
  to every CMake configure command.
- `Could NOT find SDL3`: confirm `brew install sdl3` completed, then configure
  with `-DCMAKE_PREFIX_PATH="$(brew --prefix)"`.
- SDL reports no GPU device: confirm the Mac supports Metal and check the
  selected SDL3 backend. Color Splash profiles select Metal; Vulkan requires
  MoltenVK or the Vulkan SDK. This is a runtime device issue, not a CMake error.
- A guest fault, missing HLE import, black screen, or corrupted image after
  launch is a runtime limitation in the current project, not a collaborator
  setup step. Keep the Terminal output and share the error text with the team.
- Never commit a game dump, title keys, private shader/cache files, logs, or
  generated game shards. Share only source changes and diagnostics that do not
  contain game data or personal information.

Current repository dependencies and supported commands are also described in
[README.md](../../README.md) and [AGENTS.md](../../AGENTS.md). This guide is
specific to macOS and the Color Splash profile.

References
----------

Homebrew formulae: https://formulae.brew.sh/formula/cmake
https://formulae.brew.sh/formula/pkgconf
https://formulae.brew.sh/formula/openssl@3
https://formulae.brew.sh/formula/zlib
https://formulae.brew.sh/formula/shaderc
https://formulae.brew.sh/formula/sdl3
https://formulae.brew.sh/formula/molten-vk
Vulkan macOS and MoltenVK setup: https://docs.vulkan.org/tutorial/latest/02_Development_environment.html

# Color Splash working line

Updated 2026-11-26. Current state of the Color Splash Metal/MetalFX work and the open
Wind Waker HD regression: [`docs/STATUS-2026-11-28.md`](docs/STATUS-2026-11-28.md).

## Repositories

- The user's repository, `Kavsta/Paper-Mario-Color-Splash-Recomp`, is the
  publication target and canonical home for this project.
- The friend repository, `computerguy526/Paper-Mario-Color-Splash-Recomp`, is
  the source of the integrated `wiiu/main` line brought into this checkout.
  Its baseline here is commit `f202a32`.
- The current local branch is `codex/friend-eu-rebuild`. Its changes are being
  carried forward for publication to the user's repository `main`; the friend
  repository is not the push destination.

Do not check or synchronize either remote during ordinary work. The user will
request any future repository synchronization or publication explicitly. Never
force-push or discard local work to resolve a remote conflict.

## Project contents

The integrated line includes the Color Splash and Wind Waker HD profiles,
shared Wii U analysis/recompilation/runtime code, the native runner, and the
optional Cemu port. See [`CHANGELOG.md`](CHANGELOG.md) for the imported work,
[`RENDERING-HANDOFF.md`](RENDERING-HANDOFF.md) for the current Color Splash
run, and [`TODO.md`](TODO.md) for the next steps.

## Build

Install the Homebrew dependencies listed in the README, then configure and
build the host tools:

```sh
export PKG_CONFIG_PATH="$(brew --prefix shaderc)/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)" -DCMAKE_PREFIX_PATH="$(brew --prefix)"
cmake --build build -j4
ctest --test-dir build --output-on-failure
```

For game-specific macOS builds and launch instructions, see
[`MACOS_BUILD.txt`](MACOS_BUILD.txt). Game files and keys are never stored in
the repository.

## Recommended rendering profiles

- Color Splash: `configs/color-splash.toml`; the recommended profile and
  optional speed gates are documented there.
- Wind Waker HD: `configs/wwhd-eu-v0.toml`; this profile documents the required
  position-invariant setting and optional rendering gates.

# wiiu/main: the integrated working line

`wiiu/main` (on the `computerguy526/Paper-Mario-Color-Splash-Recomp` fork) is the
integrated, working version of this project: Paper Mario: Color Splash and
The Wind Waker HD profiles in one code line. It is upstream `main` plus the
fork's hardening, memory-path, Wind Waker HD bring-up and frame-dump work, with
the history kept (merges, no rebase). The fork's `main` still mirrors upstream.

## How this fork relates to upstream

- Upstream is `Kavsta/Paper-Mario-Color-Splash-Recomp`. This fork
  (`computerguy526/Paper-Mario-Color-Splash-Recomp`) is private; its `main`
  only mirrors upstream `main` and is never developed on.
- `wiiu/main` (the fork's default branch) is the working line: upstream `main` plus
  the hardening, guest-memory, Wind Waker HD, frame-dump, profile, loading card,
  2x/MetalFX and pacing work. History is kept with merges, no rebase.
- Upstream pull requests are optional. When wanted, cut a branch from `wiiu/main`
  with only the commits for that change and open the PR against upstream `main`
  (from the fork).
- Upstream authors' commits keep their original authorship.
- See [`CHANGELOG.md`](CHANGELOG.md) for what the line contains and
  [`docs/env.md`](docs/env.md) for the gates.

Contents merged: `pm/hardening` (tests, env parsing, fixes), `pm/gmem`
(guest-memory fast paths), `wwhd/bringup` (WWHD profile and renderer gates),
`pm/flickfix` (frame-dump window/crop and the POS_INVARIANT note), upstream `main`,
then the loading card / `NWIIU_PROFILE` / 2x / MetalFX work and 30 fps pacing.

## Quick start

See the README. Short form:

```sh
NWIIU_PROFILE=color-splash-fast NWIIU_LOAD_OVERLAY=1 <your launch command>   # Color Splash
NWIIU_PROFILE=wwhd-fast <your launch command>                                # Wind Waker HD
```

## Build

Same as the README: install the Homebrew dependencies, then

```sh
export PKG_CONFIG_PATH="$(brew --prefix shaderc)/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)" -DCMAKE_PREFIX_PATH="$(brew --prefix)"
cmake --build build -j4
ctest --test-dir build --output-on-failure
```

Game builds: see `MACOS_BUILD.txt`. Game files and keys never go in the repo.

## Recommended gate sets

Rendering and speed gates are environment variables, all default off. The
recommended set per game is listed in the comment block of its profile:

- Color Splash: `configs/color-splash.toml` (correctness set, speed set,
  `NWIIU_POS_INVARIANT=2` is needed to avoid z-fighting on paper characters).
- Wind Waker HD: `configs/wwhd-eu-v0.toml` (`NWIIU_POS_INVARIANT=1` is
  required; plus the rendering and speed sets listed there).

## Branching rule

New work branches from `wiiu/main`. Upstream PRs are cut from it when wanted
(branch from `wiiu/main`, keep just the commits for that change, open the PR to
upstream `main`). Do not develop on `main`; it only mirrors upstream.

#!/usr/bin/env bash
# tools/pgo-regen.sh: regenerate the opt-in PGO + ThinLTO build of the Color Splash runner.
#
#   1. build an instrumented runner            (-DNWIIU_PGO=gen)
#   2. train it on two routes                  (see below)
#   3. merge the raw profiles                  (llvm-profdata of the same Xcode toolchain)
#   4. build the optimised runner              (-DNWIIU_PGO=use -DNWIIU_LTO=thin)
#
# The profile data is machine- and toolchain-specific and is NEVER committed: the work
# directory must be git-ignored (default build/pgo-regen, covered by the build*/ rule) and
# the script refuses to run otherwise. Regenerate after any source change that you want
# reflected in the profile; a stale profile only costs the optimisation for the changed
# functions (out-of-date profile warnings are silenced), it never changes behaviour.
#
# Usage:  tools/pgo-regen.sh <game dir | path to main.rpx>
#
# Environment:
#   NWIIU_GENERATED_PROGRAM  generated program dir (default <repo>/export/color-splash)
#   PGO_WORK                 work dir (default <repo>/build/pgo-regen); result is
#                            $PGO_WORK/use/paper-mario-color-splash-native
#   PGO_JOBS                 parallel build jobs (default 4)
#   PGO_EXIT_SWAP            swap count at which a training run ends (default 4000)
#   PGO_CACHE_DIR            shader cache for route 1 (a warm cache; default: a fresh dir under the work dir)
#   PGO_ROUTE_PAD            route 1: pad script that drives the game (NWIIU_PAD_SCRIPT, used alone)
#   PGO_ROUTE_SAVE_ROOT      route 2: a save root (slot-1/data00.bin ...) that resumes in another
#                            room (see tools/pm_save_warp.py); it is copied, never modified
#   PGO_ROUTE1_CMD / PGO_ROUTE2_CMD
#                            override a route with your own command; it runs with
#                            NWIIU_NATIVE_BINARY=<instrumented runner> and NWIIU_EXIT_SWAP set
#   PGO_SKIP_GEN=1           reuse the profiles already in $PGO_WORK/raw (skip steps 1-2)
#
# The two default routes are the shader-gate routes: a gameplay route driven by a pad
# script on a warm shader cache, and a cold-cache resume in a second room (route 2 runs with
# NWIIU_SHADER_LIVE_ALL=1 so shader translation is part of the profile).
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
game=${1:?usage: tools/pgo-regen.sh /absolute/path/to/game-or-main.rpx}
program=${NWIIU_GENERATED_PROGRAM:-$root/export/color-splash}
work=${PGO_WORK:-$root/build/pgo-regen}
jobs=${PGO_JOBS:-4}
exit_swap=${PGO_EXIT_SWAP:-4000}

[[ -d "$program" ]] || { echo "pgo-regen: generated program not found: $program (see docs/building/macos.md section 4)" >&2; exit 2; }
mkdir -p "$work"
if ! git -C "$root" check-ignore -q "$work/."; then
  echo "pgo-regen: $work is not git-ignored; profile data must never be committed" >&2
  exit 2
fi

llvm_profdata=${LLVM_PROFDATA:-$(xcrun --find llvm-profdata 2>/dev/null || command -v llvm-profdata || true)}
[[ -x "$llvm_profdata" ]] || { echo "pgo-regen: llvm-profdata not found (install Xcode or set LLVM_PROFDATA)" >&2; exit 2; }

cmake_common=(-DCMAKE_BUILD_TYPE=Release
  -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)" -DCMAKE_PREFIX_PATH="$(brew --prefix)"
  -DNWIIU_GENERATED_PROGRAM="$program" -DNWIIU_GENERATED_PREFIX=paper-mario-color-splash)
raw=$work/raw
merged=$work/merged.profdata

if [[ -z "${PGO_SKIP_GEN:-}" ]]; then
  echo "== 1/4 instrumented build"
  rm -rf "$raw"; mkdir -p "$raw"
  cmake -S "$root" -B "$work/gen" "${cmake_common[@]}" -DNWIIU_PGO=gen -DNWIIU_PGO_PROFILE="$raw" >/dev/null
  cmake --build "$work/gen" --target paper-mario-color-splash-native -j"$jobs"
  gen_exe=$work/gen/paper-mario-color-splash-native
  [[ -x "$gen_exe" ]] || { echo "pgo-regen: instrumented runner missing" >&2; exit 1; }

  echo "== 2/4 training (instrumented runner is slow; timings here mean nothing)"
  export NWIIU_NATIVE_BINARY=$gen_exe NWIIU_EXIT_SWAP=$exit_swap
  export NWIIU_PROFILE=${NWIIU_PROFILE:-color-splash-fast}
  if [[ -n "${PGO_ROUTE1_CMD:-}" ]]; then
    bash -c "$PGO_ROUTE1_CMD"
  else
    cache=${PGO_CACHE_DIR:-$work/cache-route1}; mkdir -p "$cache"
    env NWIIU_SHADER_CACHE_DIR="$cache" ${PGO_ROUTE_PAD:+NWIIU_PAD_SCRIPT="$PGO_ROUTE_PAD" NWIIU_PAD_SCRIPT_ONLY=1} \
      "$root/tools/run-color-splash-macos.sh" "$game" --save-root "${PGO_ROUTE1_SAVE_ROOT:-$work/save-route1}"
  fi
  if [[ -n "${PGO_ROUTE2_CMD:-}" ]]; then
    bash -c "$PGO_ROUTE2_CMD"
  elif [[ -n "${PGO_ROUTE_SAVE_ROOT:-}" ]]; then
    rm -rf "$work/save-route2" "$work/cache-route2"; mkdir -p "$work/cache-route2"
    cp -R "$PGO_ROUTE_SAVE_ROOT" "$work/save-route2"; chmod -R u+w "$work/save-route2"
    env NWIIU_SHADER_CACHE_DIR="$work/cache-route2" NWIIU_SHADER_LIVE_ALL=1 NWIIU_EXIT_SWAP=${PGO_EXIT_SWAP_ROUTE2:-3300} \
      ${PGO_ROUTE_PAD:+NWIIU_PAD_SCRIPT="$PGO_ROUTE_PAD" NWIIU_PAD_SCRIPT_ONLY=1} \
      "$root/tools/run-color-splash-macos.sh" "$game" --save-root "$work/save-route2"
  else
    echo "pgo-regen: route 2 skipped (set PGO_ROUTE_SAVE_ROOT or PGO_ROUTE2_CMD); the profile covers one route only" >&2
  fi
fi

echo "== 3/4 merge"
shopt -s nullglob
profraw=("$raw"/*.profraw)
((${#profraw[@]} >= 1)) || { echo "pgo-regen: no .profraw in $raw (a training run did not reach its exit swap)" >&2; exit 1; }
"$llvm_profdata" merge -o "$merged" "${profraw[@]}"
echo "merged ${#profraw[@]} raw profile(s) -> $merged"

echo "== 4/4 optimised build (PGO use + ThinLTO)"
cmake -S "$root" -B "$work/use" "${cmake_common[@]}" -DNWIIU_PGO=use -DNWIIU_PGO_PROFILE="$merged" -DNWIIU_LTO=thin >/dev/null
cmake --build "$work/use" --target paper-mario-color-splash-native -j"$jobs"
echo "done: $work/use/paper-mario-color-splash-native"
echo "run it with NWIIU_NATIVE_BINARY=<that path> tools/run-color-splash-macos.sh <game>"

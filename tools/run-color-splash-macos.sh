#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
game=${1:?usage: tools/run-color-splash-macos.sh /absolute/path/to/game [runner-options...]}
shift
binary=${NWIIU_NATIVE_BINARY:-$root/build/color-splash/paper-mario-color-splash-native}
if [[ -d "$game" ]]; then game="$game/code/main.rpx"; fi
[[ -f "$game" && -x "$binary" ]] || { echo "Missing game RPX or built native runner" >&2; exit 2; }
export NWIIU_PROFILE=${NWIIU_PROFILE:-color-splash-fast}
# Vblank waits on a single guest host thread delay startup work on other Cafe
# cores. Three host threads let that work proceed while the render core waits.
export NWIIU_HOST_THREADS=${NWIIU_HOST_THREADS:-3}
export NWIIU_GPU_BACKEND=${NWIIU_GPU_BACKEND:-metal}
export NWIIU_ASYNC_RENDER=${NWIIU_ASYNC_RENDER:-1}
export NWIIU_NATIVE_MOVIE=${NWIIU_NATIVE_MOVIE:-2}
export NWIIU_NATIVE_MOVIE_MATRIX=${NWIIU_NATIVE_MOVIE_MATRIX:-bt601_full}
export NWIIU_NATIVE_MOVIE_GAMMA=${NWIIU_NATIVE_MOVIE_GAMMA:-2.2}
export NWIIU_SHADER_CACHE=${NWIIU_SHADER_CACHE:-1}
export NWIIU_SHADER_CACHE_DIR=${NWIIU_SHADER_CACHE_DIR:-$HOME/Library/Caches/nWiiURecomp/color-splash/shaders}
export NWIIU_SHADER_PREWARM=${NWIIU_SHADER_PREWARM:-1}
export NWIIU_SHADER_PREWARM_HOLD=${NWIIU_SHADER_PREWARM_HOLD:-1}
args=()
font=${NWIIU_SHARED_FONT:-/Applications/Cemu.app/Contents/SharedSupport/resources/sharedFonts/CafeStd.ttf}
if [[ -f "$font" ]]; then args+=(--shared-font "$font"); fi
exec "$binary" "$game" --max-instructions 20000000000 --window "${args[@]}" "$@"

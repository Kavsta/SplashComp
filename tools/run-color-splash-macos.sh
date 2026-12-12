#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
if [[ ${1:-} == --debug-env ]]; then
    shift
else
    # Login sessions can keep draw tracing and synchronous shader dumps enabled.
    unset NWIIU_GPU_DRAW_TRACE NWIIU_SHADER_TRACE NWIIU_SHADER_DUMP NWIIU_FRAME_DUMP_INTERVAL
fi
game=${1:?usage: tools/run-color-splash-macos.sh [--debug-env] <game-directory|main.rpx|game.wua> [runner-options...]}
shift
binary=${NWIIU_NATIVE_BINARY:-$root/build/color-splash/paper-mario-color-splash-native}
if [[ -d "$game" ]]; then game="$game/code/main.rpx"; fi
[[ -f "$game" ]] || { echo "Missing game RPX or WUA: $game" >&2; exit 2; }
[[ -x "$binary" ]] || { echo "Missing built native runner: $binary" >&2; exit 2; }
export NWIIU_PROFILE=${NWIIU_PROFILE:-color-splash-fast}
# Host threads and the async renderer are left to the profile. The single-
# host-thread boot stall they once worked around is fixed by the profile's
# NWIIU_PACE_VSYNC_SLEEP. Forcing NWIIU_HOST_THREADS=3 + NWIIU_ASYNC_RENDER=1
# here cost cutscene frames: same fresh-save intro route, 8.2 % of flips over
# 38 ms (dips to 14-24 fps) vs 0.7 % with the profile alone. Export either
# variable to opt back in.
export NWIIU_GPU_BACKEND=${NWIIU_GPU_BACKEND:-metal}
if [[ "${NWIIU_SWAP_PACE:-1}" != 0 ]]; then
    export NWIIU_FPS_CAP="${NWIIU_FPS_CAP:-30}"
fi
# Matched fountain/waterfront checks use the repaired real-time audio supply,
# retained shader optimizer, and checked direct texture signatures.
export NWIIU_AUDIO_WALL_CLOCK=${NWIIU_AUDIO_WALL_CLOCK:-1}
export NWIIU_SHADER_OPTIMIZE=${NWIIU_SHADER_OPTIMIZE:-1}
export NWIIU_TEX_SIG_FAST=${NWIIU_TEX_SIG_FAST:-1}
export NWIIU_NATIVE_MOVIE=${NWIIU_NATIVE_MOVIE:-2}
export NWIIU_NATIVE_MOVIE_MATRIX=${NWIIU_NATIVE_MOVIE_MATRIX:-bt601_full}
export NWIIU_NATIVE_MOVIE_GAMMA=${NWIIU_NATIVE_MOVIE_GAMMA:-2.2}
export NWIIU_SHADER_CACHE=${NWIIU_SHADER_CACHE:-1}
export NWIIU_SHADER_CACHE_DIR=${NWIIU_SHADER_CACHE_DIR:-$HOME/Library/Caches/nWiiURecomp/color-splash/shaders}
export NWIIU_SHADER_PREWARM=${NWIIU_SHADER_PREWARM:-1}
export NWIIU_SHADER_PREWARM_HOLD=${NWIIU_SHADER_PREWARM_HOLD:-1}
# csshaderlist: the title profile file (its [shader_list] / [shader_scan]
# sections drive the shipped list and the first-launch scan).
export NWIIU_TITLE_CONFIG=${NWIIU_TITLE_CONFIG:-$root/configs/color-splash.toml}
# Optional controller settings for Finder launches and the command-line runner.
controller_dir="$HOME/Library/Application Support/nWiiURecomp"
if [[ -z ${NWIIU_CONTROLLER_MAPPINGS+x} && -f "$controller_dir/controllers.txt" ]]; then
    export NWIIU_CONTROLLER_MAPPINGS="$controller_dir/controllers.txt"
fi
if [[ -z ${NWIIU_DSU_SERVER+x} && -f "$controller_dir/dsu-server.txt" ]]; then
    IFS= read -r NWIIU_DSU_SERVER < "$controller_dir/dsu-server.txt" || true
    export NWIIU_DSU_SERVER
fi
args=()
font=${NWIIU_SHARED_FONT:-/Applications/Cemu.app/Contents/SharedSupport/resources/sharedFonts/CafeStd.ttf}
if [[ -f "$font" ]]; then args+=(--shared-font "$font"); fi
# The runner stops at --max-instructions. On one host thread 1e11 ran out after
# ~200 s (b2), so 2e10 would end a session in under a minute; run until closed.
exec "$binary" "$game" --max-instructions "${NWIIU_MAX_INSTRUCTIONS:-1000000000000000}" --window ${args[@]+"${args[@]}"} "$@"

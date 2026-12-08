#!/usr/bin/env bash
# tools/smoke_all.sh: smoke test of ONE build for every title present on this machine, against local goldens.
# The shared base must not regress any title; run this on the base and on each game branch before it moves on.
#
#   bash tools/smoke_all.sh --local <machine.env> [--build <cmake build dir>] [--titles a,b] [--label L]
#                           [--golden g1|g2] [--env K=V]... [--no-warmup] [--skip-ctest] [--dry-run]
#
# Steps: (1) with --build: ctest of that build (100 % or FAIL). (2) per title with configs/<title>/smoke.tsv in this
# checkout AND a runner + game dump on this machine (else SKIP): optional warm-up run (shader cache of this build),
# then the scored run: crash / EXIT-SWAP / ENV-PROFILE checks, the pm_shadergate live-compile gate (titles whose spec
# names one), mean fps and game speed (PACE-STATS guest_time_ratio), and the frame diff of the fixed dump swaps vs the
# goldens within golden-vs-golden noise (tools/smoke_check.py). --golden <label> records a golden run instead (make
# two, g1 and g2: their difference is the noise). --no-warmup skips the warm-up when SMOKE_CACHE_SEED_K is already
# this build's warm cache (e.g. the cache-run dir of an earlier smoke of the same binary). Exit 0 = every title PASS
# (or SKIP), 1 = a FAIL, 2 = setup error, 3 = a run did not happen (disk below the floor, save missing): that is
# no verdict on the build, never a regression result (a control smoke that exits 3 proves nothing; free the space and rerun).
#
# Game-derived data (dumps, saves, goldens, shader caches) stay on the machine; the repo holds only this script,
# tools/smoke_check.py and the per-title specs (the Color Splash spec on the base, the others on their game branches).
# Machine file (shell, NOT in the repo), per title key K = title in upper case with '-' -> '_' (COLOR_SPLASH, ...):
#   SMOKE_OUT=<dir>            run output root (<label>/<title>/...; a label is never reused)
#   SMOKE_GOLDEN=<dir>         golden root (<title>/g1, <title>/g2)
#   SMOKE_GAME_K=<dir>         game dump root (code/, content/)
#   SMOKE_EXE_K=<file>         the title's native runner of THIS build
#   SMOKE_SAVE_<SAVE>=<dir>    save root copied per run (the spec's save label, upper case); never run in place
#   SMOKE_CACHE_SEED_K=<dir>   optional shader cache cloned per run (else an empty one)
#   SMOKE_ARGS_K / SMOKE_ENV_K optional extra runner arguments / K=V words on this machine (e.g. --shared-font)
#   SMOKE_RUN_WRAP=<cmd>       optional prefix that takes the machine's game lock, runs "$@", releases it
#   SMOKE_FLOOR_GB=<n>         free-disk floor checked before every run (default 10)
#   SMOKE_TIMEOUT=<cmd>        gtimeout / timeout (default: gtimeout if present)
set -uo pipefail
HERE=$(cd "$(dirname "$0")/.." && pwd)
CHECK="python3 -I $HERE/tools/smoke_check.py"
LOCAL= BUILD= TITLES= LABEL=$(date +%m%d-%H%M%S) GOLDEN= SKIPCT=0 DRY=0 NOWARM=0
XENV=()
while [ $# -gt 0 ]; do
  case $1 in
    --local) LOCAL=$2; shift 2;;
    --build) BUILD=$2; shift 2;;
    --titles) TITLES=$2; shift 2;;
    --label) LABEL=$2; shift 2;;
    --golden) GOLDEN=$2; shift 2;;
    --env) XENV+=("$2"); shift 2;;
    --skip-ctest) SKIPCT=1; shift;;
    --no-warmup) NOWARM=1; shift;;
    --dry-run) DRY=1; shift;;
    -h|--help) sed -n '2,30p' "$0" | sed 's/^# \{0,1\}//'; exit 0;;
    *) echo "smoke_all: unknown argument $1" >&2; exit 2;;
  esac
done
[ -n "$LOCAL" ] && [ -r "$LOCAL" ] || { echo "smoke_all: --local <machine.env> is required" >&2; exit 2; }
# shellcheck disable=SC1090
. "$LOCAL"
: "${SMOKE_OUT:?machine file: SMOKE_OUT}" "${SMOKE_GOLDEN:?machine file: SMOKE_GOLDEN}"
case $GOLDEN in ''|g1|g2) ;; *) echo "smoke_all: --golden takes g1 or g2" >&2; exit 2;; esac
TO=${SMOKE_TIMEOUT:-$(command -v gtimeout || command -v timeout)}
[ -n "$TO" ] || { echo "smoke_all: no gtimeout/timeout" >&2; exit 2; }
RUN=$SMOKE_OUT/$LABEL
[ $DRY = 1 ] || { [ -e "$RUN" ] && { echo "smoke_all: $RUN exists (labels are never reused)" >&2; exit 2; }; mkdir -p "$RUN"; }
SUM=$RUN/SUMMARY.txt
say() { echo "$*"; [ $DRY = 1 ] || echo "$*" >> "$SUM"; }
key() { echo "$1" | tr 'a-z-' 'A-Z_'; }
val() { eval "printf '%s' \"\${$1:-}\""; }
freegb() { df -k "$1" | awk 'NR==2{printf "%d", $4/1048576}'; }
clone() { cp -cR "$1" "$2" 2>/dev/null || cp -R "$1" "$2"; }

say "SMOKE label=$LABEL tree=$HERE commit=$(git -C "$HERE" rev-parse --short HEAD 2>/dev/null || cat "$HERE/SRC-COMMIT" 2>/dev/null || echo -) mode=${GOLDEN:-check} warmup=$([ $NOWARM = 1 ] && echo off || echo spec) env=${XENV[*]:-} host=$(hostname -s)"
FAILS=0
NORUN=0
if [ -n "$BUILD" ] && [ $SKIPCT = 0 ]; then
  if [ $DRY = 1 ]; then say "CTEST (dry) ctest --test-dir $BUILD"
  else
    ctest --test-dir "$BUILD" -j"${SMOKE_CTEST_J:-6}" --output-on-failure > "$RUN/ctest.log" 2>&1; rc=$?
    line=$(grep -E 'tests passed|tests failed' "$RUN/ctest.log" | tail -1)
    if [ $rc -eq 0 ] && echo "$line" | grep -q '100% tests passed'; then say "CTEST PASS $line"; else say "CTEST FAIL rc=$rc $line"; FAILS=$((FAILS+1)); fi
  fi
fi

ALL=$(cd "$HERE/configs" && ls -d */ 2>/dev/null | tr -d / | while read -r t; do [ -f "$t/smoke.tsv" ] && echo "$t"; done)
[ -n "$TITLES" ] && ALL=$(echo "$TITLES" | tr ',' '\n')

# run <title-dir> <tag> <cache> <dumps 0|1>: one run of the title's runner; rc in $out/<tag>.rc
run_title() {
  local t=$1 tag=$2 cache=$3 dumps=$4 K save penv envs args
  penv=(); envs=(); args=()
  K=$(key "$t")
  local gb; gb=$(freegb "$SMOKE_OUT")
  if [ "$gb" -lt "${SMOKE_FLOOR_GB:-10}" ]; then say "  $tag: disk ${gb} GB < floor ${SMOKE_FLOOR_GB:-10}: no run"; echo 5 > "$out/$tag.rc"; return; fi
  save=$out/save-$tag
  if [ "$SMOKE_SPEC_SAVE" != - ] && [ -n "$SMOKE_SPEC_SAVE" ]; then
    local src; src=$(val "SMOKE_SAVE_$(key "$SMOKE_SPEC_SAVE")")
    [ -d "$src" ] || { say "  $tag: save '$SMOKE_SPEC_SAVE' not on this machine (SMOKE_SAVE_$(key "$SMOKE_SPEC_SAVE"))"; echo 6 > "$out/$tag.rc"; return; }
    clone "$src" "$save" && chmod -R u+w "$save"
  else mkdir -p "$save"; fi
  envs=(SDL_AUDIO_DRIVER=dummy NWIIU_AUDIO=dummy NWIIU_HAPTICS=0 NWIIU_RUMBLE_SCALE=0
        "NWIIU_PROFILE=$SMOKE_SPEC_PROFILE" "NWIIU_TITLE_CONFIG=$HERE/configs/$t.toml"
        NWIIU_SHADER_CACHE=1 "NWIIU_SHADER_CACHE_DIR=$cache" NWIIU_SWAP_PACE_STATS=1
        "NWIIU_EXIT_SWAP=$SMOKE_SPEC_EXIT_SWAP")
  if [ "$dumps" = 1 ]; then
    envs+=("NWIIU_FRAME_DUMP=$out/$tag" "NWIIU_FRAME_DUMP_INTERVAL=$SMOKE_SPEC_DUMP_STEP"
           "NWIIU_FRAME_DUMP_FROM=$SMOKE_SPEC_DUMP_FROM" "NWIIU_FRAME_DUMP_TO=$SMOKE_SPEC_DUMP_TO")
  fi
  if [ "$SMOKE_SPEC_PAD" != - ] && [ -n "$SMOKE_SPEC_PAD" ]; then
    envs+=("NWIIU_PAD_SCRIPT=$HERE/$SMOKE_SPEC_PAD" NWIIU_PAD_SCRIPT_ONLY=1)
  fi
  # shellcheck disable=SC2206
  penv=($SMOKE_SPEC_ENV $(val "SMOKE_ENV_$K"))
  # shellcheck disable=SC2206
  args=($SMOKE_SPEC_ARGS $(val "SMOKE_ARGS_$K"))
  local exe game; exe=$(val "SMOKE_EXE_$K"); game=$(val "SMOKE_GAME_$K")
  echo "RUN $tag $(date +%T) exe=$(shasum -a 256 "$exe" | cut -c1-16) $exe" > "$out/$tag.cmd"
  printf '%s\n' "${envs[@]}" ${penv[@]+"${penv[@]}"} ${XENV[@]+"${XENV[@]}"} >> "$out/$tag.cmd"
  local s=$SECONDS
  ${SMOKE_RUN_WRAP:-} env "${envs[@]}" ${penv[@]+"${penv[@]}"} ${XENV[@]+"${XENV[@]}"} \
    "$TO" "$SMOKE_SPEC_CAP" "$exe" "$game/$SMOKE_SPEC_RPX" --window --max-instructions "${SMOKE_MAXI:-400000000000}" \
    --save-root "$save" ${args[@]+"${args[@]}"} > "$out/$tag.log" 2>&1
  local rc=$?
  echo $rc > "$out/$tag.rc"
  say "  $tag: rc=$rc $((SECONDS-s)) s, last: $(grep -aE '^(EXIT-SWAP|FPS )' "$out/$tag.log" | tail -1 | cut -c1-90)"
}

for t in $ALL; do
  spec=$HERE/configs/$t/smoke.tsv
  [ -f "$spec" ] || { say "TITLE $t FAIL no $spec in this checkout"; FAILS=$((FAILS+1)); continue; }
  K=$(key "$t"); exe=$(val "SMOKE_EXE_$K"); game=$(val "SMOKE_GAME_$K")
  if [ -z "$exe" ] || [ ! -x "$exe" ] || [ -z "$game" ] || [ ! -d "$game" ]; then
    say "TITLE $t SKIP (no runner / game dump on this machine: SMOKE_EXE_$K, SMOKE_GAME_$K)"; continue; fi
  specsh=$($CHECK spec "$spec") || { say "TITLE $t FAIL bad spec"; FAILS=$((FAILS+1)); continue; }
  eval "$specsh"
  say "TITLE $t profile=$SMOKE_SPEC_PROFILE cap=$SMOKE_SPEC_CAP exit=$SMOKE_SPEC_EXIT_SWAP dumps=$SMOKE_SPEC_DUMPS exe=$(shasum -a 256 "$exe" | cut -c1-16)"
  if [ $DRY = 1 ]; then say "  (dry) warmup=$SMOKE_SPEC_WARMUP gate=$SMOKE_SPEC_GATE swaps=$SMOKE_SPEC_SWAPS"; continue; fi
  out=$RUN/$t; mkdir -p "$out"
  seed=$(val "SMOKE_CACHE_SEED_$K")
  cache=$out/cache-run
  if [ -n "$seed" ] && [ -d "$seed" ]; then clone "$seed" "$cache"; else mkdir -p "$cache"; fi
  if [ "${SMOKE_SPEC_WARMUP:-0}" = 1 ] && [ $NOWARM = 0 ]; then
    run_title "$t" warmup "$cache" 0
    if [ "$(cat "$out/warmup.rc")" = 5 ] || [ "$(cat "$out/warmup.rc")" = 6 ]; then
      say "TITLE $t NOT-RUN (warm-up did not run, rc=$(cat "$out/warmup.rc"): disk floor / missing save; no verdict on the build)"
      NORUN=$((NORUN+1)); continue
    fi
    $CHECK log "$out/warmup.log" --rc "$(cat "$out/warmup.rc")" --exit-swap "$SMOKE_SPEC_EXIT_SWAP" > "$out/warmup.check" 2>&1
    say "  warmup: $(grep -E '^CHECK (crash|exit)' "$out/warmup.check" | tr '\n' ' ' | cut -c1-200)"
  fi
  tag=run; [ -n "$GOLDEN" ] && tag=$GOLDEN
  run_title "$t" "$tag" "$cache" 1
  rc=$(cat "$out/$tag.rc")
  if [ "$rc" = 5 ] || [ "$rc" = 6 ]; then
    say "TITLE $t NOT-RUN (the run did not happen, rc=$rc: disk floor / missing save; no verdict on the build)"
    NORUN=$((NORUN+1)); continue
  fi
  G=$SMOKE_GOLDEN/$t
  speed=(); [ -n "${SMOKE_SPEC_SPEED_TOL:-}" ] && [ "$SMOKE_SPEC_SPEED_TOL" != - ] && speed=(--speed-tol "$SMOKE_SPEC_SPEED_TOL")
  grc=0
  if [ -n "${SMOKE_SPEC_GATE:-}" ] && [ "$SMOKE_SPEC_GATE" != - ]; then
    bash "$HERE/tools/pm_shadergate.sh" game "$SMOKE_SPEC_GATE" "$out/$tag.log" > "$out/check-gate.txt" 2>&1; grc=$?
  fi
  if [ -n "$GOLDEN" ]; then
    $CHECK log "$out/$tag.log" --rc "$rc" --exit-swap "$SMOKE_SPEC_EXIT_SWAP" --fps-from "${SMOKE_SPEC_FPS_FROM:-0}" \
      --fps-min 0.1 ${speed[@]+"${speed[@]}"} > "$out/$tag.check" 2>&1
    v=$(tail -1 "$out/$tag.check")
    [ $grc -eq 0 ] || v="gate FAIL"
    if [ "$v" = "VERDICT PASS" ] && [ ! -e "$G/$tag" ]; then
      mkdir -p "$G"; clone "$out/$tag" "$G/$tag" && cp "$out/$tag.log" "$G/$tag.log" && cp "$out/$tag.cmd" "$G/$tag.cmd"
      say "TITLE $t GOLDEN $tag recorded -> $G/$tag ($(ls "$G/$tag" | wc -l | tr -d ' ') frames) $(grep -E '^CHECK (fps|speed)' "$out/$tag.check" | cut -d' ' -f2- | tr '\n' ' ')"
    else
      say "TITLE $t FAIL golden $tag not recorded ($v; exists: $([ -e "$G/$tag" ] && echo yes || echo no)): $(grep 'FAIL' "$out/$tag.check" | tr '\n' ' ' | cut -c1-200)"
      FAILS=$((FAILS+1))
    fi
    continue
  fi
  glogs=(); gdirs=()
  for g in g1 g2; do [ -d "$G/$g" ] && { gdirs+=(--golden "$G/$g"); glogs+=(--golden-log "$G/$g.log"); }; done
  $CHECK log "$out/$tag.log" --rc "$rc" --exit-swap "$SMOKE_SPEC_EXIT_SWAP" --profile "$SMOKE_SPEC_PROFILE" \
    --fps-from "${SMOKE_SPEC_FPS_FROM:-0}" --fps-min "${SMOKE_SPEC_FPS_MIN:-0}" --fps-drop "${SMOKE_SPEC_FPS_DROP:-0}" \
    ${speed[@]+"${speed[@]}"} ${glogs[@]+"${glogs[@]}"} > "$out/check-log.txt" 2>&1; lrc=$?
  if [ ${#gdirs[@]} -eq 0 ]; then
    echo "VERDICT FAIL no goldens under $G (record g1 and g2 with --golden)" > "$out/check-frames.txt"; frc=1
  else
    $CHECK frames --cand "$out/$tag" ${gdirs[@]+"${gdirs[@]}"} --swaps "$SMOKE_SPEC_SWAPS" \
      --k "${SMOKE_SPEC_NOISE_K:-1.5}" --pct "${SMOKE_SPEC_DIFF_PCT:-2.0}" --mad "${SMOKE_SPEC_DIFF_MAD:-3.0}" \
      --blk "${SMOKE_SPEC_DIFF_BLK:-8.0}" $([ "${SMOKE_SPEC_BLK_FAIL:-0}" = 1 ] && echo --blk-fail) > "$out/check-frames.txt" 2>&1; frc=$?
  fi
  verdict=PASS; [ $lrc -eq 0 ] && [ $grc -eq 0 ] && [ $frc -eq 0 ] || { verdict=FAIL; FAILS=$((FAILS+1)); }
  say "TITLE $t $verdict log=$(tail -1 "$out/check-log.txt" | cut -d' ' -f2) gate=$([ -n "${SMOKE_SPEC_GATE:-}" ] && [ "$SMOKE_SPEC_GATE" != - ] && { [ $grc -eq 0 ] && echo PASS || echo FAIL; } || echo -) frames=$(tail -1 "$out/check-frames.txt" | cut -d' ' -f2)"
  grep -E '^CHECK' "$out/check-log.txt" | sed 's/^/    /' | while read -r l; do say "$l"; done
  [ -s "$out/check-gate.txt" ] && grep -aE 'live compiles|PASS|FAIL' "$out/check-gate.txt" | head -2 | cut -c1-200 | sed 's/^/    gate: /' | while read -r l; do say "$l"; done
  grep -E '^CHECK frame .* (FAIL|WARN)|^WORST|^WARNINGS' "$out/check-frames.txt" | head -10 | sed 's/^/    /' | while read -r l; do say "$l"; done
done
if [ $FAILS -ne 0 ]; then say "SMOKE FAIL ($FAILS)"; exit 1; fi
if [ $NORUN -ne 0 ]; then say "SMOKE NOT-RUN ($NORUN title(s) did not run: no verdict)"; exit 3; fi
say "SMOKE PASS"

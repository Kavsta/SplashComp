#!/bin/bash
# pmprep: harvest the pipelines a play session built into the merged pipeline list.
#
#   tools/pm_harvest_pipelines.sh <list.nwpl> <cache dir>... [-- <more cache dirs>]
#
# Merges the cache dirs' journals (pipelines.nwj + pipelines2.nwj, ids filled
# from the local src/ blobs) into <list.nwpl> (an existing list is kept and
# extended), and writes <list>.nwsg next to it (vertex fetch layouts + program
# hashes for the scanner's --signatures-file). Run it on the box that has the
# caches after each play session / test run; the list and signature files hold
# keys and pipeline state only (no shader binaries) and are the only files
# that may be copied to another box.
#
#   PM_MERGE=<path to nwiiu_pipeline_merge>   (default: next to this repo's build)
#   PM_GATES=all|raster|formats|none          (default all: the loader filters by the run's gates)
#   PM_PROFILE=<title profile, e.g. color-splash-fast>  REQUIRED: the stage ids
#     (vs_id, ps_full) are computed under the profile's gates (NWIIU_SPI_MAP,
#     NWIIU_CUBE, NWIIU_SHADER_MASK) exactly as the game computes them; ids
#     harvested under other gates do not resolve on a player's machine.
#   PM_TITLE_ROOT=<dump root> PM_SCAN_PROFILE=<toml with [shader_scan]> [PM_SCAN=<nwiiu_shader_scan>]
#     also write <list>.nwvr: for every cache dir with src/ blobs, a vertex program the dump
#     contains but the game submitted with other register words (semantic table, ...) becomes a
#     register-variant record (ids + word edits, numbers only; the first-launch scan rebuilds it
#     from the player's own bytes and checks the id). Existing records are kept. The same holds for
#     pixel programs submitted with register words no display list sets (SPI / export words): a `P`
#     record (ps_full id + cube + word edits) that the scan rebuilds into the first-launch PS catalog.
#     A variant harvest that fails (an existing .nwvr this build cannot read is never replaced, a failed
#     write) stops the script with exit 7 before the check.
#     Then the CHECK (nwiiu_shader_scan --check-list): the scan a player's first launch runs (this .nwsg +
#     .nwvr, same code, PS catalog) into a temporary cache, then every list record resolves like the
#     runtime: VS through the stage index, PS through the catalog. A register variant the scan cannot
#     rebuild from the dump is dropped from .nwvr together with the list records that need it, with one
#     printed line per variant (ids + record count) and a summary line ("check: ... variants A -> B
#     (dropped N, not rebuilt) records X -> Y ..."). Records unresolved for another reason (VS or PS) are
#     printed with the reason and kept (the prepare gate counts them); PM_DROP_UNRESOLVED=1 drops them too.
#   PM_TIERS="TAG=CACHE_DIR ..."  also write <list>.nwpr, the prewarm priority sidecar (tiered prewarm,
#     NWIIU_SHADER_PREWARM_PRIORITY): per TAG (the resume room, the `map_name` of a save) the list
#     records that CACHE_DIR's journals used. Tags are stored hashed (plist::room_tag: no room names in the
#     repo); identities (hashes) only, no shader data; it is shipped next
#     to the list. An existing sidecar is kept and extended (a tag given again is replaced); ids the final
#     list no longer holds are dropped, so an existing sidecar is re-pruned on every harvest even
#     without PM_TIERS. The cache dirs may be the same ones the list was merged from (a per-room warp
#     run's cache gives that room's tier).
#   Unresolvable records are skipped: a journal record with no src/ blob in any
#     input dir keeps only the ids its run stored (that run's gates, an older
#     translator), which can never match a player's pipelines. The merge prints
#     "no src anywhere (skipped): N". PM_KEEP_UNRESOLVED=1 lists them anyway. An
#     existing <list> given as --add is kept as is: to purge records already in
#     it, remove it and re-harvest from all sources.
set -eu
[ $# -ge 2 ] || { sed -n 2,14p "$0"; exit 3; }
OUT=$1; shift
HERE=$(cd "$(dirname "$0")/.." && pwd)
M=${PM_MERGE:-$HERE/build/nWiiURuntime/nwiiu_pipeline_merge}
[ -x "$M" ] || { echo "no merge tool at $M (set PM_MERGE)"; exit 4; }
[ -n "${PM_PROFILE:-}" ] || { echo "set PM_PROFILE=<title profile> (ids follow its gates)"; exit 5; }
export NWIIU_PROFILE=$PM_PROFILE
ADD=(); [ -s "$OUT" ] && ADD=(--add "$OUT")
SIG=${OUT%.nwpl}.nwsg; SADD=(); [ -s "$SIG" ] && SADD=(--add "$SIG")
TMP=$OUT.new.$$
KEEP=(); [ "${PM_KEEP_UNRESOLVED:-0}" = 1 ] && KEEP=(--keep-unresolved)
"$M" merge --out "$TMP" --gates "${PM_GATES:-all}" ${KEEP[@]+"${KEEP[@]}"} ${ADD[@]+"${ADD[@]}"} "$@"
mv "$TMP" "$OUT"
"$M" sigs --out "$SIG.new.$$" ${SADD[@]+"${SADD[@]}"} "$@"
mv "$SIG.new.$$" "$SIG"
"$M" info "$OUT"
if [ -n "${PM_TITLE_ROOT:-}" ] && [ -n "${PM_SCAN_PROFILE:-}" ]; then
  SCAN=${PM_SCAN:-$HERE/build/nWiiURuntime/nwiiu_shader_scan}
  [ -x "$SCAN" ] || { echo "no scanner at $SCAN (set PM_SCAN)"; exit 4; }
  VAR=${OUT%.nwpl}.nwvr
  for d in "$@"; do
    [ -d "$d/src" ] || continue
    EMT=$(mktemp -d "${TMPDIR:-/tmp}/pmharvest.XXXXXX"); ERC=0
    "$SCAN" --title-root "$PM_TITLE_ROOT" --profile "$PM_SCAN_PROFILE" --cache "$EMT/c" --threads 4 \
      --verify-journal "$d" --emit-variants "$VAR" --report > "$EMT/report.txt" 2>&1 || ERC=$?
    grep -E '^variants' "$EMT/report.txt" | sed "s|\$| $d|" || true
    [ $ERC = 0 ] || { grep -E 'emit-variants|refused' "$EMT/report.txt" || true; rm -rf "$EMT"
                      echo "variant harvest failed for $d (rc=$ERC): $VAR not updated, list not verified"; exit 7; }
    rm -rf "$EMT"
  done
  [ -f "$VAR" ] && echo "variants: $(grep -c '^V ' "$VAR") vertex + $(grep -c '^P ' "$VAR") pixel records in $VAR"
  CHK=$(mktemp -d "${TMPDIR:-/tmp}/pmharvest.XXXXXX"); VARG=(); [ -f "$VAR" ] && VARG=(--variants "$VAR")
  DROP=(); [ "${PM_DROP_UNRESOLVED:-0}" = 1 ] && DROP=(--drop-unresolved)
  RC=0; "$SCAN" --title-root "$PM_TITLE_ROOT" --profile "$PM_SCAN_PROFILE" --cache "$CHK/c" --threads 4 \
    --signatures-file "$SIG" ${VARG[@]+"${VARG[@]}"} --check-list "$OUT" --check-write ${DROP[@]+"${DROP[@]}"} \
    --report > "$CHK/report.txt" 2>&1 || RC=$?
  grep -E '^(signatures file|variants|  variant miss|vs translated|failures|check: )' "$CHK/report.txt" | sed 's/^\([^c]\)/check scan: \1/' || true
  rm -rf "$CHK"
  [ $RC = 0 ] || { echo "check failed (rc=$RC): list not verified"; exit 6; }
  "$M" info "$OUT"
fi
# prewarm priority sidecar: after the check, so it is pruned against the final list
PRI=${OUT%.nwpl}.nwpr
if [ -n "${PM_TIERS:-}" ] || [ -s "$PRI" ]; then
  PKEEP=(); [ -s "$PRI" ] && PKEEP=(--keep "$PRI")
  # shellcheck disable=SC2086
  "$M" tiers --list "$OUT" --out "$PRI.new.$$" ${PKEEP[@]+"${PKEEP[@]}"} --hash-tags ${PM_TIERS:-}
  mv "$PRI.new.$$" "$PRI"
fi

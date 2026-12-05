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
"$M" merge --out "$TMP" --gates "${PM_GATES:-all}" ${ADD[@]+"${ADD[@]}"} "$@"
mv "$TMP" "$OUT"
"$M" sigs --out "$SIG.new.$$" ${SADD[@]+"${SADD[@]}"} "$@"
mv "$SIG.new.$$" "$SIG"
"$M" info "$OUT"

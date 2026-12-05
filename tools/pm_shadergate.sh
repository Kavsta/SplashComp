#!/bin/bash
# pm_shadergate.sh prepare|game <title> <log file or run dir>...  (csshaderlist S4)
#   prepare  the startup prepare: list loaded, 0 failed, card completed (SHADER-PREPARE), unresolved/skipped within the allowlist
#   game     play: ANY live translate / pipeline / async compile in the last SHADER-LIVE-COUNT = FAIL unless allowlisted
# Allowlist: configs/<title>/live-allow.tsv (kind<TAB>max<TAB>reason<TAB>date; printed on every run).
# Exit 0 pass, 1 FAIL, 2 usage. A FAIL means no release.
HERE=$(cd "$(dirname "$0")/.." && pwd)
mode=${1:-}; title=${2:-}
[ -n "$mode" ] && [ -n "$title" ] && [ -n "${3:-}" ] || { sed -n '2,7p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
shift 2
exec python3 -I "$HERE/tools/pm_shadergate.py" "$mode" "$@" --allow "$HERE/configs/$title/live-allow.tsv"

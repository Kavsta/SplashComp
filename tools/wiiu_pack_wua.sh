#!/bin/bash
# wiiu_pack_wua.sh - pack decrypted Wii U title folders (Loadiine layout: code/ content/ meta/) into ONE .wua
# (ZArchive, zstd, random access) and verify it. Generic tool, no game content, no decryption.
#
#   tools/wiiu_pack_wua.sh [options] OUT.wua FOLDER [FOLDER ...]
#
# Each FOLDER is one title (base, update or DLC); its meta/meta.xml gives title_id + title_version, so the
# archive gets <16hex>_v<decimal> subfolders (base+update+DLC can share one file). Options:
#   --zarchive BIN   the `zarchive` CLI (default: $WUA_ZARCHIVE, then PATH)
#   --wua-tool BIN   nwiiu_wua from the runtime build (default: $WUA_TOOL, then PATH)
#   --force          overwrite an existing OUT.wua
#   --min-free-gb N  refuse to start below N GB free on OUT's volume after the estimate (default 10)
#
# Verification (all must pass, exit 0): whole-archive SHA-256 (footer), then for every title folder the
# SHA-256 of EVERY file read back through the runtime's own reader == the SHA-256 of the source file, and the
# file lists are equal. It never deletes or modifies a source folder; only its own staging dir is removed.
set -uo pipefail
die() { echo "wiiu_pack_wua: $*" >&2; exit 2; }
ZA="${WUA_ZARCHIVE:-}"; TOOL="${WUA_TOOL:-}"; FORCE=0; MINFREE=10
while [ $# -gt 0 ]; do
  case "$1" in
    --zarchive) ZA="${2:?}"; shift 2;;
    --wua-tool) TOOL="${2:?}"; shift 2;;
    --force) FORCE=1; shift;;
    --min-free-gb) MINFREE="${2:?}"; shift 2;;
    --) shift; break;;
    -*) die "unknown option $1";;
    *) break;;
  esac
done
[ $# -ge 2 ] || die "usage: wiiu_pack_wua.sh [options] OUT.wua FOLDER [FOLDER ...]"
case "$MINFREE" in ''|*[!0-9]*) die "--min-free-gb must be a nonnegative integer";; esac
MINFREE=$((10#$MINFREE))
OUT="$1"; shift
[ -n "$ZA" ] || ZA="$(command -v zarchive || true)"; [ -n "$ZA" ] && [ -x "$ZA" ] || die "zarchive CLI not found (--zarchive or \$WUA_ZARCHIVE)"
[ -n "$TOOL" ] || TOOL="$(command -v nwiiu_wua || true)"; [ -n "$TOOL" ] && [ -x "$TOOL" ] || die "nwiiu_wua not found (--wua-tool or \$WUA_TOOL)"
case "$OUT" in *.wua) ;; *) die "output must end in .wua";; esac
ODIR="$(cd "$(dirname "$OUT")" && pwd -P)" || die "output directory missing"
OUT="$ODIR/$(basename "$OUT")"
[ ! -d "$OUT" ] || die "$OUT is a directory"
if [ "$FORCE" = 0 ] && { [ -e "$OUT" ] || [ -L "$OUT" ]; }; then
  die "$OUT exists (use --force)"
fi

fsize() { stat -f %z "$1" 2>/dev/null || stat -c %s "$1"; }
free_gb() { df -k "$1" | awk 'NR==2{printf "%d", $4/1048576}'; }
meta() { sed -n "s|.*<$2[^>]*>\([^<]*\)</$2>.*|\1|p" "$1/meta/meta.xml" 2>/dev/null | head -1; }

declare -a NAMES=() SRCS=()
total_kb=0
for f in "$@"; do
  f="$(cd "$f" && pwd -P)" || die "title directory missing"
  case "$ODIR/" in "$f/"*) die "output directory is inside source title $f";; esac
  [ -d "$f/code" ] && [ -d "$f/content" ] && [ -d "$f/meta" ] || die "$f is not a Loadiine folder (code/ content/ meta/)"
  tid="$(meta "$f" title_id | tr 'A-F' 'a-f')"; ver="$(meta "$f" title_version)"
  case "$tid" in [0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f]) ;; *) die "no valid title_id in $f/meta/meta.xml";; esac
  case "$ver" in ''|*[!0-9]*) die "no valid title_version in $f/meta/meta.xml";; esac
  name="${tid}_v${ver}"
  for n in "${NAMES[@]:-}"; do [ "$n" != "$name" ] || die "two folders map to $name"; done
  NAMES+=("$name"); SRCS+=("$f")
  kb="$(du -sk "$f" | cut -f1)"; total_kb=$((total_kb + kb))
  echo "title $name  <- $f  (${kb} KiB)"
done
# the .wua is smaller than the folders; a plain-copy staging fallback would need the full size again
need_gb=$(( total_kb / 1048576 + 1 ))
have="$(free_gb "$ODIR")"
[ "$have" -ge $((need_gb + MINFREE)) ] || die "free space ${have} GB on $ODIR < estimate ${need_gb} GB + floor ${MINFREE} GB"

WORK="$(mktemp -d "$ODIR/.wua-stage.XXXXXX")" || die "cannot create staging dir"
trap 'rm -rf "$WORK"' EXIT
STAGE="$WORK/input"
PACKED="$WORK/archive.wua"
mkdir "$STAGE" || die "cannot create archive input directory"

# staging: APFS/reflink clone (no extra space); plain copy only when clones are unsupported AND space allows
for i in "${!NAMES[@]}"; do
  if ! cp -cR "${SRCS[$i]}" "$STAGE/${NAMES[$i]}" 2>/dev/null && ! cp --reflink=always -R "${SRCS[$i]}" "$STAGE/${NAMES[$i]}" 2>/dev/null; then
    [ "$have" -ge $((2 * need_gb + MINFREE)) ] || die "no clone support and not enough space for a plain-copy staging dir"
    cp -R "${SRCS[$i]}" "$STAGE/${NAMES[$i]}" || die "staging copy failed"
  fi
done

t0=$(date +%s)
"$ZA" "$STAGE" "$PACKED" >"$WORK/pack.log" 2>&1 || { tail -5 "$WORK/pack.log" >&2; die "zarchive failed"; }
t1=$(date +%s)
rm -rf "$STAGE"   # release the clones before verification

echo "pack_seconds=$((t1 - t0))"
src_bytes=$((total_kb * 1024)); wua_bytes="$(fsize "$PACKED")" || die "cannot measure packed archive"
echo "source_KiB=$total_kb wua_bytes=$wua_bytes ratio=$(awk -v a="$wua_bytes" -v b="$src_bytes" 'BEGIN{printf "%.3f", a/b}') saved_pct=$(awk -v a="$wua_bytes" -v b="$src_bytes" 'BEGIN{printf "%.1f", 100*(1-a/b)}')"

fail=0
"$TOOL" verify "$PACKED" || { echo "VERIFY FAIL: archive integrity"; fail=1; }
v0=$(date +%s)
for i in "${!NAMES[@]}"; do
  A="$WORK/source.sha256"; B="$WORK/archive.sha256"
  if ! (cd "${SRCS[$i]}" && find . -type f -print0 | LC_ALL=C sort -z | xargs -0 shasum -a 256) > "$A"; then
    echo "VERIFY FAIL: source read error in ${NAMES[$i]}"
    fail=1
    continue
  fi
  if ! "$TOOL" sha256 "$PACKED" "${NAMES[$i]}" > "$B"; then
    echo "VERIFY FAIL: archive read error in ${NAMES[$i]}"
    fail=1
    continue
  fi
  files="$(wc -l < "$A" | tr -d ' ')"
  if cmp -s "$A" "$B"; then echo "VERIFY OK ${NAMES[$i]}: $files files byte-identical (sha256 each)"
  else echo "VERIFY FAIL ${NAMES[$i]}: file list or hashes differ"; diff "$A" "$B" | head -5; fail=1; fi
done
echo "verify_seconds=$(( $(date +%s) - v0 ))"
[ "$fail" = 0 ] || { echo "FAIL $OUT"; exit 1; }
[ ! -d "$OUT" ] || die "$OUT is a directory"
if [ "$FORCE" = 1 ]; then
  mv -f "$PACKED" "$OUT" || die "cannot place verified archive at $OUT"
else
  mv -n "$PACKED" "$OUT" || die "cannot place verified archive at $OUT"
  [ ! -e "$PACKED" ] || die "$OUT exists (use --force)"
fi
echo "PASS $OUT"

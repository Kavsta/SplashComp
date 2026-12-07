#!/usr/bin/env python3
# Unit test for tools/pm_harvest_pipelines.sh exit status and temp-dir hygiene, with stub merge/scan
# tools (no game data, no real list).
import os, stat, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(os.path.dirname(HERE), "pm_harvest_pipelines.sh")
fails = 0


def expect(cond, what, out=None):
    global fails
    if not cond:
        fails += 1
        print("FAIL:", what)
        if out is not None:
            print("   ", out.stdout.replace("\n", "\n    "), out.stderr)


MERGE = """#!/bin/bash
# stub nwiiu_pipeline_merge: merge/sigs write --out, info prints; STUB_MERGE_RC fails merge
cmd=$1; shift; out=""; all="$*"
while [ $# -gt 0 ]; do [ "$1" = --out ] && { out=$2; shift; }; shift; done
case $cmd in
  merge) [ "${STUB_MERGE_RC:-0}" = 0 ] || exit "$STUB_MERGE_RC"; echo new-list > "$out" ;;
  sigs) echo sigs > "$out" ;;
  tiers) echo "tiers $all" >> "${STUB_TIERS_LOG:-/dev/null}"; echo "NWPR 1" > "$out" ;;
  info) echo "info ok" ;;
esac
"""
SCAN = """#!/bin/bash
# stub nwiiu_shader_scan: --emit-variants exits STUB_EMIT_RC, --check-list exits STUB_CHECK_RC
emit=0; check=0; cache=""
while [ $# -gt 0 ]; do
  case $1 in --emit-variants) emit=1 ;; --check-list) check=1 ;; --cache) cache=$2; shift ;; esac; shift
done
[ -n "$cache" ] && mkdir -p "$cache"
if [ $emit = 1 ]; then echo "variants loaded=0 built=0 emitted=1"; echo "emit-variants: stub" >&2; exit "${STUB_EMIT_RC:-0}"; fi
if [ $check = 1 ]; then echo "check: stub"; exit "${STUB_CHECK_RC:-0}"; fi
"""


def tool(path, text):
    open(path, "w").write(text)
    os.chmod(path, os.stat(path).st_mode | stat.S_IXUSR)


with tempfile.TemporaryDirectory() as d:
    merge, scan = os.path.join(d, "merge"), os.path.join(d, "scan")
    tool(merge, MERGE)
    tool(scan, SCAN)
    tmpdir = os.path.join(d, "tmp")
    os.makedirs(tmpdir)
    cache = os.path.join(d, "cache")
    os.makedirs(os.path.join(cache, "src"))
    lst = os.path.join(d, "t.nwpl")

    def run(**env):
        e = {"PATH": "/usr/bin:/bin", "TMPDIR": tmpdir, "PM_MERGE": merge, "PM_SCAN": scan, "PM_PROFILE": "p",
             "PM_TITLE_ROOT": d, "PM_SCAN_PROFILE": os.path.join(d, "p.toml")}
        e.update(env)
        return subprocess.run(["bash", SCRIPT, lst, cache], capture_output=True, text=True, env=e)

    r = run()
    expect(r.returncode == 0 and open(lst).read() == "new-list\n", "clean harvest exits 0 and writes the list", r)
    expect(os.listdir(tmpdir) == [], "no temp dirs left behind: %r" % os.listdir(tmpdir), r)

    r = run(STUB_EMIT_RC="1")
    expect(r.returncode == 7 and "variant harvest failed" in r.stdout, "a failed variant harvest fails the script", r)
    expect(os.listdir(tmpdir) == [], "no temp dirs left after a failed variant harvest", r)

    r = run(STUB_CHECK_RC="1")
    expect(r.returncode == 6 and "list not verified" in r.stdout, "a failed check fails the script", r)
    expect(os.listdir(tmpdir) == [], "no temp dirs left after a failed check", r)

    open(lst, "w").write("old-list\n")
    r = run(STUB_MERGE_RC="1")
    expect(r.returncode != 0 and open(lst).read() == "old-list\n", "a failed merge keeps the old list", r)

    # prewarm priority sidecar: written only with PM_TIERS or next to an existing sidecar; kept + extended
    tl = os.path.join(d, "tiers.log")
    pri = os.path.join(d, "t.nwpr")
    r = run(STUB_TIERS_LOG=tl)
    expect(r.returncode == 0 and not os.path.exists(pri) and not os.path.exists(tl),
           "no PM_TIERS and no sidecar: no tiers call", r)
    r = run(STUB_TIERS_LOG=tl, PM_TIERS="Room_A=/c/a Room_B=/c/b")
    expect(r.returncode == 0 and os.path.exists(pri), "PM_TIERS writes the sidecar next to the list", r)
    logged = open(tl).read()
    expect("--list " + lst in logged and "--out " + pri + ".new." in logged and "Room_A=/c/a Room_B=/c/b" in logged
           and "--keep" not in logged and "--hash-tags" in logged,
           "first sidecar: list, out, hashed tags, nothing to keep", r)
    expect(os.listdir(tmpdir) == [] and sorted(f for f in os.listdir(d) if ".new." in f) == [],
           "no temp files left by the sidecar step", r)
    open(tl, "w").close()
    r = run(STUB_TIERS_LOG=tl)
    expect(r.returncode == 0 and "--keep " + pri in open(tl).read(), "an existing sidecar is kept and re-pruned", r)

    r = run(PM_PROFILE="")
    expect(r.returncode == 5, "PM_PROFILE is required", r)

sys.exit(1 if fails else 0)

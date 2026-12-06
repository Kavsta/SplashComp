#!/usr/bin/env python3
"""pm_shadergate: shipped-shader-list release gates for nWiiU titles (csshaderlist S4,
mirrors the nativeps5 scripts/nps5lib/shadergate.py model). Standard library only.

  pm_shadergate.py prepare LOG... [--allow FILE]   judge the startup prepare (scan + list prewarm)
  pm_shadergate.py game    LOG... [--allow FILE]   judge play: any live compile = FAIL

prepare FAILS unless
  * the list loaded: "SHADER-PREWARM-LIST list ok entries=N" (a refused or missing list = FAIL),
  * "SHADER-PREWARM ... failed=0" and the list line "failed=0",
  * the card completed: a "SHADER-PREPARE ... total_ms=" line (the prewarm returned) with hold=1,
  * skipped list entries (deadline or nothing to build from) and unresolved records
    (unresolved_vs / unresolved_ps / unresolved_legacy) are within the allowlist,
  * the in-process scan did not refuse ("SHADER-PREPARE-SCAN ... why=" other than the marker),
  * the scan rebuilt every register variant of the list ("variants=B/L" with B == L; never allowlisted:
    a variant that does not rebuild means the exe is older than the list's tools, or the list needs the
    harvest check of tools/pm_harvest_pipelines.sh, which drops such variants with their records).
game FAILS on ANY live compile in the last "SHADER-LIVE-COUNT" line (translate / pipeline /
  async), unless the per-title allowlist covers it; no count line at all = FAIL (nothing proves 0).
  "SHADER-LIVE translate|pipeline" lines after the last count line (a run killed before its exit
  count) are added to that count: a stale periodic count cannot pass a later live compile.

Several logs (or a run dir): every log with SHADER- lines is judged on its own and each must pass
(one run per log; the runtime prints every gate line to stderr, so one run is never split across
logs). Logs without any SHADER- line are ignored; none left = FAIL.

Allowlist (configs/<title>/live-allow.tsv): kind<TAB>max<TAB>reason<TAB>date, every row needs
a reason and a date; kinds: game_translate, game_pipeline, game_async, prepare_skipped,
prepare_unresolved. The gate prints the entry count and the allowed total on every run, so the
list cannot grow silently. Exit 0 pass, 1 FAIL, 2 usage / bad allowlist."""
import os, re, sys

KINDS = {"game_translate", "game_pipeline", "game_async", "prepare_skipped", "prepare_unresolved"}

LIST_OK = re.compile(r"SHADER-PREWARM-LIST list ok entries=(\d+) merged=(\d+) active=(\d+)")
LIST_REFUSED = re.compile(r"SHADER-PREWARM-LIST list refused: (.*)")
LIST_DONE = re.compile(r"SHADER-PREWARM-LIST built=(\d+) staged=(\d+) skipped=(\d+) failed=(\d+)"
                       r"(?: ps_exact=(\d+) unresolved_vs=(\d+) unresolved_ps=(\d+) unresolved_legacy=(\d+))?"
                       r"(?: staged_cached=(\d+) ms_load=(\d+) ms_build=(\d+) ms_build_staged=(\d+))?"
                       r"(?: deadline_skipped=(\d+))?(?: cancelled=(\d+))?")
PREWARM = re.compile(r"SHADER-PREWARM entries=(\d+) built=(\d+) skipped=(\d+) failed=(\d+) hold=(\d) ms=(\d+)")
PREPARE = re.compile(r"SHADER-PREPARE scan_ms=(\d+) prewarm_ms=(\d+) total_ms=(\d+) hold=(\d)")
SCAN = re.compile(r"SHADER-PREPARE-SCAN ran=(\d)(.*)")
LIVE_COUNT = re.compile(r"SHADER-LIVE-COUNT translate=(\d+) pipeline=(\d+) async=(\d+) stalls=(\d+) stall_ms=(\d+) swap=(\d+) at=(\S*)")
LIVE_LINE = re.compile(r"^SHADER-LIVE (translate|pipeline) ", re.M)
FIRST = re.compile(r"SHADER-FIRSTFRAME ms=(\d+)")


def read_allow(path):
    """-> {kind: (max, reason, date)}; ValueError on a bad row."""
    out = {}
    if not path or not os.path.exists(path):
        return out
    for n, line in enumerate(open(path, errors="replace"), 1):
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        f = line.rstrip("\n").split("\t")
        if len(f) < 4 or f[0] not in KINDS or not f[1].isdigit() or not f[2].strip() or not f[3].strip():
            raise ValueError("%s:%d: need kind<TAB>max<TAB>reason<TAB>date, kind in %s" % (path, n, sorted(KINDS)))
        if f[0] in out:
            raise ValueError("%s:%d: kind %s listed twice" % (path, n, f[0]))
        out[f[0]] = (int(f[1]), f[2].strip(), f[3].strip())
    return out


def last(rx, text):
    m = None
    for m in rx.finditer(text):
        pass
    return m


def allow_lines(allow):
    total = sum(v[0] for v in allow.values())
    lines = ["allowlist: %d entr%s, allowed total %d" % (len(allow), "y" if len(allow) == 1 else "ies", total)]
    for k in sorted(allow):
        lines.append("  allow %s <= %d (%s; %s)" % (k, allow[k][0], allow[k][1], allow[k][2]))
    return lines


def judge_prepare(text, allow=None):
    """-> (ok, lines). Pure."""
    allow = allow or {}
    cap = lambda k: allow.get(k, (0, "", ""))[0]
    bad, info = [], []
    ok_m, ref_m = last(LIST_OK, text), last(LIST_REFUSED, text)
    if ref_m:
        bad.append("list refused: %s (re-harvest for this build)" % ref_m.group(1).strip())
    elif not ok_m:
        bad.append("no 'SHADER-PREWARM-LIST list ok' line (no list loaded: NWIIU_SHADER_LIST / NWIIU_PREWARM_LIST?)")
    else:
        info.append("list loaded: %s entries, %s merged with the journals, %s active under the run's gates" % ok_m.groups())
    d = last(LIST_DONE, text)
    if ok_m and not d:
        bad.append("no list result line (prewarm never finished?)")
    if d:
        built, staged, skipped, failed = map(int, d.groups()[:4])
        unres = [int(x) for x in d.groups()[5:8]] if d.group(5) is not None else [0, 0, 0]
        info.append("list prewarm: built %d (%d from scan stages), skipped %d, failed %d" % (built, staged, skipped, failed))
        if d.group(5) is not None:
            info.append("resolve: ps_exact %s, unresolved vs %s / ps %s / legacy %s" % d.groups()[4:8])
        if d.group(9) is not None:
            info.append("prewarm cost (worker ms): staged_cached %s, load %s, build %s, build_staged %s" % d.groups()[8:12])
        if failed:
            bad.append("%d list pipelines failed to build" % failed)
        cut = "" if d.group(13) is None else " (%s cut by the prewarm deadline, %s cancelled by a quit)" % (
            d.group(13), d.group(14) or "0")
        if skipped > cap("prepare_skipped"):
            bad.append("%d list entries skipped%s (allowed %d)" % (skipped, cut, cap("prepare_skipped")))
        if d.group(5) is not None:
            u = sum(unres)
            if u > cap("prepare_unresolved"):
                bad.append("%d list records unresolved (allowed %d)" % (u, cap("prepare_unresolved")))
    p = last(PREWARM, text)
    if not p:
        bad.append("no 'SHADER-PREWARM entries=' line")
    else:
        info.append("prewarm: %s entries, %s built, %s skipped, %s failed, hold=%s, %s ms" % p.groups())
        if int(p.group(4)):
            bad.append("%s prewarm entries failed" % p.group(4))
    pr = last(PREPARE, text)
    if not pr:
        bad.append("no 'SHADER-PREPARE' line (the card never completed)")
    else:
        info.append("card: scan %s ms + prewarm %s ms = %s ms (hold=%s)" % pr.groups())
        if pr.group(4) != "1":
            bad.append("prepare ran without the hold (hold=0): the game started before the card completed")
    s = last(SCAN, text)
    if s:
        why = re.search(r'why="([^"]*)"', s.group(2))
        info.append("scan: ran=%s%s" % (s.group(1), s.group(2)))
        if why and why.group(1) != "marker":
            bad.append("first-launch scan did not run cleanly: %s" % why.group(1))
        var = re.search(r"\bvariants=(\d+)/(\d+)", s.group(2))
        if s.group(1) == "1" and var and int(var.group(1)) < int(var.group(2)):
            bad.append("register variants built %s of %s: the scan did not rebuild %d harvested variants (exe older "
                       "than the list's tools, or the list skipped the harvest check)"
                       % (var.group(1), var.group(2), int(var.group(2)) - int(var.group(1))))
    f = last(FIRST, text)
    if f:
        info.append("first frame at %s ms" % f.group(1))
    return not bad, ["FAIL: " + b for b in bad] + info + allow_lines(allow)


def judge_game(text, allow=None):
    """-> (ok, lines). Pure."""
    allow = allow or {}
    cap = lambda k: allow.get(k, (0, "", ""))[0]
    bad, info = [], []
    c = last(LIVE_COUNT, text)
    slow = len(LIVE_LINE.findall(text))
    if not c:
        bad.append("no SHADER-LIVE-COUNT line (build without the counter, or the run ended before swap 600)")
    else:
        tr, pl, asy, stalls, stall_ms, swap, at = c.groups()
        info.append("live compiles (last count, swap %s, %s): translate %s, pipeline %s, async %s; stalls %s = %s ms; "
                    "%d SHADER-LIVE lines" % (swap, at, tr, pl, asy, stalls, stall_ms, slow))
        after = [m.group(1) for m in LIVE_LINE.finditer(text, c.end())]
        if after:
            info.append("%d SHADER-LIVE lines after the last count line (the run ended without its exit count): "
                        "added to the count" % len(after))
        for kind, n in (("game_translate", int(tr) + after.count("translate")),
                        ("game_pipeline", int(pl) + after.count("pipeline")), ("game_async", int(asy))):
            if n > cap(kind):
                bad.append("%d live %s compiles (allowed %d)" % (n, kind[5:], cap(kind)))
    return not bad, ["FAIL: " + b for b in bad] + info + allow_lines(allow)


def judge_logs(mode, logs, allow=None):
    """logs: [(name, text)] -> (ok, lines). Each log with SHADER- lines is judged on its own; all must pass."""
    judge = judge_prepare if mode == "prepare" else judge_game
    judged = [(name, text) for name, text in logs if "SHADER-" in text]
    if not judged:
        return False, ["FAIL: no SHADER- lines in any log (%s)" % ", ".join(n for n, _ in logs)] + allow_lines(allow or {})
    if len(judged) == 1:
        return judge(judged[0][1], allow)
    ok, lines = True, []
    for name, text in judged:
        one_ok, one = judge(text, allow)
        ok &= one_ok
        lines.append("%s: %s" % (name, "PASS" if one_ok else "FAIL"))
        lines += ["  " + l for l in one if not l.startswith(("allowlist:", "  allow "))]
    return ok, lines + allow_lines(allow or {})


def main(argv):
    if len(argv) < 3 or argv[1] not in ("prepare", "game"):
        print(__doc__)
        return 2
    mode, files, allow_path = argv[1], [], None
    i = 2
    while i < len(argv):
        if argv[i] == "--allow" and i + 1 < len(argv):
            allow_path = argv[i + 1]
            i += 2
            continue
        a = argv[i]
        if os.path.isdir(a):
            files += [os.path.join(a, f) for f in sorted(os.listdir(a)) if f.endswith((".log", ".out", ".err"))]
        else:
            files.append(a)
        i += 1
    if not files:
        print("pm_shadergate: no log files")
        return 2
    try:
        allow = read_allow(allow_path)
    except ValueError as e:
        print("pm_shadergate: bad allowlist: %s" % e)
        return 2
    logs = [(os.path.basename(f), open(f, errors="replace").read()) for f in files]
    ok, lines = judge_logs(mode, logs, allow)
    print("pm_shadergate %s: %s (%s)" % (mode, "PASS" if ok else "FAIL", ", ".join(os.path.basename(f) for f in files)))
    for line in lines:
        print("  " + line)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))

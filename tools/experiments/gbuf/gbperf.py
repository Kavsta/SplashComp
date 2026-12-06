#!/usr/bin/env python3
"""gbperf.py: per-run and per-arm perf table for the gbuf A/B (2026-12-06).

Usage: gbperf.py [--csscore PATH] [--from 3680 --to 3989] LOG...

Per run: csscore fountain metrics (fps, mean, p95, >34 ms share, plaza max,
gpu_busy), the GPU-ENC-WIN windows inside the span (encoders/frame, all
vertex/fragment ms per frame, G-buffer MRT encoder (5 colour targets) count
and vertex/fragment ms, blit encoders and ms over the windows whose top-12 list
names the blits (Bwin = share of such windows)), GPU-FLUSH-WHY batches/frame,
RT-LOADSTORE dont-care counts, COPY-DEDUP skips and the largest footprint in
<label>.mem. The arm is the label without its trailing run digit
(p-r0-al1 -> p-r0-al).
"""
import os
import re
import subprocess
import sys
from collections import defaultdict
from statistics import mean

GBUF_SIG = re.compile(r"^R:\d+x\d+ c\d+(\.\d+){4} ")  # 5 colour targets


def parse_win(line):
    m = re.search(r"swap=(\d+) frames=(\d+) enc=([\d.]+) span=([\d.]+) vtx=([\d.]+) "
                  r"frag=([\d.]+) top=(.*)$", line)
    if not m:
        return None
    w = {"swap": int(m[1]), "enc": float(m[3]), "vtx": float(m[5]), "frag": float(m[6]),
         "g_n": 0.0, "g_v": 0.0, "g_f": 0.0, "b_n": 0.0, "b_ms": 0.0, "b_in": False}
    for ent in m[7].split(","):
        parts = ent.rsplit(":", 3)
        if len(parts) != 4:
            continue
        sig, _total, vf, cnt = parts
        try:
            v, f = (float(x) for x in vf.split("/"))
            n = float(cnt)
        except ValueError:
            continue
        if GBUF_SIG.match(sig + " "):
            w["g_n"] += n
            w["g_v"] += v
            w["g_f"] += f
        elif sig.startswith("B:"):
            w["b_in"] = True
            w["b_n"] += n
            w["b_ms"] += v + f
    return w


def kv(line):
    return {k: v for k, v in re.findall(r"(\w+)=([\w.]+)", line)}


def mem_max(path):
    best = 0.0
    try:
        for line in open(path):
            m = re.search(r"([\d.]+)([KMG])\+?\s*$", line.strip())
            if m:
                val = float(m[1]) * {"K": 1 / 1024, "M": 1, "G": 1024}[m[2]]
                best = max(best, val)
    except OSError:
        pass
    return best


def run_stats(log, csscore, lo, hi):
    r = {"label": os.path.basename(log)[:-4]}
    out = subprocess.run([sys.executable, "-I", csscore, log], capture_output=True,
                         text=True).stdout
    first = out.splitlines()[0] if out else ""
    for key, rx in (("fps", r"fps=([\d.]+)"), ("mean", r"mean=([\d.]+)"),
                    ("p95", r"p95=([\d.]+)"), ("gt34", r">34=([\d.]+)%"),
                    ("plaza", r"plaza_max=([\d.]+)"), ("busy", r"gpu_busy=([\d.]+)")):
        m = re.search(rx, first)
        r[key] = float(m[1]) if m else float("nan")
    wins, why, ls, dd = [], [], [], []
    for line in open(log, errors="replace"):
        if line.startswith("GPU-ENC-WIN"):
            w = parse_win(line)
            if w and lo <= w["swap"] <= hi:
                wins.append(w)
        elif line.startswith(("GPU-FLUSH-WHY", "RT-LOADSTORE", "COPY-DEDUP")):
            d = kv(line)
            if not lo <= int(d.get("swap", -1)) <= hi:
                continue
            if line.startswith("GPU-FLUSH-WHY"):
                why.append(sum(int(v) for k, v in d.items() if k not in ("swap", "frames")) / 30)
            elif line.startswith("RT-LOADSTORE"):
                ls.append((int(d["color_dontcare"]) + int(d["depth_dontcare"]) +
                           int(d["stencil_dontcare"])) / 30)
            else:
                dd.append(int(d["skipped"]) / 30)
    for k in ("enc", "vtx", "frag", "g_n", "g_v", "g_f"):
        r[k] = mean(w[k] for w in wins) if wins else float("nan")
    # the window lists only its top-12 encoder signatures: blits drop out of it
    # when they are cheap, so their numbers are over the windows that list them
    bw = [w for w in wins if w["b_in"]]
    for k in ("b_n", "b_ms"):
        r[k] = mean(w[k] for w in bw) if bw else float("nan")
    r["b_win"] = len(bw) / len(wins) if wins else float("nan")
    r["batches"] = mean(why) if why else float("nan")
    r["dc"] = mean(ls) if ls else float("nan")
    r["dedup"] = mean(dd) if dd else float("nan")
    r["mem"] = mem_max(log[:-4] + ".mem")
    r["nwin"] = len(wins)
    return r


COLS = [("fps", "fps", 5.2), ("mean", "mean", 5.1), ("p95", "p95", 5.1), ("gt34", ">34%", 5.1),
        ("plaza", "plzmax", 6.1), ("busy", "gpubusy", 7.2), ("enc", "enc/f", 6.1),
        ("vtx", "vtx", 5.2), ("frag", "frag", 5.2), ("g_n", "Genc", 5.1), ("g_v", "Gvtx", 5.2),
        ("g_f", "Gfrag", 5.2), ("b_n", "Benc", 5.1), ("b_ms", "Bms", 5.2), ("b_win", "Bwin", 4.2),
        ("batches", "bat/f", 5.1), ("dc", "DC/f", 5.1), ("dedup", "dd/f", 4.1),
        ("mem", "memMB", 6.0)]


def fmt_row(name, r):
    cells = []
    for key, head, spec in COLS:
        w, p = int(spec), int(round((spec - int(spec)) * 10))
        v = r.get(key, float("nan"))
        cells.append(f"{v:{max(w, len(head))}.{p}f}" if v == v else "-".rjust(max(w, len(head))))
    return f"| {name} | " + " | ".join(cells) + " |"


def main(argv):
    csscore = os.path.join(os.path.dirname(os.path.abspath(__file__)), "csscore.py")
    lo, hi, logs = 3680, 3989, []
    it = iter(argv)
    for a in it:
        if a == "--csscore":
            csscore = next(it)
        elif a == "--from":
            lo = int(next(it))
        elif a == "--to":
            hi = int(next(it))
        else:
            logs.append(a)
    if not logs:
        print(__doc__)
        return 2
    head = "| run | " + " | ".join(h for _, h, _ in COLS) + " |"
    sep = "|" + "---|" * (len(COLS) + 1)
    runs = [run_stats(p, csscore, lo, hi) for p in logs]
    print(head)
    print(sep)
    for r in runs:
        print(fmt_row(r["label"], r))
    arms = defaultdict(list)
    for r in runs:
        arms[re.sub(r"\d+$", "", r["label"])].append(r)
    print()
    print(head.replace("| run |", "| arm (n) |"))
    print(sep)
    for arm, rs in arms.items():
        avg = {k: mean(x[k] for x in rs if x[k] == x[k]) if any(x[k] == x[k] for x in rs)
               else float("nan") for k, _, _ in COLS}
        print(fmt_row(f"{arm} ({len(rs)})", avg))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

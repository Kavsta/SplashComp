#!/usr/bin/env python3
"""arms.py: per-run and per-arm numbers for the texture-preload / page-in A-B on the prisma route (agent texpre, 2026-12-06).

Usage: arms.py ARM=log,log,log [ARM=...]   (logs as written by NWIIU_FRAME_TRACE + NWIIU_FRAME_COST=2 + NWIIU_FRAME_TIMES=2)

Per run: frames > 34 / > 40 ms and p95 / p99 over swaps 1100-3990, texture ms (sum of tex= over 1000-3990, count of first-use
textures), shader disk-load ms (sum of xdisk= over 1000-3990), the max frame in the named windows, game speed, footprint.
Per arm: the mean of the runs.  Numbers only.
"""
import re
import sys
from pathlib import Path

FTR = re.compile(r"^FTR swap=(\d+) ms=([\d.]+) .*?tex=([\d.]+)ms/(\d+).*?xdisk=([\d.]+)ms/(\d+)")
WIN = {"first_room": (1030, 1040), "resource_read": (1260, 1268), "tex_1362": (1360, 1363),
       "alloc_1364": (1364, 1368), "plaza_entry": (3434, 3437), "plaza_guest": (3439, 3446), "all_1000_1099": (1000, 1099)}


def pct(v, p):
    v = sorted(v)
    return v[max(1, min(len(v), int(p * len(v) + 0.999999))) - 1] if v else 0.0


def run(path):
    ms, tex, texn, xd = {}, 0.0, 0, 0.0
    for line in Path(path).read_text(errors="replace").splitlines():
        m = FTR.match(line)
        if not m:
            continue
        s = int(m.group(1))
        ms[s] = float(m.group(2))
        if 1000 <= s <= 3990:
            tex += float(m.group(3)); texn += int(m.group(4)); xd += float(m.group(5))
    route = [v for s, v in ms.items() if 1100 <= s <= 3990]
    r = {"n": len(route), "gt34": sum(v > 34 for v in route), "gt40": sum(v > 40 for v in route),
         "p95": pct(route, .95), "p99": pct(route, .99), "tex_ms": tex, "tex_n": texn, "xdisk_ms": xd}
    for k, (lo, hi) in WIN.items():
        w = [ms[s] for s in range(lo, hi + 1) if s in ms]
        r[k] = max(w) if w else 0.0
    txt = Path(path).read_text(errors="replace")
    m = re.findall(r"guest_time_ratio=([\d.]+)", txt)
    r["gtr"] = float(m[-1]) if m else 0.0
    mem = Path(path).with_suffix(".mem")
    r["mem"] = 0.0
    if mem.exists():
        for line in mem.read_text(errors="replace").splitlines():
            m = re.search(r"(\d+(?:\.\d+)?)([MG])\b", line.split(" ", 1)[-1])
            if m:
                r["mem"] = max(r["mem"], float(m.group(1)) * (1024 if m.group(2) == "G" else 1))
    return r


KEYS = ["gt34", "gt40", "p95", "p99", "tex_ms", "tex_n", "xdisk_ms", "first_room", "resource_read", "tex_1362", "alloc_1364",
        "plaza_entry", "plaza_guest", "gtr", "mem"]


def main():
    arms = {}
    for a in sys.argv[1:]:
        name, logs = a.split("=", 1)
        arms[name] = [run(p) for p in logs.split(",")]
    print("%-10s" % "run" + "".join("%13s" % k for k in KEYS))
    for name, rs in arms.items():
        for i, r in enumerate(rs, 1):
            print("%-10s" % ("%s%d" % (name, i)) + "".join("%13.1f" % r[k] for k in KEYS))
        print("%-10s" % (name + " mean") + "".join("%13.1f" % (sum(r[k] for r in rs) / len(rs)) for k in KEYS))


if __name__ == "__main__":
    main()

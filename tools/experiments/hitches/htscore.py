#!/usr/bin/env python3
"""htscore.py: hitch scorer for Color Splash route logs (agent hitches, 2026-12-06). Numbers only.

Usage:
  htscore.py [--route prisma|warp] [--min MS] [--list] [--windows] LOG...

Per log, per route window: frames, p50/p95/p99/max frame time and frames > --min ms (default 34).
--list prints one row per frame over --min with the per-frame breakdown from the FTR line
(NWIIU_FRAME_TRACE=<lo>-<hi> + NWIIU_FRAME_COST=1|2 + NWIIU_FRAME_TIMES=2):
  rt   render-thread busy ms this frame        gw   guest wait on render-thread fences (ms)
  sw   time inside the swap/present step (ms)  gpu  GPU busy ms (GT line, NWIIU_GPU_TIME=2)
  c0/c1/c2 guest core slice ms (c1 = main game thread core)
  draw/tex/texdec/pipe/xlate/xmiss/xdisk/fsread  FRAME_COST buckets (ms)
  heap = MEM*ExpHeap* import wall ms (hc= list, top 8 by non-draw, NWIIU_HLE_CENSUS=1); hle = wall of all
  imports (hcsum; wall, not wall - draw: under the render thread the draw column is overlap, not nesting)
and a one-word cause: the largest of guest code (c-slices minus import wall), heap, file I/O,
texture, shader (xlate+pipe), render thread (rt - draw when rt dominates), GPU, present.
Route windows (prisma pad6): boot <1000, load 1000-1099, early 1100-1449, walk 1450-3399,
plaza_entry 3400-3480, plaza 3481-3649, fountain 3650-3990.  warp: boot <1000, load 1000-1099, room 1100+.
"""
import re
import sys

PRISMA = [("boot", 0, 999), ("load", 1000, 1099), ("early", 1100, 1449), ("walk", 1450, 3399),
          ("plaza_entry", 3400, 3480), ("plaza", 3481, 3649), ("fountain", 3650, 3990)]
WARP = [("boot", 0, 999), ("load", 1000, 1099), ("room", 1100, 99999)]


def pct(v, p):
    if not v:
        return 0.0
    v = sorted(v)
    k = max(1, min(len(v), int(p * len(v) + 0.999999)))
    return v[k - 1]


def mem_max(path):
    """Largest footprint in a <label>.mem sampler file (top -stats mem: 3631M / 3.5G)."""
    best = 0.0
    try:
        for line in open(path):
            f = line.split()
            if len(f) < 2:
                continue
            m = re.match(r"([\d.]+)([KMG])", f[-1])
            if m:
                v = float(m[1]) * {"K": 1 / 1024, "M": 1, "G": 1024}[m[2]]
                best = max(best, v)
    except OSError:
        pass
    return best


def bucket_ms(cost, name):
    m = re.search(r"(?:^| )%s=([\d.]+)ms/(\d+)" % name, cost)
    return (float(m[1]), int(m[2])) if m else (0.0, 0)


def parse(path):
    ft, gt, ftr, spike, sha = {}, {}, {}, {}, ""
    for line in open(path, errors="replace"):
        if line.startswith("EXE-SHA"):
            sha = line.split()[1]
        elif line.startswith("FT swap="):
            m = re.match(r"FT swap=(\d+) ms=([\d.]+)", line)
            if m:
                ft[int(m[1])] = float(m[2])
        elif line.startswith("GT swap="):
            m = re.match(r"GT swap=(\d+) gpu_ms=([\d.]+) busy_ms=([\d.]+) cbs=(\d+)", line)
            if m:
                gt[int(m[1])] = float(m[3])
        elif line.startswith("FTR swap="):
            m = re.match(r"FTR swap=(\d+) ms=([\d.]+) rt_busy=([\d.]+) rt_cmds=(\d+) gwait=([\d.]+) "
                         r"swap_ms=([\d.]+) (.*)$", line)
            if m:
                ftr[int(m[1])] = {"rt": float(m[3]), "cmds": int(m[4]), "gw": float(m[5]),
                                  "sw": float(m[6]), "cost": m[7]}
        elif line.startswith("FRAME-SPIKE"):
            m = re.match(r"FRAME-SPIKE swap=(\d+) ms=([\d.]+) cost (.*)", line)
            if m:
                spike[int(m[1])] = m[3]
    return sha, ft, gt, ftr, spike


def hle_parts(cost):
    """(heap ms, all-import ms, top names) from the hc= list of the frame."""
    heap, names = 0.0, []
    m = re.search(r" hc=(\S+)", cost)
    if m:
        for ent in m[1].split(","):
            mm = re.match(r"([^@]+)@([0-9A-F]+):([\d.]+)/([\d.]+)/([\d.]+)", ent)
            if not mm:
                continue
            wall, draw = float(mm[4]), float(mm[5])
            if "Heap" in mm[1] or mm[1].startswith("MEM"):
                heap += wall
            names.append("%s:%.1f" % (mm[1], wall))
    # Under NWIIU_RENDER_THREAD the census "draw" column is render-thread draw time
    # that overlapped the handler (a global counter), so import time = wall.
    s = re.search(r" hcsum=([\d.]+)/([\d.]+)", cost)
    return heap, float(s[1]) if s else 0.0, names


def row(swap, ms, gpu, r):
    cost = r["cost"] if r else ""
    b = {k: bucket_ms(cost, k)[0] for k in ("draw", "tex", "texdec", "pipe", "xlate", "xmiss", "xdisk",
                                           "fsread", "c0", "c1", "c2")}
    heap, hle, names = hle_parts(cost)
    guest = b["c0"] + b["c1"] + b["c2"]
    rt = r["rt"] if r else 0.0
    parts = {
        "guest-code": max(0.0, guest - hle) if hle else guest,
        "heap": heap,
        "file-io": b["fsread"],
        "texture": b["tex"],
        "shader": b["xlate"] + b["pipe"],
        "render-thread": max(0.0, rt - b["tex"] - b["xlate"] - b["pipe"]),
        "gpu": gpu or 0.0,
        "present": r["sw"] if r else 0.0,
    }
    cause = max(parts, key=parts.get) if r else "?"
    top = re.search(r" top=(\S+)", cost)
    return ("%5d %6.1f rt=%5.1f gw=%5.1f sw=%4.1f gpu=%5.1f c0=%4.1f c1=%5.1f c2=%4.1f draw=%5.1f tex=%4.1f "
            "texdec=%4.1f pipe=%3.1f xlate=%3.1f xmiss=%3.1f xdisk=%3.1f fsread=%4.1f heap=%4.1f hle=%5.1f "
            "cause=%s top=%s hc=%s" % (
                swap, ms, rt, r["gw"] if r else 0.0, r["sw"] if r else 0.0, gpu or 0.0, b["c0"], b["c1"],
                b["c2"], b["draw"], b["tex"], b["texdec"], b["pipe"], b["xlate"], b["xmiss"], b["xdisk"],
                b["fsread"], heap, hle, cause, top[1] if top else "-", ",".join(names[:4])))


def main(argv):
    route, mn, show_list = "prisma", 34.0, False
    logs = []
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "--route":
            route = argv[i + 1]
            i += 2
            continue
        if a == "--min":
            mn = float(argv[i + 1])
            i += 2
            continue
        if a == "--list":
            show_list = True
        elif a == "--windows":
            pass
        else:
            logs.append(a)
        i += 1
    wins = WARP if route == "warp" else PRISMA
    for path in logs:
        sha, ft, gt, ftr, spike = parse(path)
        last = max(ft) if ft else 0
        fp = mem_max(path[:-4] + ".mem" if path.endswith(".log") else path + ".mem")
        speed = ""
        paces = [l for l in open(path, errors="replace") if l.startswith("PACE-STATS")]
        if paces:
            m = re.search(r"guest_time_ratio=([\d.]+)", paces[-1])
            speed = " guest_time_ratio=%s" % (m[1] if m else "?")
        print("# %s sha=%s last_swap=%d footprint_max=%s%s" % (
            path.split("/")[-1], sha, last, ("%.0f MB" % fp) if fp else "-", speed))
        for name, lo, hi in wins:
            v = [ft[s] for s in range(lo, hi + 1) if s in ft]
            if not v:
                continue
            over = [s for s in range(lo, hi + 1) if ft.get(s, 0) > mn]
            print("  %-12s n=%4d p50=%5.1f p95=%5.1f p99=%5.1f max=%6.1f >%g=%d (%.1f%%)" % (
                name, len(v), pct(v, .5), pct(v, .95), pct(v, .99), max(v), mn, len(over),
                100.0 * len(over) / len(v)))
        if show_list:
            for s in sorted(ft):
                if ft[s] > mn:
                    print("   " + row(s, ft[s], gt.get(s), ftr.get(s)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

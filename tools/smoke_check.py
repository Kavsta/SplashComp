#!/usr/bin/env python3
"""Checks for tools/smoke_all.sh (one title run against local goldens). Standard library only.

  smoke_check.py spec <configs/<title>/smoke.tsv>
      prints the spec as shell-safe SMOKE_SPEC_<KEY>='value' lines (unknown keys are an error)
  smoke_check.py log <run.log> [--exit-swap N] [--rc RC] [--fps-from S] [--fps-min F]
                     [--speed-tol T] [--golden-log G ...] [--fps-drop D] [--profile NAME]
      crash / exit / profile / fps / game-speed checks of one run log
  smoke_check.py frames --cand DIR --golden DIR [--golden DIR2] --swaps a,b,c
                     [--k K] [--pct P] [--mad M] [--grid WxH]
      frame diff of frame_<swap>.bmp against the golden run(s) within golden-vs-golden noise (also --blk B)

Every check prints `CHECK <name> PASS|FAIL <detail>` lines and a final `VERDICT PASS|FAIL`; exit 0 = PASS, 1 = FAIL,
2 = usage. Frames are compared on a box-averaged thumbnail (the frame scaled to `--grid`, default 320x180):
  pct = % of thumbnail pixels whose largest channel difference is > 24 (of 255),
  mad = mean absolute channel difference of the thumbnail (0..255),
  blk = the largest mean absolute difference of one cell of a 16x9 grid over the thumbnail (a local change such as a
        missing title card or a wrong glyph run moves blk long before it moves pct or mad).
A candidate frame passes when, against the closer golden, pct <= max(P, K * noise_pct + 0.5) and
mad <= max(M, K * noise_mad + 0.5), where noise_* is golden-vs-golden at that swap (0 with one golden). blk is
held to the floor B against the closer golden, not widened by the golden noise (two goldens that differ, e.g. a
dialogue box one frame apart, are two valid outcomes: a good build matches one of them; a widened limit let a missing
title card through, wiiusplit 12-08 WWHD NWIIU_TEX_ARRAY=0). blk over B is a WARN (look at that frame) unless
--blk-fail makes it a FAIL: a build that shifts the
guest-time phase (another analyzer / generator, other HLE timing) moves blinking prompts and character animation by a
frame or two, which only blk sees, while the two goldens of one binary agree (wiiusplit 12-08: PM title screen).
"""
import argparse
import os
import re
import statistics
import struct
import sys

SPEC_KEYS = {
    "rpx": "main RPX relative to the game dump root",
    "profile": "NWIIU_PROFILE",
    "pad": "pad script, repo relative, or - for none",
    "save": "save label (machine file: SMOKE_SAVE_<LABEL>), or - for a fresh save root",
    "cap": "run cap in seconds (<= 180)",
    "exit_swap": "NWIIU_EXIT_SWAP",
    "dumps": "from:to:step frame dumps compared against the goldens",
    "warmup": "1 = one unscored run first (shader cache of this build), 0 = none",
    "gate": "pm_shadergate title for the live-compile gate, or -",
    "fps_from": "first swap of the fps / speed window",
    "fps_min": "absolute minimum mean fps in the window (0 = off)",
    "fps_drop": "max mean-fps drop vs the goldens (0 = off)",
    "speed_tol": "max |guest_time_ratio - 1| (median over the window), - = off",
    "env": "extra K=V words for the run",
    "args": "extra runner arguments",
    "diff_pct": "frame diff floor for pct",
    "diff_mad": "frame diff floor for mad",
    "diff_blk": "frame diff floor for blk (worst grid cell)",
    "blk_fail": "1 = blk over its limit fails the frame (default 0: WARN)",
    "noise_k": "multiplier of the golden-vs-golden noise",
    "note": "free text",
}

CRASH_RE = re.compile(
    r"(GuestFault|guest fault|Segmentation fault|Bus error|Abort trap|terminate called|"
    r"STOP unsupported|unhandled exception|FATAL|Assertion failed|panic:)",
    re.IGNORECASE)


def out(name, ok, detail):
    print("CHECK %s %s %s" % (name, "PASS" if ok else "FAIL", detail))
    return ok


# ---------------------------------------------------------------- spec
def parse_spec(path):
    spec = {}
    with open(path, encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            line = line.rstrip("\n")
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            if "\t" not in line:
                raise ValueError("%s:%d: expected key<TAB>value" % (path, n))
            key, value = line.split("\t", 1)
            key = key.strip()
            if key not in SPEC_KEYS:
                raise ValueError("%s:%d: unknown key %r" % (path, n, key))
            if key in spec:
                raise ValueError("%s:%d: %s given twice" % (path, n, key))
            spec[key] = value.strip()
    for need in ("rpx", "profile", "cap", "exit_swap", "dumps"):
        if need not in spec:
            raise ValueError("%s: missing %s" % (path, need))
    cap = int(spec["cap"])
    if not 10 <= cap <= 180:
        raise ValueError("%s: cap %d outside 10..180 s" % (path, cap))
    parse_dumps(spec["dumps"])
    return spec


def parse_dumps(text):
    m = re.fullmatch(r"(\d+):(\d+):(\d+)", text)
    if not m:
        raise ValueError("dumps must be from:to:step, got %r" % text)
    a, b, s = (int(x) for x in m.groups())
    if s <= 0 or b < a or a % s:
        raise ValueError("dumps %r: need step > 0, to >= from, from a multiple of step" % text)
    return list(range(a, b + 1, s))


def shell_quote(v):
    return "'" + v.replace("'", "'\\''") + "'"


def cmd_spec(args):
    try:
        spec = parse_spec(args.file)
    except (OSError, ValueError) as e:
        print("SPEC-ERROR %s" % e, file=sys.stderr)
        return 2
    for k in SPEC_KEYS:
        print("SMOKE_SPEC_%s=%s" % (k.upper(), shell_quote(spec.get(k, ""))))
    swaps = parse_dumps(spec["dumps"])
    print("SMOKE_SPEC_DUMP_FROM=%d" % swaps[0])
    print("SMOKE_SPEC_DUMP_TO=%d" % swaps[-1])
    print("SMOKE_SPEC_DUMP_STEP=%d" % (swaps[1] - swaps[0] if len(swaps) > 1 else swaps[0]))
    print("SMOKE_SPEC_SWAPS=%s" % ",".join(str(s) for s in swaps))
    return 0


# ---------------------------------------------------------------- log
FPS_RE = re.compile(r"^FPS .*\|\s*([0-9.]+) fps \|.*\| swap (\d+)")
PACE_RE = re.compile(r"^PACE-STATS .*guest_time_ratio=([0-9.]+)")
SWAP_RE = re.compile(r"(?:^FPS .*\| swap (\d+)$|^FRAME swap=(\d+)|^EXIT-SWAP swap=(\d+)|^SHADER-LIVE-COUNT .* swap=(\d+))")


def read_log(path):
    with open(path, "rb") as f:
        return f.read().decode("utf-8", "replace").splitlines()


def log_stats(lines, fps_from):
    fps, ratios, last_swap, cur_swap = [], [], 0, 0
    crash = []
    exit_reached = None
    profile = None
    for line in lines:
        m = SWAP_RE.search(line)
        if m:
            cur_swap = max(int(g) for g in m.groups() if g)
            last_swap = max(last_swap, cur_swap)
        m = FPS_RE.match(line)
        if m and int(m.group(2)) >= fps_from:
            fps.append(float(m.group(1)))
        m = PACE_RE.match(line)
        if m and cur_swap >= fps_from:
            ratios.append(float(m.group(1)))
        if line.startswith("EXIT-SWAP swap="):
            exit_reached = int(re.match(r"EXIT-SWAP swap=(\d+)", line).group(1))
        if line.startswith("ENV-PROFILE "):
            profile = line
        if CRASH_RE.search(line):
            crash.append(line[:160])
    return {
        "fps": statistics.mean(fps) if fps else None,
        "fps_n": len(fps),
        "speed": statistics.median(ratios) if ratios else None,
        "speed_n": len(ratios),
        "last_swap": last_swap,
        "exit": exit_reached,
        "crash": crash,
        "profile": profile,
    }


def cmd_log(args):
    lines = read_log(args.log)
    st = log_stats(lines, args.fps_from)
    ok = True
    if args.rc is not None:
        ok &= out("rc", args.rc in (0,), "rc=%d (0 = exit swap reached; 124 = cap hit)" % args.rc)
    ok &= out("crash", not st["crash"], "%d crash lines%s" % (
        len(st["crash"]), (": " + st["crash"][0]) if st["crash"] else ""))
    if args.exit_swap:
        ok &= out("exit", st["exit"] == args.exit_swap,
                  "EXIT-SWAP %s (want %d), last swap seen %d" % (st["exit"], args.exit_swap, st["last_swap"]))
    if args.profile:
        p = st["profile"] or ""
        good = ("name=%s " % args.profile) in p and " source=none" not in p and " source=error" not in p
        ok &= out("profile", good, p or "no ENV-PROFILE line (runner older than the title-profile change?)")
    gold = [log_stats(read_log(g), args.fps_from) for g in args.golden_log]
    gfps = [g["fps"] for g in gold if g["fps"] is not None]
    if args.fps_min or args.fps_drop:
        f = st["fps"]
        detail = "mean %s fps over %d lines from swap %d" % ("-" if f is None else "%.2f" % f, st["fps_n"], args.fps_from)
        good = f is not None
        if good and args.fps_min:
            good &= f >= args.fps_min
            detail += ", min %.1f" % args.fps_min
        if good and args.fps_drop and gfps:
            g = statistics.mean(gfps)
            good &= f >= g - args.fps_drop
            detail += ", golden %.2f (max drop %.1f)" % (g, args.fps_drop)
        ok &= out("fps", good, detail)
    if args.speed_tol is not None:
        s = st["speed"]
        good = s is not None and abs(s - 1.0) <= args.speed_tol
        ok &= out("speed", good, "guest_time_ratio median %s over %d PACE-STATS lines (tolerance %.3f)" % (
            "-" if s is None else "%.3f" % s, st["speed_n"], args.speed_tol))
    print("VERDICT %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


# ---------------------------------------------------------------- frames
def read_bmp(path):
    """-> (width, height, rows) with rows top-down, each a bytes object of R,G,B triples."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:2] != b"BM":
        raise ValueError("%s: not a BMP" % path)
    off = struct.unpack_from("<I", data, 10)[0]
    hsize = struct.unpack_from("<I", data, 14)[0]
    w, h = struct.unpack_from("<ii", data, 18)
    bpp = struct.unpack_from("<H", data, 28)[0]
    comp = struct.unpack_from("<I", data, 30)[0]
    if bpp not in (24, 32) or comp not in (0, 3):
        raise ValueError("%s: unsupported BMP (bpp %d, compression %d)" % (path, bpp, comp))
    bypp = bpp // 8
    if bpp == 32 and comp == 3:
        if hsize >= 56:
            masks = struct.unpack_from("<III", data, 54)
        else:
            masks = struct.unpack_from("<III", data, 14 + hsize)
        idx = []
        for m in masks:
            if m not in (0xFF, 0xFF00, 0xFF0000, 0xFF000000):
                raise ValueError("%s: unsupported channel mask %08x" % (path, m))
            idx.append({0xFF: 0, 0xFF00: 1, 0xFF0000: 2, 0xFF000000: 3}[m])
    else:
        idx = [2, 1, 0]  # BI_RGB: B, G, R in memory
    top_down = h < 0
    h = abs(h)
    stride = (w * bypp + 3) & ~3
    rows = []
    for y in range(h):
        src = y if top_down else h - 1 - y
        start = off + src * stride
        row = data[start:start + w * bypp]
        rows.append((row[idx[0]::bypp], row[idx[1]::bypp], row[idx[2]::bypp]))
    return w, h, rows


def thumbnail(path, gw, gh):
    """Box-average the frame to gw x gh; -> ((w, h), flat list of (r, g, b) floats); thumbnail width = min(gw, w)."""
    w, h, rows = read_bmp(path)
    if w < gw or h < gh:
        gw, gh = w, h
    xs = [(i * w) // gw for i in range(gw + 1)]
    ys = [(j * h) // gh for j in range(gh + 1)]
    thumb = []
    for j in range(gh):
        acc = [[0] * gw for _ in range(3)]
        for y in range(ys[j], ys[j + 1]):
            for c in range(3):
                ch = rows[y][c]
                a = acc[c]
                for i in range(gw):
                    a[i] += sum(ch[xs[i]:xs[i + 1]])
        for i in range(gw):
            n = (xs[i + 1] - xs[i]) * (ys[j + 1] - ys[j])
            thumb.append((acc[0][i] / n, acc[1][i] / n, acc[2][i] / n))
    return (w, h), thumb


def compare(ta, tb, width=None):
    """-> (pct, mad, blk) of two thumbnails of equal size (row-major, `width` pixels per row)."""
    if len(ta) != len(tb) or not ta:
        return 100.0, 255.0, 255.0
    n = len(ta)
    if width is None:
        width = n
    height = n // width
    gx, gy = min(16, width), min(9, height)
    cells = [0.0] * (gx * gy)
    counts = [0] * (gx * gy)
    big, tot = 0, 0.0
    for i, ((r1, g1, b1), (r2, g2, b2)) in enumerate(zip(ta, tb)):
        dr, dg, db = abs(r1 - r2), abs(g1 - g2), abs(b1 - b2)
        if max(dr, dg, db) > 24:
            big += 1
        d = dr + dg + db
        tot += d
        c = ((i // width) * gy // height) * gx + (i % width) * gx // width
        cells[c] += d
        counts[c] += 1
    blk = max(cells[c] / (3 * counts[c]) for c in range(len(cells)) if counts[c])
    return 100.0 * big / n, tot / (3 * n), blk


def cmd_frames(args):
    gw, gh = (int(x) for x in args.grid.split("x"))
    swaps = [int(s) for s in args.swaps.split(",") if s]
    goldens = args.golden
    ok = True
    worst = (0.0, 0.0, 0.0)
    warns = 0
    for s in swaps:
        name = "frame_%d.bmp" % s
        cand = os.path.join(args.cand, name)
        gold = [os.path.join(g, name) for g in goldens]
        missing = [p for p in [cand] + gold if not os.path.exists(p)]
        if missing:
            ok &= out("frame %d" % s, False, "missing " + ", ".join(missing))
            continue
        try:
            csize, ct = thumbnail(cand, gw, gh)
            gt = [thumbnail(p, gw, gh) for p in gold]
        except (OSError, ValueError) as e:
            ok &= out("frame %d" % s, False, str(e))
            continue
        if any(size != csize for size, _ in gt):
            ok &= out("frame %d" % s, False, "size %s vs golden %s" % (csize, [size for size, _ in gt]))
            continue
        tw = min(gw, csize[0]) if csize[0] >= gw and csize[1] >= gh else csize[0]
        npct, nmad, nblk = compare(gt[0][1], gt[1][1], tw) if len(gt) > 1 else (0.0, 0.0, 0.0)
        res = [compare(ct, t, tw) for _, t in gt]
        pct, mad, blk = min(res, key=lambda r: (r[1], r[2], r[0]))
        lim_pct = max(args.pct, args.k * npct + 0.5)
        lim_mad = max(args.mad, args.k * nmad + 0.5)
        lim_blk = args.blk
        good = pct <= lim_pct and mad <= lim_mad and (blk <= lim_blk or not args.blk_fail)
        worst = (max(worst[0], pct / lim_pct), max(worst[1], mad / lim_mad), max(worst[2], blk / lim_blk))
        ok &= out("frame %d" % s, good,
                  "pct %.2f (limit %.2f, noise %.2f) mad %.2f (limit %.2f, noise %.2f) blk %.1f (limit %.1f, noise %.1f)%s" % (
                      pct, lim_pct, npct, mad, lim_mad, nmad, blk, lim_blk, nblk,
                      " WARN blk" if blk > lim_blk and not args.blk_fail else ""))
        if blk > lim_blk and not args.blk_fail:
            warns += 1
    print("WORST pct/limit %.2f mad/limit %.2f blk/limit %.2f" % worst)
    print("WARNINGS %d frame(s) over the blk limit%s" % (warns, " (look at them)" if warns else ""))
    print("VERDICT %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("spec")
    p.add_argument("file")
    p = sub.add_parser("log")
    p.add_argument("log")
    p.add_argument("--exit-swap", type=int, default=0)
    p.add_argument("--rc", type=int)
    p.add_argument("--fps-from", type=int, default=0)
    p.add_argument("--fps-min", type=float, default=0.0)
    p.add_argument("--fps-drop", type=float, default=0.0)
    p.add_argument("--speed-tol", type=float)
    p.add_argument("--golden-log", action="append", default=[])
    p.add_argument("--profile")
    p = sub.add_parser("frames")
    p.add_argument("--cand", required=True)
    p.add_argument("--golden", action="append", required=True)
    p.add_argument("--swaps", required=True)
    p.add_argument("--k", type=float, default=1.5)
    p.add_argument("--pct", type=float, default=2.0)
    p.add_argument("--mad", type=float, default=3.0)
    p.add_argument("--blk", type=float, default=8.0)
    p.add_argument("--blk-fail", action="store_true")
    p.add_argument("--grid", default="320x180")
    args = ap.parse_args(argv)
    if args.cmd == "frames" and len(args.golden) > 2:
        ap.error("at most two goldens")
    return {"spec": cmd_spec, "log": cmd_log, "frames": cmd_frames}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

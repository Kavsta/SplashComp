#!/usr/bin/env python3
"""gbdiffsum.py: per-swap framediff table from gbdiff.sh outputs (diff-<arm>.txt).

Usage: gbdiffsum.py diff-A.txt [diff-B.txt ...]

Each input holds, per swap, three bmpcmp lines: "oo" (off1 vs off2),
"on" (off1 vs arm) and "mk" (arm pixels that differ from off1 outside the
dilated off/off noise mask). Prints one row per swap with the share of
pixels that differ (oo / on), and the outside-mask count, one column group
per input, then the totals.
"""
import os
import re
import sys


def parse(path):
    rows = {}
    for line in open(path):
        m = re.match(r"swap (\d+) (oo|on|mk): (.*)$", line)
        if not m:
            continue
        swap, kind, rest = int(m[1]), m[2], m[3]
        r = rows.setdefault(swap, {})
        if kind in ("oo", "on"):
            r[kind + "_gt0"] = float(re.search(r"gt0=([\d.]+)%", rest)[1])
            r[kind + "_mean"] = float(re.search(r"mean=([\d.]+)", rest)[1])
        else:
            r["out"] = int(re.search(r"outside: px=\d+ gt0=(\d+)", rest)[1])
            r["out_max"] = int(re.search(r"outside: .*? max=(\d+)", rest)[1])
    return rows


def main(argv):
    if not argv:
        print(__doc__)
        return 2
    data = [(os.path.basename(p)[5:-4], parse(p)) for p in argv]
    swaps = sorted(set().union(*(d.keys() for _, d in data)))
    head = "| swap | " + " | ".join(f"{n}: oo % / arm % / outside px" for n, _ in data) + " |"
    print(head)
    print("|---:|" + "---:|" * len(data))
    for s in swaps:
        cells = []
        for _, d in data:
            r = d.get(s)
            cells.append("-" if not r or "out" not in r else
                         f"{r['oo_gt0']:.2f} / {r['on_gt0']:.2f} / {r['out']}")
        print(f"| {s} | " + " | ".join(cells) + " |")
    cells = []
    for _, d in data:
        rs = [r for r in d.values() if "out" in r]
        same = sum(1 for r in rs if r["on_gt0"] == 0)
        cells.append(f"identical {same}/{len(rs)}, outside sum {sum(r['out'] for r in rs)}, "
                     f"max {max((r['out'] for r in rs), default=0)}")
    print("| total | " + " | ".join(cells) + " |")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

#!/usr/bin/env python3
"""htpcfunc.py: per-hitch guest-function roll-up of NWIIU_PC_SAMPLE samples (agent hitches, 2026-12-06).

Usage: htpcfunc.py <export_dir> <log> [--min MS] [--from N --to M] [--thread 01000000] [--top 12]

Reads FTR lines (NWIIU_FRAME_TRACE + NWIIU_FRAME_COST=1 + NWIIU_PC_SAMPLE=<us> + NWIIU_PC_SAMPLE_TOP=<n>) and,
for each frame over --min ms (default 34) in [from, to], groups the pcs= samples of one guest thread into guest
functions. Function entries come from the generated export (targets of linked branches plus blocks that start with
`stwu r1, -X(r1)`, as tools/experiments/hotspot/hsfunc.py). Import pcs (0xC000xxxx) stay one bucket per import.
Prints, per frame, the top functions with their sample share and an ms estimate (share x the thread's slice ms of
that frame from top=). Addresses and counts only: the export is read locally and nothing of it is printed.
A final block sums the same over all listed frames.
"""
import bisect
import collections
import glob
import os
import pickle
import re
import sys


def entries_of(export):
    cache = os.path.join(export, "..", ".htpcfunc-entries.pickle")
    if os.path.exists(cache):
        return pickle.load(open(cache, "rb"))
    ent = set()
    bl = re.compile(r"ppc::b\(cpu, (0x[0-9A-F]{8}), true\)")
    blk = re.compile(r'^extern "C" void recomp_([0-9A-F]{8})\(')
    first = re.compile(r"\s*// 0x[0-9A-F]{8}: (0x[0-9A-F]{8})")
    for f in sorted(glob.glob(os.path.join(export, "block_*.cpp"))):
        pend = None
        for line in open(f, errors="replace"):
            m = blk.match(line)
            if m:
                pend = int(m.group(1), 16)
                continue
            if pend is not None:
                m = first.match(line)
                if m:
                    if (int(m.group(1), 16) & 0xFFFF0000) == 0x94210000:
                        ent.add(pend)
                    pend = None
            m = bl.search(line)
            if m:
                ent.add(int(m.group(1), 16))
    entries = sorted(ent)
    pickle.dump(entries, open(cache, "wb"))
    return entries


def main(argv):
    export, log = argv[0], argv[1]
    opts = {"--min": "34", "--from": "0", "--to": "999999", "--thread": "01000000", "--top": "12"}
    i = 2
    while i < len(argv):
        opts[argv[i]] = argv[i + 1]
        i += 2
    mn, lo, hi, thr, top = float(opts["--min"]), int(opts["--from"]), int(opts["--to"]), opts["--thread"], int(
        opts["--top"])
    entries = entries_of(export)
    total = collections.Counter()
    total_ms = collections.defaultdict(float)
    for line in open(log, errors="replace"):
        if not line.startswith("FTR swap="):
            continue
        m = re.match(r"FTR swap=(\d+) ms=([\d.]+) ", line)
        swap, ms = int(m[1]), float(m[2])
        if ms <= mn or not (lo <= swap <= hi):
            continue
        t = re.search(r" top=(\S+)", line)
        slice_ms = 0.0
        if t:
            for ent in t[1].split(","):
                a, v = ent.split(":")
                if a == thr:
                    slice_ms = float(v)
        p = re.search(r" pcs=(\S+)", line)
        if not p:
            continue
        by = collections.Counter()
        for ent in p[1].split(","):
            mm = re.match(r"([0-9A-F]{8}):([0-9A-F]{8})<([0-9A-F]{8}):(\d+)", ent)
            if not mm or mm[1] != thr:
                continue
            pc, n = int(mm[2], 16), int(mm[4])
            if pc >= 0xC0000000:
                key = "import:%08X<%s" % (pc, mm[3])
            else:
                k = bisect.bisect_right(entries, pc) - 1
                key = "fn:%08X" % (entries[k] if k >= 0 else 0)
            by[key] += n
        s = sum(by.values())
        if not s:
            continue
        print("swap %d ft=%.1f %s slice=%.1f ms samples=%d (top-%d pcs only)" % (swap, ms, thr, slice_ms, s, top))
        for key, n in by.most_common(top):
            print("   %-28s %5d %5.1f%% ~%.1f ms" % (key, n, 100.0 * n / s, slice_ms * n / s))
            total[key] += n
            total_ms[key] += slice_ms * n / s
    s = sum(total.values())
    if s:
        print("ALL listed frames: samples %d" % s)
        for key, n in total.most_common(top * 2):
            print("   %-28s %5d %5.1f%% ~%.1f ms" % (key, n, 100.0 * n / s, total_ms[key]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

#!/usr/bin/env python3
"""Decode an NWIIU_FLIGHTREC dump (.nwflrec) to text.

usage: flightrec_decode.py DUMP [--event NAME[,NAME..]] [--swap A[-B]]
                           [--ring N] [--tail N]
Records are merged across rings in timestamp order.
"""
import argparse
import struct
import sys

EVENTS = ["none", "swap", "draw", "gx2call", "import", "dl_record",
          "dl_replay_begin", "dl_replay_end", "texture", "fallback",
          "trigger", "note", "movie"]
HEADER = struct.Struct("<8sIIIiiIIIQ32s")
RING = struct.Struct("<IIQQQQ32s")
RECORD = struct.Struct("<QIHBBQQQQ")


def cstr(raw):
    return raw.split(b"\0", 1)[0].decode("ascii", "replace")


def read_dump(data):
    magic, version, rsize, nrings, sig, pid, swap, dump, level, t_dump, why = \
        HEADER.unpack_from(data, 0)
    if magic != b"NWFLREC1" or rsize != RECORD.size:
        raise ValueError("not an NWFLREC1 dump")
    head = dict(version=version, rings=nrings, sig=sig, pid=pid, swap=swap,
                level=level, t_dump=t_dump, why=cstr(why))
    pos = HEADER.size
    records = []
    rings = []
    for _ in range(nrings):
        index, shared, tid, cap, hd, count, name = RING.unpack_from(data, pos)
        pos += RING.size
        rings.append(dict(index=index, shared=shared, capacity=cap, head=hd,
                          count=count, name=cstr(name)))
        for _ in range(count):
            t, sw, ev, tidx, flags, a0, a1, a2, a3 = RECORD.unpack_from(data, pos)
            pos += RECORD.size
            records.append((t, sw, ev, tidx, flags, (a0, a1, a2, a3)))
    records.sort(key=lambda r: r[0])
    return head, rings, records


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dump")
    ap.add_argument("--event")
    ap.add_argument("--swap")
    ap.add_argument("--ring", type=int)
    ap.add_argument("--tail", type=int)
    args = ap.parse_args()
    with open(args.dump, "rb") as f:
        head, rings, records = read_dump(f.read())
    print("# pid=%d why=%s swap=%d level=%d sig=%d" % (
        head["pid"], head["why"], head["swap"], head["level"], head["sig"]))
    for r in rings:
        print("# ring %d %s head=%d kept=%d cap=%d" % (
            r["index"], r["name"], r["head"], r["count"], r["capacity"]))
    wanted = set(args.event.split(",")) if args.event else None
    lo = hi = None
    if args.swap:
        a, _, b = args.swap.partition("-")
        lo, hi = int(a), int(b or a)
    out = []
    t0 = records[0][0] if records else 0
    for t, sw, ev, tidx, flags, a in records:
        name = EVENTS[ev] if ev < len(EVENTS) else "ev%d" % ev
        if wanted and name not in wanted:
            continue
        if lo is not None and not lo <= sw <= hi:
            continue
        if args.ring is not None and tidx != args.ring:
            continue
        out.append("%12.6f swap=%-6d r%-2d %-16s %s" % (
            (t - t0) / 1e9, sw, tidx, name,
            " ".join("%x" % v for v in a)))
    if args.tail:
        out = out[-args.tail:]
    print("\n".join(out))


if __name__ == "__main__":
    sys.exit(main())

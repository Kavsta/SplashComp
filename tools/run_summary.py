#!/usr/bin/env python3
# run_summary.py <log> [swap_lo] [swap_hi]: fps / pace / movie / crash summary of a native-runner log.
import re, sys, statistics as st
L = open(sys.argv[1], errors="replace").read().splitlines()
lo = int(sys.argv[2]) if len(sys.argv) > 2 else 0
hi = int(sys.argv[3]) if len(sys.argv) > 3 else 10**9
fps = [(int(m.group(2)), float(m.group(1))) for l in L for m in [re.match(r"FPS .*\| ([\d.]+) fps .*swap (\d+)", l)] if m]
w = [f for s, f in fps if lo <= s <= hi]
last = fps[-1][0] if fps else 0
ps = [l for l in L if l.startswith("PACE-STATS")]
ratio = [float(re.search(r"guest_time_ratio=([\d.]+)", l).group(1)) for l in ps if "guest_time_ratio" in l]
dc = [(int(m.group(1)), int(m.group(2))) for l in L for m in [re.search(r"^FRAME swap=(\d+) .*draw_count=(\d+)", l)] if m]
dps = ""
if len(dc) > 1:
    (s0, d0), (s1, d1) = dc[-2], dc[-1]
    dps = "%.0f" % ((d1 - d0) / max(1, s1 - s0))
fr = [l for l in L if l.startswith("H264-FRAME")]
sess = [l for l in L if l.startswith("H264-SESSION")]
ex = [l for l in L if re.match(r"exit \d+", l)]
bad = [l for l in L if re.search(r"FAULT|fault|Segmentation|abort|EXHAUSTED|OSLockMutex|STOP (?!instruction_budget)", l)]
print("swaps_last=%d fps_med=%s fps_min=%s fps_max=%s n=%d [%d..%s] ratio_med=%s draws/swap_last=%s" % (
    last, "%.1f" % st.median(w) if w else "-", "%.1f" % min(w) if w else "-", "%.1f" % max(w) if w else "-", len(w), lo, hi,
    "%.3f" % st.median(ratio) if ratio else "-", dps))
import re as _re
_ts=[float(m.group(1)) for x in L if x.startswith("H264-FRAME") for m in [_re.search(r"timestamp=([-0-9.e+]+)", x)] if m]
_back=sum(1 for a,b in zip(_ts,_ts[1:]) if b<a)
print("h264_frames=%d backward=%d sessions=%s" % (len(fr), _back, " | ".join(sorted(set(sess))) or "-"))
print("exit=%s issues=%d %s" % (ex[-1] if ex else "?", len(bad), " || ".join(sorted(set(b[:110] for b in bad))[:4])))

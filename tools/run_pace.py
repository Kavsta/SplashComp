#!/usr/bin/env python3
# run_pace.py <log> <swap_lo> [swap_hi]: pacing verdict for a native-runner log (stderr).
# FPS lines (per ~interval) -> fps med/min; FRAME-SPIKE (>50 ms frames) in window; PACE-STATS after the
# first FPS line >= lo: summed frame-interval histogram, guest_time_ratio min/max, flips/s min.
import re, sys, statistics as st
L = open(sys.argv[1], errors="replace").read().splitlines()
lo = int(sys.argv[2]); hi = int(sys.argv[3]) if len(sys.argv) > 3 else 10**9
fps = []; spikes = []; hist = [0]*5; ratio = []; flips = []; inwin = False; last = 0
for l in L:
    m = re.match(r"FPS .*\| ([\d.]+) fps .*swap (\d+)", l)
    if m:
        s = int(m.group(2)); last = s; inwin = lo <= s <= hi
        if inwin: fps.append(float(m.group(1)))
        continue
    m = re.match(r"FRAME-SPIKE swap=(\d+) ms=([\d.]+)", l)
    if m and lo <= int(m.group(1)) <= hi: spikes.append(float(m.group(2))); continue
    if l.startswith("PACE-STATS") and inwin:
        h = re.search(r"hist\[[^\]]*\]=([\d,]+)", l)
        if h: hist = [a + int(b) for a, b in zip(hist, h.group(1).split(","))]
        r = re.search(r"guest_time_ratio=([\d.]+)", l); f = re.search(r"flips/s=([\d.]+)", l)
        if r: ratio.append(float(r.group(1)))
        if f: flips.append(float(f.group(1)))
n = sum(hist) or 1
print("window=[%d..%s] last_swap=%d fps_med=%s fps_min=%s n=%d" % (lo, hi if hi < 10**9 else "end", last,
      "%.1f" % st.median(fps) if fps else "-", "%.1f" % min(fps) if fps else "-", len(fps)))
print("frame-interval hist <20,20-28,28-38,38-52,>=52 ms = %s (n=%d): >38 ms %.2f %%, >=52 ms %.2f %%" % (hist, n, 100.0*(hist[3]+hist[4])/n, 100.0*hist[4]/n))
print("spikes>50ms=%d >100ms=%d max=%.1f ms | guest_time_ratio min=%s max=%s | flips/s min=%s med=%s" % (len(spikes),
      sum(1 for s in spikes if s > 100), max(spikes) if spikes else 0, min(ratio) if ratio else "-", max(ratio) if ratio else "-",
      min(flips) if flips else "-", "%.2f" % st.median(flips) if flips else "-"))

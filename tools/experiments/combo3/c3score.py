#!/usr/bin/env python3
# c3score.py <log>...: main guest thread thr=01000000 ms/frame over FRAME-COST-WIN windows ending in 3512-3872 and 3690-3910,
# GPU ms/frame (GT lines) over exactly the frames of those windows (mean / p95 of summed cb time and of busy union),
# render thread RT-STATS busy (swap 3900 window) + snap copy, fountain FT 3650-4050, plaza max 3400-3480,
# approach p99 3300-3650, canal 2300-3300 mean, walk 4100-5450 mean.
import sys, re
def pct(v, p):
    v = sorted(v); return v[min(len(v)-1, int(round(p/100*(len(v)-1))))] if v else 0
mean = lambda v: sum(v)/len(v) if v else 0
print("run | exe | thr01 3512-3872 | thr01 3690-3910 | GPU sum mean/p95 (3512-3872) | GPU busy mean/p95 (3512-3872) | GPU busy mean/p95 (3690-3910) | cbs/f | RT busy/copy | fount fps mean p50 p99 >34 | plaza max | appr p99 | canal | walk | late | last swap | exit")
for f in sys.argv[1:]:
    ft = {}; gt = {}; wins = []; sha = '?'; ex = '?'; rt = '-'; late = '?'; last = 0
    for line in open(f, errors='replace'):
        if line.startswith('EXE-SHA'): sha = line.split()[1][:8]
        elif line.startswith('exit '): ex = line.split()[1]
        m = re.match(r'FT swap=(\d+) ms=([\d.]+)', line)
        if m: ft[int(m.group(1))] = float(m.group(2)); last = int(m.group(1)); continue
        m = re.match(r'GT swap=(\d+) gpu_ms=([\d.]+) busy_ms=([\d.]+) cbs=(\d+)', line)
        if m: gt[int(m.group(1))] = (float(m.group(2)), float(m.group(3)), int(m.group(4))); continue
        if line.startswith('GPU-TIME-WIN'): late = re.search(r'late=(\d+)', line).group(1)
        if line.startswith('FRAME-COST-WIN'):
            s = int(re.search(r'swap=(\d+)', line).group(1))
            m = re.search(r'thr=[^ ]*?01000000:([\d.]+)', line)
            wins.append((s, float(m.group(1)) if m else None))
        if line.startswith('RT-STATS'):
            s = int(re.search(r'swap=(\d+)', line).group(1))
            if 3800 <= s <= 4000:
                b = re.search(r'busy_ms=([\d.]+)', line); c = re.search(r' copy_ms=([\d.]+)', line)
                rt = f"{b.group(1)}/{c.group(1) if c else '?'}"
    def wsel(a, b):
        thr = []; frames = []; prev = None
        for s, t in wins:
            if a <= s <= b and t is not None and prev is not None:
                thr.append(t); frames += list(range(prev + 1, s + 1))
            prev = s
        g = [gt[x] for x in frames if x in gt]
        return thr, g
    t1, g1 = wsel(3512, 3872); t2, g2 = wsel(3690, 3910)
    win = lambda a, b: [ft[s] for s in ft if a <= s < b]
    fo = win(3650, 4050); ap = win(3300, 3650); pl = win(3400, 3480); fm = mean(fo)
    gs = lambda g, k: f"{mean([x[k] for x in g]):.2f}/{pct([x[k] for x in g], 95):.2f}"
    print(f"{f.split('/')[-1][:-4]} | {sha} | {mean(t1):.2f} ({len(t1)}) | {mean(t2):.2f} ({len(t2)}) | {gs(g1,0)} | {gs(g1,1)} | {gs(g2,1)} | "
          f"{mean([x[2] for x in g1]):.1f} | {rt} | {1000/fm if fm else 0:.2f} {fm:.1f} {pct(fo,50):.1f} {pct(fo,99):.1f} {100*sum(x>34 for x in fo)/max(1,len(fo)):.1f}% | "
          f"{max(pl or [0]):.1f} | {pct(ap,99):.1f} | {mean(win(2300,3300)):.1f} | {mean(win(4100,5450)):.1f} | {late} | {last} | {ex}")

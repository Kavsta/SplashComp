#!/usr/bin/env python3
"""csscore.py <log>...: Color Splash csgpu scorer (numbers only).
Per log: fountain (FT 3650-3990: fps, mean, p50, p95, p99, >34 ms), plaza max (FT 3400-3480), approach p99
(3300-3650), main guest thread thr01 + GPU busy mean/p95 over FRAME-COST-WIN windows ending 3512-3872,
GPU-ENC-WIN / GPU-PIPE-WIN means over the same windows. --timeline lo-hi [--min ms]: per-frame rows
(FT, GT busy/cbs, FTR fields, FRAME-SPIKE buckets)."""
import re, sys, statistics as st

def pct(v, p):
    if not v: return 0.0
    v = sorted(v); k = max(1, min(len(v), int(p * len(v) + 0.999999)))
    return v[k - 1]

def parse(path):
    ft, gt, ftr, spike, fcw, enc, pipe = {}, {}, {}, {}, [], [], []
    sha = ''
    for line in open(path, errors='replace'):
        if line.startswith('EXE-SHA'): sha = line.split()[1]
        elif line.startswith('FT swap='):
            m = re.match(r'FT swap=(\d+) ms=([\d.]+)', line); ft[int(m[1])] = float(m[2])
        elif line.startswith('GT swap='):
            m = re.match(r'GT swap=(\d+) gpu_ms=([\d.]+) busy_ms=([\d.]+) cbs=(\d+)', line)
            gt[int(m[1])] = (float(m[3]), int(m[4]), float(m[2]))
        elif line.startswith('FTR swap='):
            d = dict(re.findall(r'(\w+)=([\w.:,/]+)', line)); ftr[int(d['swap'])] = d
        elif line.startswith('FRAME-SPIKE'):
            m = re.match(r'FRAME-SPIKE swap=(\d+) ms=([\d.]+) cost (.*)', line)
            if m: spike[int(m[1])] = m[3].strip()
        elif line.startswith('FRAME-COST-WIN'):
            m = re.search(r'swap=(\d+).*thr=01000000:([\d.]+)', line)
            if m: fcw.append((int(m[1]), float(m[2])))
        elif line.startswith('GPU-ENC-WIN'): enc.append(line.strip())
        elif line.startswith('GPU-PIPE-WIN'): pipe.append(line.strip())
    return sha, ft, gt, ftr, spike, fcw, enc, pipe

def summary(path):
    sha, ft, gt, ftr, spike, fcw, enc, pipe = parse(path)
    f = [ft[s] for s in range(3650, 3991) if s in ft]
    pl = [ft[s] for s in range(3400, 3481) if s in ft]
    ap = [ft[s] for s in range(3300, 3651) if s in ft]
    wins = [(s, t) for s, t in fcw if 3512 <= s <= 3872]
    thr = st.mean([t for _, t in wins]) if wins else 0
    lo = wins[0][0] - 29 if wins else 3483; hi = wins[-1][0] if wins else 3872
    busy = [gt[s][0] for s in range(lo, hi + 1) if s in gt]
    cbs = [gt[s][1] for s in range(lo, hi + 1) if s in gt]
    out = (f"{path.split('/')[-1]} sha={sha} fountain fps={1000/st.mean(f) if f else 0:.2f} mean={st.mean(f) if f else 0:.1f} "
           f"p50={pct(f,.5):.1f} p95={pct(f,.95):.1f} p99={pct(f,.99):.1f} >34={100*sum(x>34 for x in f)/max(1,len(f)):.1f}% "
           f"plaza_max={max(pl) if pl else 0:.1f}@{max(range(3400,3481), key=lambda s: ft.get(s,0))} approach_p99={pct(ap,.99):.1f} "
           f"thr01={thr:.2f} gpu_busy={st.mean(busy) if busy else 0:.2f}/p95 {pct(busy,.95):.2f} cbs={st.mean(cbs) if cbs else 0:.1f} n={len(busy)}")
    print(out)
    for e in enc:
        m = re.search(r'swap=(\d+)', e)
        if m and lo <= int(m[1]) <= hi + 30: print('  ', e[:1400])
    for p in pipe:
        m = re.search(r'swap=(\d+)', p)
        if m and lo <= int(m[1]) <= hi + 30: print('  ', p[:1400])

def timeline(path, lo, hi, mn):
    sha, ft, gt, ftr, spike, fcw, enc, pipe = parse(path)
    print(f"# {path} sha={sha}")
    for s in range(lo, hi + 1):
        if s not in ft or ft[s] < mn: continue
        g = gt.get(s, (0, 0, 0)); r = ftr.get(s, {})
        keys = ('rt_busy', 'rt_cmds', 'gwait', 'swap_ms', 'draw', 'tex', 'texdec', 'xlate', 'xmiss', 'c0', 'c1', 'c2', 'pipe')
        extra = ' '.join(f"{k}={r[k]}" for k in keys if k in r)
        print(f"{s} ft={ft[s]:.1f} gpu_busy={g[0]:.1f} cbs={g[1]} {extra} {'' if r else spike.get(s, '')[:220]}")

if __name__ == '__main__':
    a = sys.argv[1:]
    if a and a[0] == '--timeline':
        lo, hi = map(int, a[1].split('-')); mn = 0.0; rest = a[2:]
        if rest and rest[0] == '--min': mn = float(rest[1]); rest = rest[2:]
        for p in rest: timeline(p, lo, hi, mn)
    elif not (a and a[0] == '--enc'):
        for p in a: summary(p)

def enc_agg(path, lo, hi):
    """--enc lo-hi: mean of GPU-ENC-WIN / GPU-PIPE-WIN windows ending in [lo, hi]."""
    from collections import defaultdict
    sig = defaultdict(lambda: [0.0, 0.0, 0.0, 0.0]); pipe = defaultdict(lambda: [0.0, 0.0, 0.0])
    head = defaultdict(float); nw = 0; npw = 0
    for line in open(path, errors='replace'):
        if line.startswith('GPU-ENC-WIN'):
            s = int(re.search(r'swap=(\d+)', line)[1])
            if not lo <= s <= hi: continue
            nw += 1
            for k in ('enc', 'span', 'vtx', 'frag'):
                head[k] += float(re.search(rf' {k}=([\d.]+)', line)[1])
            for item in line.split(' top=', 1)[1].strip().split(','):
                name, rest = item.rsplit(':', 3)[0], item.rsplit(':', 3)[1:]
                ms, vf, n = rest; v, f = vf.split('/')
                a = sig[name]; a[0] += float(ms); a[1] += float(v); a[2] += float(f); a[3] += float(n)
        elif line.startswith('GPU-PIPE-WIN'):
            s = int(re.search(r'swap=(\d+)', line)[1])
            if not lo <= s <= hi: continue
            npw += 1
            top = line.split(' top=', 1)[1].strip()
            for item in top.split(','):
                if not item: continue
                name, est, d, solo = item.rsplit(':', 3)
                a = pipe[name]; a[0] += float(est); a[1] += float(d); a[2] += float(solo)
    if not nw: print(f"{path}: no GPU-ENC-WIN in {lo}-{hi}"); return
    print(f"# {path} windows={nw} " + ' '.join(f"{k}={v/nw:.2f}" for k, v in head.items()))
    print("# top signatures (ms/f span, vtx/frag ms/f, encoders/f; windows where a sig is outside top-12 count 0)")
    for name, a in sorted(sig.items(), key=lambda x: -x[1][0])[:16]:
        print(f"  {a[0]/nw:6.2f}  {a[1]/nw:5.2f}/{a[2]/nw:5.2f}  n={a[3]/nw:5.1f}  {name}")
    print("# top pipelines (est ms/f, draws/f, solo ms/f; top-20 per window only)")
    for name, a in sorted(pipe.items(), key=lambda x: -x[1][0])[:20]:
        print(f"  {a[0]/npw:6.3f}  {a[1]/npw:6.1f}  {a[2]/npw:6.3f}  {name}")

if __name__ == '__main__' and len(sys.argv) > 2 and sys.argv[1] == '--enc':
    lo, hi = map(int, sys.argv[2].split('-'))
    for p in sys.argv[3:]: enc_agg(p, lo, hi)

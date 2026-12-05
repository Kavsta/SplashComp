#!/usr/bin/env python3
"""hsexp.py <exe> <export_dir> <guest.json> [N]: static expansion of the generated code in the hot dispatchers.
For the N (default 12) shard dispatchers with the most samples, map every host instruction of the dispatcher to the
guest instruction it was generated for (atos inline frames -> generated source line -> guest address), then report
host instructions per guest instruction, sample-weighted, by PPC instruction class, plus dispatcher overhead."""
import sys, re, subprocess, json, collections, bisect, os
exe, export, gj = sys.argv[1], sys.argv[2], sys.argv[3]
N = int(sys.argv[4]) if len(sys.argv) > 4 else 12
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
j = json.load(open(gj))
samples = {int(k, 16): v for k, v in j['by_guest'].items()}
words = {int(k, 16): v for k, v in j['words'].items()}
# block start list per shard from registry order: shard = index/128 over sorted block starts
blocks = []
rx = re.compile(r'^extern "C" void recomp_([0-9A-F]{8})\(')
shard_of = {}
import glob
for f in sorted(glob.glob(os.path.join(export, 'block_*.cpp'))):
    sh = int(re.search(r'block_(\d+)\.cpp', f).group(1))
    for l in open(f, errors='replace'):
        m = rx.match(l)
        if m:
            a = int(m.group(1), 16); blocks.append(a); shard_of[a] = sh
blocks.sort()
def shard(a):
    k = bisect.bisect_right(blocks, a) - 1
    return shard_of[blocks[k]]
per_shard = collections.Counter()
for a, c in samples.items():
    per_shard[shard(a)] += c
nm = subprocess.run(['nm', '-n', exe], capture_output=True, text=True).stdout.split('\n')
syms = []
for l in nm:
    p = l.split()
    if len(p) == 3 and p[1] in 'tT':
        syms.append((int(p[0], 16), p[2]))
syms.sort()
addr_of = {n: (a, syms[i + 1][0] if i + 1 < len(syms) else a) for i, (a, n) in enumerate(syms)}
loc_rx = re.compile(r'\((block_\d+\.cpp):(\d+)\)')
src_cache = {}
def guest_addr(fname, line):
    if fname not in src_cache:
        g = []
        for n, l in enumerate(open(os.path.join(export, fname), errors='replace'), 1):
            m = re.match(r'\s*// (0x[0-9A-F]{8}): (0x[0-9A-F]{8})', l)
            if m:
                g.append((n, int(m.group(1), 16))); words[int(m.group(1), 16)] = int(m.group(2), 16)
        src_cache[fname] = g
    g = src_cache[fname]
    k = bisect.bisect_right(g, (line, 1 << 40)) - 1
    return g[k][1] if k >= 0 else None
host_per_guest = collections.Counter()
disp_instr = collections.Counter(); block_count = collections.Counter()
for sh, c in per_shard.most_common(N):
    name = '_dispatch_recompiled_blocks_%04d' % sh
    lo, hi = addr_of[name]
    addrs = list(range(lo, hi, 4))
    inp = '\n'.join('0x%x\n0x1' % a for a in addrs) + '\n'
    res = subprocess.run(['atos', '-o', exe, '-i'], input=inp, capture_output=True, text=True).stdout.split('\n')
    groups, cur = [], []
    for l in res:
        if l.strip() == '0x1':
            groups.append(cur); cur = []
        elif l.strip():
            cur.append(l)
    for a, grp in zip(addrs, groups):
        ga = None
        for l in grp:
            m = loc_rx.search(l)
            if m:
                fn = l.split(' (in ')[0]
                ga = 'D' if fn.startswith('dispatch_recompiled_blocks_') else guest_addr(m.group(1), int(m.group(2)))
                break
        if ga == 'D' or ga is None:
            disp_instr[sh] += 1
        else:
            host_per_guest[ga] += 1
    block_count[sh] = sum(1 for b in blocks if shard_of[b] == sh)
    print('shard %04d samples %d: dispatcher %d host instr total, %d in switch/guards/prologue (%.1f per block case, %d blocks)'
          % (sh, c, (hi - lo) // 4, disp_instr[sh], disp_instr[sh] / max(1, block_count[sh]), block_count[sh]))
from hsfunc_klass import klass
tot_s = 0; w_host = 0.0; cls = collections.defaultdict(lambda: [0, 0.0, 0, 0])
for a, c in samples.items():
    if a in host_per_guest:
        h = host_per_guest[a]
        tot_s += c; w_host += c * h
        k = klass(words[a]); cls[k][0] += c; cls[k][1] += c * h
# unweighted static over all guest instrs seen in these shards
for a, h in host_per_guest.items():
    k = klass(words[a]); cls[k][2] += 1; cls[k][3] += h
print('\nsample-weighted host instructions per guest instruction (hot shards, block bodies only): %.2f over %d samples'
      % (w_host / max(1, tot_s), tot_s))
st = sum(v[2] for v in cls.values()); sh_ = sum(v[3] for v in cls.values())
print('static (unweighted) host instructions per guest instruction in these shards: %.2f (%d guest, %d host)' % (sh_ / max(1, st), st, sh_))
print('class                                         samples  weighted host/guest   static host/guest')
for k, v in sorted(cls.items(), key=lambda kv: -kv[1][0]):
    print('  %-44s %6d   %6.2f   %6.2f' % (k, v[0], v[1] / max(1, v[0]), v[3] / max(1, v[2])))

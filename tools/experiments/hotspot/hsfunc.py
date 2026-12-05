#!/usr/bin/env python3
"""hsfunc.py <export_dir> <guest.json>... : group sampled guest addresses into guest functions.
Function entries = targets of linked direct branches (bl) in the generated source + blocks that start with a
stack-frame prologue (stwu r1). Prints rank, entry, samples, share, ms/frame (with --ms <main ms/frame>)."""
import re, sys, json, glob, os, bisect, collections, pickle
args = sys.argv[1:]
ms = None
if '--ms' in args:
    k = args.index('--ms'); ms = float(args[k + 1]); del args[k:k + 2]
bodyms = None
if '--bodyms' in args:
    k = args.index('--bodyms'); bodyms = float(args[k + 1]); del args[k:k + 2]
export, files = args[0], args[1:]
cache = os.path.join(os.path.dirname(files[0]), 'entries.pickle')
if os.path.exists(cache):
    entries, blocks = pickle.load(open(cache, 'rb'))
else:
    ent, blocks = set(), []
    bl = re.compile(r'ppc::b\(cpu, (0x[0-9A-F]{8}), true\)')
    blk = re.compile(r'^extern "C" void recomp_([0-9A-F]{8})\(')
    first = re.compile(r'\s*// 0x[0-9A-F]{8}: (0x[0-9A-F]{8})')
    for f in sorted(glob.glob(os.path.join(export, 'block_*.cpp'))):
        pend = None
        for l in open(f, errors='replace'):
            m = blk.match(l)
            if m:
                pend = int(m.group(1), 16); blocks.append(pend); continue
            if pend is not None:
                m = first.match(l)
                if m:
                    w = int(m.group(1), 16)
                    if (w & 0xFFFF0000) == 0x94210000:  # stwu r1, -X(r1)
                        ent.add(pend)
                    pend = None
            m = bl.search(l)
            if m:
                ent.add(int(m.group(1), 16))
    entries = sorted(ent); blocks = sorted(blocks)
    pickle.dump((entries, blocks), open(cache, 'wb'))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from hsfunc_klass import klass
tot = 0; by = collections.Counter(); per_addr = collections.defaultdict(collections.Counter); disp = 0
cats = collections.Counter()
opc = collections.Counter()
for f in files:
    j = json.load(open(f))
    tot += j['tot']; disp += j['disp']
    for k, v in j['cat'].items(): cats[k] += v
    for a, c in j['by_guest'].items():
        a = int(a, 16)
        k = bisect.bisect_right(entries, a) - 1
        e = entries[k] if k >= 0 else 0
        by[e] += c; per_addr[e][a] += c
        opc[klass(j['words']['%08X' % a])] += c
g = sum(by.values())
print('main-thread samples %d; guest block bodies %d (%.1f%%); dispatcher switch/guards %d (%.1f%%); functions hit %d'
      % (tot, g, 100.0 * g / tot, disp, 100.0 * disp / tot, len(by)))
for k, v in cats.most_common():
    print('  cat %-48s %6d %5.1f%%%s' % (k, v, 100.0 * v / tot, ('  %.2f ms/f' % (ms * v / tot)) if ms else ''))
print('-- guest block samples by PPC instruction class (sample lands on that instruction)')
for k, v in opc.most_common():
    print('  %-44s %6d %5.1f%% of guest%s' % (k, v, 100.0 * v / g, ('  %.2f ms/f' % (bodyms * v / g)) if bodyms else ''))
cum = 0
print('rank entry     samples  %thread %guest  cum%guest  ms/frame  blocks  hottest addr (share of fn)')
for r, (e, c) in enumerate(by.most_common(int(os.environ.get('TOP', '40'))), 1):
    cum += c
    k = bisect.bisect_right(entries, e)
    end = entries[k] if k < len(entries) else e
    nb = bisect.bisect_left(blocks, end) - bisect.bisect_left(blocks, e)
    ha, hc = per_addr[e].most_common(1)[0]
    print('%3d  %08X  %6d  %5.2f  %5.2f  %6.1f  %8s  %5d  %08X (%.0f%%) size=%d'
          % (r, e, c, 100.0 * c / tot, 100.0 * c / g, 100.0 * cum / g, ('%.3f' % (bodyms * c / g)) if bodyms else (('%.3f' % (ms * c / tot)) if ms else '-'), nb, ha, 100.0 * hc / c, end - e))
# concentration
vals = sorted(by.values(), reverse=True)
for n in (10, 25, 50, 100, 200, 500):
    print('top %d functions = %.1f%% of guest block samples' % (n, 100.0 * sum(vals[:n]) / g))

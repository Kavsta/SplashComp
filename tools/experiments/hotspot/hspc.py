#!/usr/bin/env python3
"""hspc.py <hostpc.txt> <exe> <export_dir>: map a NWIIU_HOSTPC_SAMPLE flat profile (main thread) to host functions
and, for generated code, to guest addresses (atos inline frames -> generated source line -> guest address).
Writes <hostpc.txt>.guest.json for hsfunc.py / hsexp.py. Numbers, symbols and addresses only."""
import re, sys, subprocess, collections, bisect, os, json
pcf, exe, export = sys.argv[1], sys.argv[2], sys.argv[3]
want = sys.argv[4].upper() if len(sys.argv) > 4 else None   # optional guest thread filter (hex address)
main = collections.Counter(); other = 0; per_thread = collections.Counter()
for l in open(pcf):
    if l.startswith('#'):
        print(l.strip()); continue
    f = l.split()
    pc, m, n = f[0], f[1], f[2]
    th = f[3] if len(f) > 3 else '00000000'
    if m == '1':
        per_thread[th] += int(n)
        if want is None or th == want: main[int(pc, 16)] += int(n)
    else: other += int(n)
print('main host thread samples by guest thread: ' + ', '.join('%s:%d' % kv for kv in per_thread.most_common(8)))
if want: pcf = pcf + '.' + want
tot = sum(main.values())
print('main-thread samples %d, other threads %d, distinct main pcs %d' % (tot, other, len(main)))
addrs = sorted(main)
inp = '\n'.join('0x%x\n0x1' % a for a in addrs) + '\n'
res = subprocess.run(['atos', '-o', exe, '-i'], input=inp, capture_output=True, text=True).stdout.split('\n')
groups, cur = [], []
for l in res:
    if l.strip() == '0x1':
        groups.append(cur); cur = []
    elif l.strip():
        cur.append(l)
loc_rx = re.compile(r'\((block_\d+\.cpp):(\d+)\)')
src_cache = {}; words = {}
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
flat = collections.Counter(); by_guest = collections.Counter(); disp = 0; disp_shard = collections.Counter()
helper_in_guest = collections.Counter()
cat = collections.Counter()
for a, grp in zip(addrs, groups):
    c = main[a]
    if not grp:
        flat['?? 0x%x' % a] += c; cat['unknown'] += c; continue
    inner = grp[0].split(' (in ')[0]
    gen = None
    for l in grp:
        m = loc_rx.search(l)
        if m:
            fn = l.split(' (in ')[0]
            gen = ('D', fn) if fn.startswith('dispatch_recompiled_blocks_') else ('B', guest_addr(m.group(1), int(m.group(2))))
            break
    if gen and gen[0] == 'B' and gen[1] is not None:
        by_guest[gen[1]] += c; cat['guest code: block bodies'] += c
        if not inner.startswith('recomp_'): helper_in_guest[inner[:70]] += c
        flat['[guest block bodies]'] += c
    elif gen:
        disp += c; disp_shard[gen[1]] += c; cat['guest code: shard dispatcher (pc switch, guards, prologue)'] += c
        flat['[shard dispatcher switch/guards]'] += c
    else:
        outer = grp[-1].split(' (in ')[0]   # the real (non-inlined) host function
        flat[outer[:120]] += c
        inner = outer
        if 'Executor::run_slice' in inner: cat['Executor::run_slice (outer dispatch loop, HLE entry)'] += c
        elif 'Executor::step' in inner or 'ppc::' in inner: cat['interpreter / out-of-line ppc helpers'] += c
        else: cat['everything else (HLE, renderer, system libs)'] += c
waits = sum(v for k, v in flat.items() if k.startswith('0x') or k.startswith('?? '))
print('samples without a symbol in the exe (system libraries: kernel waits, memmove, Metal): %d' % waits)
print('-- main thread by category (flat, leaf pc)')
for k, v in cat.most_common():
    print('  %6d %5.1f%%  %s' % (v, 100.0 * v / tot, k))
print('-- top host functions (flat)')
for k, v in flat.most_common(45):
    print('  %6d %5.1f%%  %s' % (v, 100.0 * v / tot, k))
print('-- inlined runtime helpers inside block bodies (innermost inline frame)')
hs = sum(helper_in_guest.values())
for k, v in helper_in_guest.most_common(25):
    print('  %6d %5.1f%% of bodies  %s' % (v, 100.0 * v / max(1, sum(by_guest.values())), k))
print('-- dispatcher overhead by shard (top 10)')
for k, v in disp_shard.most_common(10):
    print('  %6d  %s' % (v, k))
json.dump({'tot': tot, 'by_guest': {('%08X' % k): v for k, v in by_guest.items()}, 'disp': disp,
           'words': {('%08X' % k): words[k] for k in by_guest}, 'cat': dict(cat)}, open(pcf + '.guest.json', 'w'))

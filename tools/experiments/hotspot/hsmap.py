#!/usr/bin/env python3
"""hsmap.py <sample.txt> <exe> <export_dir> [--frames N] [--frame-ms MS]
cshotspot: turn a macOS `sample` call graph of the Color Splash native exe into
 (1) a main-thread category split (guest code / dispatch / HLE gx2 / HLE other / runtime helpers / idle),
 (2) a ranked list of guest functions (by guest address via the generated-source line tables).
Numbers and symbols only; no game data is written."""
import re, sys, subprocess, collections, bisect, os, glob, json

sample, exe, export = sys.argv[1], sys.argv[2], sys.argv[3]
lines = open(sample, errors='replace').read().split('\n')
i0 = next(i for i, l in enumerate(lines) if l.startswith('Call graph:'))
i1 = next(i for i, l in enumerate(lines) if i > i0 and (l.startswith('Total number in stack') or l.startswith('Sort by top of stack')))
rx = re.compile(r'^([ +!:|]*?)(\d+) (.*)$')
nodes = []  # (depth, count, text)
threads = []
for l in lines[i0 + 1:i1]:
    m = rx.match(l)
    if not m:
        continue
    depth = len(m.group(1))
    nodes.append([depth, int(m.group(2)), m.group(3), 0])
# self counts
stack = []
for idx, n in enumerate(nodes):
    while stack and nodes[stack[-1]][0] >= n[0]:
        stack.pop()
    if stack:
        nodes[stack[-1]][3] += n[1]
    stack.append(idx)
load = None
for l in lines:
    m = re.match(r'\s*(0x[0-9a-f]+)\s+-\s+0x[0-9a-f]+\s+\+?paper-mario-color-splash-native', l)
    if m:
        load = int(m.group(1), 16)
        break
sym_rx = re.compile(r'^(.*?)\s+\(in ([^)]*)\)(?: \+ (\d+))?\s+\[(0x[0-9a-f]+)')

def parse(text):
    m = sym_rx.match(text)
    if not m:
        return text.strip(), '', None
    return m.group(1), m.group(2), int(m.group(4), 16)

# walk threads
cur_thread = None
path = []
thread_tot = collections.Counter()
cat = collections.defaultdict(collections.Counter)      # thread -> category -> samples
leaf_guest = collections.defaultdict(collections.Counter)  # thread -> host addr -> samples (self in generated code)
helper_from_guest = collections.defaultdict(collections.Counter)
hle_sym = collections.defaultdict(collections.Counter)
self_sym = collections.defaultdict(collections.Counter)
GX2 = re.compile(r'gx2|Gx2|GX2|Wwhd|Latte|latte|SDL_|Metal|MTL|AGX|IOGPU|metalfx|shader|Shader|texture|Texture|IOSurface|CA::|CoreAnimation|QuartzCore|objc_|IOConnect|mach_msg', re.I)
def is_gen(s):
    return s.startswith('dispatch_recompiled_blocks_') or s.startswith('recomp_')
for idx, (depth, count, text, kids) in enumerate(nodes):
    while path and path[-1][0] >= depth:
        path.pop()
    name, image, addr = parse(text)
    path.append((depth, name, image, addr))
    if text.startswith('Thread_'):
        cur_thread = text.split('   ')[0].strip() + (' main' if 'main-thread' in text else '')
        thread_tot[cur_thread] = count
        continue
    selfc = count - kids
    if selfc <= 0:
        continue
    names = [p[1] for p in path]
    t = cur_thread
    self_sym[t][name] += selfc
    in_slice = next((k for k, n in enumerate(names) if 'Executor::run_slice' in n), None)
    if in_slice is None:
        if any(('idle_to' in n or 'nanosleep' in n or 'usleep' in n or '__semwait' in n or 'cond_wait' in n or 'mach_wait_until' in n or 'sleep_for' in n or 'sleep_until' in n) for n in names):
            cat[t]['idle/sleep'] += selfc
        else:
            cat[t]['outside run_slice (scheduler, present, other)'] += selfc
        continue
    below = names[in_slice + 1:]
    if not below:
        cat[t]['run_slice self (dispatch loop)'] += selfc
        continue
    first = below[0]
    if is_gen(first):
        # generated code; leaf may be a runtime helper called from it
        gen_k = max(k for k, n in enumerate(below) if is_gen(n))
        if gen_k == len(below) - 1:
            cat[t]['guest code (generated)'] += selfc
            leaf_guest[t][addr] += selfc
        else:
            cat[t]['runtime helper called from guest code'] += selfc
            helper_from_guest[t][below[gen_k + 1]] += selfc
            # charge to the calling guest site as well (separate table)
        continue
    if 'Executor::step' in first:
        cat[t]['interpreter (Executor::step)'] += selfc
        continue
    # HLE: find handler name = first frame that is not std::function plumbing
    h = next((n for n in below if 'std::__1::__function' not in n and 'std::__1::function' not in n and '__invoke' not in n), first)
    blob = ' '.join(below)
    if any(('idle_to' in n or 'nanosleep' in n or '__semwait' in n or 'mach_wait_until' in n) for n in below):
        cat[t]['idle/sleep'] += selfc
    elif GX2.search(blob):
        cat[t]['HLE gx2 / renderer / GPU'] += selfc
    else:
        cat[t]['HLE other imports'] += selfc
    hle_sym[t][h[:110]] += selfc

main = next((t for t in thread_tot if t.endswith(' main')), max(thread_tot, key=thread_tot.get))
out = {'threads': dict(thread_tot), 'main': main}
print('load', hex(load) if load else None)
print('threads (samples):')
for t, c in thread_tot.most_common(8):
    print('  %6d %s' % (c, t))
for t in [main] + [x for x, _ in thread_tot.most_common(4) if x != main and sum(cat[x].values()) and cat[x].get('guest code (generated)', 0)]:
    tot = thread_tot[t]
    print('\n== %s: %d samples' % (t, tot))
    for k, v in cat[t].most_common():
        print('  %6d %5.1f%%  %s' % (v, 100.0 * v / tot, k))
    print('  -- top self symbols')
    for k, v in self_sym[t].most_common(25):
        print('  %6d %5.1f%%  %s' % (v, 100.0 * v / tot, k[:120]))
    print('  -- helpers called from guest code')
    for k, v in helper_from_guest[t].most_common(12):
        print('  %6d %5.1f%%  %s' % (v, 100.0 * v / tot, k[:120]))
    print('  -- HLE handlers (self samples below handler)')
    for k, v in hle_sym[t].most_common(25):
        print('  %6d %5.1f%%  %s' % (v, 100.0 * v / tot, k))

# guest mapping for the main thread
addrs = sorted(a for a in leaf_guest[main] if a)
if not addrs or load is None:
    sys.exit(0)
SENT = '0x1'
inp = '\n'.join(('0x%x\n%s' % (a, SENT)) for a in addrs) + '\n'
res = subprocess.run(['atos', '-o', exe, '-l', hex(load), '-i'], input=inp, capture_output=True, text=True).stdout.split('\n')
groups, cur = [], []
for l in res:
    if l.strip() == SENT:
        groups.append(cur); cur = []
    elif l.strip():
        cur.append(l)
loc_rx = re.compile(r'\((block_\d+\.cpp):(\d+)\)')
src_cache = {}
words = {}
def guest_addr(fname, line):
    if fname not in src_cache:
        g = []
        for n, l in enumerate(open(os.path.join(export, fname), errors='replace'), 1):
            m = re.match(r'\s*// (0x[0-9A-F]{8}): (0x[0-9A-F]{8})', l)
            if m:
                g.append((n, int(m.group(1), 16)))
                words[int(m.group(1), 16)] = int(m.group(2), 16)
        src_cache[fname] = g
    g = src_cache[fname]
    k = bisect.bisect_right(g, (line, 1 << 40)) - 1
    return g[k][1] if k >= 0 else None
by_guest = collections.Counter()
unmapped = 0
disp_overhead = 0
for a, grp in zip(addrs, groups):
    c = leaf_guest[main][a]
    ga = None
    # innermost frame first; pick the first frame located in a block_*.cpp at a line inside a block body
    for l in grp:
        m = loc_rx.search(l)
        if m:
            fn = l.split(' (in ')[0]
            if fn.startswith('dispatch_recompiled_blocks_'):
                ga = 'DISPATCH'
            else:
                ga = guest_addr(m.group(1), int(m.group(2)))
            break
    if ga == 'DISPATCH':
        disp_overhead += c
    elif ga is None:
        unmapped += c
    else:
        by_guest[ga] += c
tot = thread_tot[main]
gtot = sum(by_guest.values())
print('\n== main thread generated code: %d samples; in block bodies %d, dispatcher switch/guards %d (%.1f%% of thread), unmapped %d'
      % (gtot + disp_overhead + unmapped, gtot, disp_overhead, 100.0 * disp_overhead / tot, unmapped))
json.dump({'tot': tot, 'by_guest': {('%08X' % k): v for k, v in by_guest.items()}, 'disp': disp_overhead, 'words': {('%08X' % k): words[k] for k in by_guest},
           'cat': dict(cat[main])}, open(sample + '.guest.json', 'w'))

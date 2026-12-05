#!/usr/bin/env python3
"""hstree.py <sample.txt> [levels] [minpct]: main-thread inclusive tree below Executor::run_slice (names only)."""
import re, sys
lines = open(sys.argv[1], errors='replace').read().split('\n')
levels = int(sys.argv[2]) if len(sys.argv) > 2 else 3
minpct = float(sys.argv[3]) if len(sys.argv) > 3 else 0.7
i0 = next(i for i, l in enumerate(lines) if l.startswith('Call graph:'))
i1 = next(i for i, l in enumerate(lines) if i > i0 and l.startswith('Total number in stack'))
rx = re.compile(r'^([ +!:|]*?)(\d+) (.*)$')
def short(t):
    t = re.sub(r'\s+\(in [^)]*\).*$', '', t)
    t = re.sub(r'std::__function::__func<(.*?), std::allocator.*', r'fn<\1>', t)
    t = t.replace('nwii::runtime::', '')
    t = re.sub(r'\(nwii::runtime::CafeRuntime&\)', '()', t)
    return t[:150]
main = False; tot = 0; base = None
for l in lines[i0 + 1:i1]:
    m = rx.match(l)
    if not m: continue
    d, c, t = len(m.group(1)), int(m.group(2)), m.group(3)
    if t.startswith('Thread_'):
        main = 'main-thread' in t; tot = c; base = None; continue
    if not main: continue
    if base is None and 'Executor::run_slice' in t:
        base = d; print('%6d %5.1f%% run_slice (inclusive)' % (c, 100.0 * c / tot)); continue
    if base is not None and d <= base: base = None if 'Executor::run_slice' not in t else d
    if base is not None and d > base and (d - base) // 2 <= levels and 100.0 * c / tot >= minpct:
        print('%s%6d %5.1f%% %s' % ('  ' * ((d - base) // 2), c, 100.0 * c / tot, short(t)))

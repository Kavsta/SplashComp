#!/usr/bin/env python3
"""gbtrace.py <log> [--frames]: summarise NWIIU_PASS_TRACE (PT/PB lines) and NWIIU_GPU_ENC_DETAIL (GE lines).

Per traced swap: stream batches (one command buffer each) by flush reason, render passes by attachment set
with load/store and why each pass ended, copies (blits) by reason, standalone clears, blits outside the stream
(texture uploads, downloads, mips). Then an oracle over the traced frames: for every stored attachment, is its
next touch (across batches, in stream order) a read (sampler, copy, LOAD) or a full clear? "dead" stores are the
ceiling for an exact DONT_CARE store; "dead in batch" are the ones a per-batch policy can prove.
Numbers only; no game content."""
import re
import sys
from collections import Counter, defaultdict

PT_HDR = re.compile(r'PT swap=(\d+) b=(\d+) why=(\S+) ent=(\d+) draws=(\d+) bytes=(\d+) res=(\d+)')
PT_P = re.compile(r'PT  P (\S+) (\d+)x(\d+) ls=(\S+) n=(\d+) samp=(\S+) end=(\S+)')
PT_K = re.compile(r'PT  K (\d+)->(\d+) (\d+)x(\d+) why=(\S+)')
PT_X = re.compile(r'PT  X (\d+)')
PT_Z = re.compile(r'PT  Z (\d+)(.*)')
PB = re.compile(r'PB swap=(\d+) (\S+)(.*)')
GE = re.compile(r'GE swap=(\d+) n=(\d+)(.*)')
GE_ENC = re.compile(r' ([RCB]):(.*?):([\d.]+)/([\d.]+):(\d+)(?= [RCB]:|$)')


def parse(path):
    frames = defaultdict(lambda: {'batches': [], 'pb': [], 'ge': None})
    cur = None
    for line in open(path, errors='replace'):
        line = line.rstrip('\n')
        m = PT_HDR.match(line)
        if m:
            s = int(m[1])
            cur = {'swap': s, 'b': int(m[2]), 'why': m[3], 'ent': int(m[4]), 'draws': int(m[5]),
                   'bytes': int(m[6]), 'res': int(m[7]), 'steps': []}
            frames[s]['batches'].append(cur)
            continue
        if line.startswith('PT  ') and cur is not None:
            m = PT_P.match(line)
            if m:
                att = m[1]
                cols, _, dep = att.partition('|d')
                cur['steps'].append(('P', {'cols': cols.split(','), 'depth': dep or None, 'size': f'{m[2]}x{m[3]}',
                                           'ls': m[4], 'n': int(m[5]),
                                           'samp': [] if m[6] == '-' else m[6].split(','), 'end': m[7]}))
                continue
            m = PT_K.match(line)
            if m:
                cur['steps'].append(('K', {'src': m[1], 'dst': m[2], 'size': f'{m[3]}x{m[4]}', 'why': m[5]}))
                continue
            m = PT_X.match(line)
            if m:
                cur['steps'].append(('X', {'id': m[1]}))
                continue
            m = PT_Z.match(line)
            if m:
                cur['steps'].append(('Z', {'id': m[1], 'd': ' d' in m[2], 's': ' s' in m[2]}))
                continue
        m = PB.match(line)
        if m:
            frames[int(m[1])]['pb'].append((m[2], m[3].strip()))
            continue
        m = GE.match(line)
        if m:
            encs = [(e[0], e[1], float(e[2]), float(e[3]), int(e[4])) for e in GE_ENC.findall(m[3])]
            frames[int(m[1])]['ge'] = encs
    return frames


def ls_split(ls):
    """'LSCD|dLSsCS' -> ([('L','S'),('C','D')], ('L','S'), ('C','S'))"""
    col, _, dep = ls.partition('|d')
    cols = [(col[i], col[i + 1]) for i in range(0, len(col), 2)]
    if dep:
        return cols, (dep[0], dep[1]), (dep[3], dep[4])
    return cols, None, None


def attkey(p):
    return ','.join(p['cols']) + ('|d' + p['depth'] if p['depth'] else '') + ' ' + p['size']


def oracle(frames, swaps):
    """Next touch of every stored aspect over the whole traced sequence (stream order)."""
    seq = []  # (swap, batch, step)
    for s in swaps:
        for b in frames[s]['batches']:
            for st in b['steps']:
                seq.append((s, b['b'], st))
    res = Counter()
    for i, (s, b, (kind, p)) in enumerate(seq):
        if kind != 'P':
            continue
        cols, dls, sls = ls_split(p['ls'])
        aspects = [(c, 'c', cols[k][1]) for k, c in enumerate(p['cols'])]
        if p['depth']:
            aspects += [(p['depth'], 'd', dls[1]), (p['depth'], 's', sls[1])]
        for h, a, store in aspects:
            fate, same_batch = 'unknown', False
            for j in range(i + 1, len(seq)):
                s2, b2, (k2, q) = seq[j]
                if k2 == 'P':
                    qcols, qd, qs = ls_split(q['ls'])
                    if a == 'c' and h in q['cols']:
                        fate = 'dead' if qcols[q['cols'].index(h)][0] == 'C' else 'live'
                    elif a in 'ds' and q['depth'] == h:
                        fate = 'dead' if (qd if a == 'd' else qs)[0] == 'C' else 'live'
                    elif h in q['samp']:
                        fate = 'live'
                    elif a == 'c' and q['depth'] == h or a != 'c' and h in q['cols']:
                        fate = 'live'
                elif k2 == 'K':
                    if h in (q['src'], q['dst']):
                        fate = 'live'
                elif k2 == 'X':
                    if q['id'] == h:
                        fate = 'dead' if a == 'c' else 'live'
                elif k2 == 'Z':
                    if q['id'] == h:
                        if (a == 'd' and q['d']) or (a == 's' and q['s']):
                            fate = 'dead'
                        elif a == 'c':
                            fate = 'live'
                if fate != 'unknown':
                    same_batch = (s2, b2) == (s, b)
                    break
            res[(a, fate, 'inbatch' if same_batch else 'cross', store)] += 1
    return res


def main():
    path = sys.argv[1]
    detail = '--frames' in sys.argv
    frames = parse(path)
    swaps = sorted(s for s in frames if frames[s]['batches'])
    if not swaps:
        print('no PT lines')
        return
    spans = []
    for s in swaps:
        if spans and s == spans[-1][-1] + 1:
            spans[-1].append(s)
        else:
            spans.append([s])
    for span in spans:
        n = len(span)
        print(f'== swaps {span[0]}-{span[-1]} ({n} frames), per frame:')
        why = Counter(); passes = Counter(); ends = Counter(); copies = Counter(); clears = Counter()
        pb = Counter(); pbb = Counter(); att_ls = defaultdict(Counter); draws_by_att = Counter()
        splits = Counter()
        nb = 0
        for s in span:
            prev_last = None
            for b in frames[s]['batches']:
                nb += 1
                why[b['why']] += 1
                first = True
                for kind, p in b['steps']:
                    if kind == 'P':
                        k = attkey(p)
                        passes[k] += 1
                        ends[(k, p['end'])] += 1
                        att_ls[k][p['ls']] += 1
                        draws_by_att[k] += p['n']
                        if first and prev_last is not None and prev_last[0] == k and prev_last[1] == 'batch':
                            splits[k] += 1
                        prev_last = (k, p['end'])
                    elif kind == 'K':
                        copies[(p['why'], p['size'])] += 1
                        prev_last = None
                    elif kind in 'XZ':
                        clears[kind] += 1
                        prev_last = None
                    first = False
            for kind, rest in frames[s]['pb']:
                pb[kind] += 1
                m = re.search(r'bytes=(\d+)', rest)
                if m:
                    pbb[kind] += int(m[1])
        print(f'  batches {nb / n:.1f}: ' + ' '.join(f'{k}={v / n:.1f}' for k, v in why.most_common()))
        print('  render passes by attachment set (passes/f, draws/f, ls patterns, end reasons, flush splits/f):')
        for k, v in passes.most_common():
            e = ' '.join(f'{r}={c / n:.1f}' for (kk, r), c in ends.items() if kk == k)
            lsp = ' '.join(f'{ls}x{c / n:.1f}' for ls, c in att_ls[k].most_common(3))
            print(f'    {k}: {v / n:.1f} passes, {draws_by_att[k] / n:.0f} draws | {lsp} | end {e} | split {splits[k] / n:.1f}')
        print('  copies (blit encoders in the stream): ' + (', '.join(f'{w} {sz} {c / n:.1f}' for (w, sz), c in copies.most_common()) or '-'))
        print(f'  standalone clears: X={clears["X"] / n:.1f} Z={clears["Z"] / n:.1f}')
        print('  blits outside the stream: ' + (', '.join(f'{k} {v / n:.1f} ({pbb[k] / n / 1024:.0f} KiB)' for k, v in pb.most_common()) or '-'))
        ge = [frames[s]['ge'] for s in span if frames[s]['ge']]
        if ge:
            kinds = Counter(); ms = Counter()
            for encs in ge:
                for kind, sig, v, f, d in encs:
                    kinds[kind] += 1
                    ms[kind + 'v'] += v
                    ms[kind + 'f'] += f
            g = len(ge)
            print(f'  GE ({g} frames): R {kinds["R"] / g:.1f} enc vtx {ms["Rv"] / g:.2f} frag {ms["Rf"] / g:.2f} ms | '
                  f'B {kinds["B"] / g:.1f} enc {ms["Bv"] / g:.2f} ms | C {kinds["C"] / g:.1f} enc {ms["Cv"] / g:.2f} ms')
        orc = oracle(frames, span)
        print('  store oracle (aspect, next touch, where, current store): ' +
              ', '.join(f'{a}/{f}/{w}/{st}={c / n:.1f}' for (a, f, w, st), c in sorted(orc.items())))
        if detail:
            for s in span:
                print(f'-- swap {s}')
                for b in frames[s]['batches']:
                    print(f"  b{b['b']} why={b['why']} ent={b['ent']} draws={b['draws']} bytes={b['bytes']} res={b['res']}")
                    for kind, p in b['steps']:
                        if kind == 'P':
                            print(f"    P {attkey(p)} ls={p['ls']} n={p['n']} samp={','.join(p['samp']) or '-'} end={p['end']}")
                        elif kind == 'K':
                            print(f"    K {p['src']}->{p['dst']} {p['size']} {p['why']}")
                        else:
                            print(f'    {kind} {p}')
                for kind, rest in frames[s]['pb']:
                    print(f'  PB {kind} {rest}')
                if frames[s]['ge']:
                    print('  GE ' + ' | '.join(f'{k}:{sig}:{v:.2f}/{f:.2f}:{d}' for k, sig, v, f, d in frames[s]['ge']))


if __name__ == '__main__':
    main()

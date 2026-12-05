#!/usr/bin/env python3 -I
"""pmcoverage: make a harvest save that resumes in another map.
Color Splash data00.bin = plain text (<Section / key=value / >) + 8 hex digits
= zlib crc32 of everything before them. The <Pouch block carries the resume point:
  course_name=Fld_XX  map_name=Fld_XX_Room  bero_name=<entrance name | *x,y,z,rot>
  is_world_map=00|01   (01 = resume on the world map)
and <Header courseName=Fld_XX. The save also lists every course/map (<Fld_XX / <Fld_XX_Room).
Works on COPIES only: never point --out at a USER save. Untrusted input: bytes only.

  pm_save_warp.py list  <data00.bin>
  pm_save_warp.py warp  <data00.bin> --map Fld_XX_Room [--bero NAME|*x,y,z,r] [--world-map 0|1] --out <new data00.bin>
  pm_save_warp.py check <data00.bin>
"""
import os, sys, re, zlib

def load(p):
    b = open(p, 'rb').read()
    body, tr = b[:-8], b[-8:].decode('latin1')
    return body, tr, tr.lower() == '%08x' % zlib.crc32(body)

def maps(text):
    out, cur = [], None
    for m in re.finditer(r'^<(Fld_[A-Za-z0-9]+)(_[A-Za-z0-9_]+)?$', text, re.M):
        if m.group(2) is None: cur = m.group(1)
        elif cur and m.group(0)[1:].startswith(cur + '_'): out.append((cur, m.group(0)[1:]))
    return out

def setkey(text, key, val, count=1):
    new, n = re.subn(r'^(' + re.escape(key) + r'=).*$', lambda m: m.group(1) + val, text, count=count, flags=re.M)
    if n != count: raise SystemExit(f'key {key}: {n} hits, expected {count}')
    return new

def main(a):
    cmd, path = a[0], a[1]
    body, tr, ok = load(path)
    text = body.decode('latin1')
    if cmd == 'check':
        print('crc', tr, 'OK' if ok else 'MISMATCH')
        for k in ('courseName', 'course_name', 'map_name', 'bero_name', 'is_world_map', 'last_play_course', 'last_save_course', 'dead_code'):
            m = re.search(r'^' + k + r'=(.*)$', text, re.M); print(f'  {k}={m.group(1) if m else "<none>"}')
        return 0 if ok else 1
    if cmd == 'list':
        for m in dict.fromkeys(m for c, m in maps(text)): print(m)
        return 0
    if cmd == 'warp':
        opt = dict(zip(a[2::2], a[3::2]))
        target = opt['--map']
        known = {m: c for c, m in maps(text)}
        course = known.get(target) or '_'.join(target.split('_')[:2])
        if target not in known: print(f'note: {target} not in the save table (course guessed {course})', file=sys.stderr)
        text = setkey(text, 'courseName', course)
        text = setkey(text, 'course_name', course)
        text = setkey(text, 'map_name', target)
        if '--bero' in opt: text = setkey(text, 'bero_name', opt['--bero'])
        text = setkey(text, 'is_world_map', '%02d' % int(opt.get('--world-map', '0')))
        nb = text.encode('latin1')
        if os.path.abspath(opt['--out']) == os.path.abspath(path): raise SystemExit('refusing to overwrite the input save')
        open(opt['--out'], 'wb').write(nb + ('%08x' % zlib.crc32(nb)).encode())
        print('wrote', opt['--out'], 'map', target, 'course', course)
        return 0
    raise SystemExit(__doc__)

if __name__ == '__main__':
    if len(sys.argv) < 3: raise SystemExit(__doc__)
    sys.exit(main(sys.argv[1:]))

#!/usr/bin/env python3
"""shader_template_convert: a code-free shader template -> our pipeline records + a coverage report.

Input "template": the WWHT0003 file the upstream Wind Waker HD port publishes with its releases
(tools/shadercache/template.bin): magic + zlib(JSON) of `states` (one per shader: program hash, stage, the GPU
register file of a draw that used it, the semantic fetch attribute table of a vertex shader) and `pipelines`
(Metal recipes: three stage keys + target formats, blend words, colour control, target mask, strides; Vulkan
recipes). Integers only, no program bytes. The format and the key derivations were read from the upstream port
(MPL-2.0) and are reimplemented here; no upstream code is included.

What the tool needs besides the template (all LOCAL, game-derived, never committed):
  * a shader corpus of the player's own dump: NW7R from `nwiiu-recompile shader-extract` (struct words + programs),
    or its numbers-only digest (`digest`, no program bytes; enough for map / coverage / measure);
  * our cache dirs (src/ blobs + pipelines2.nwj journals) for coverage and measurements.

Subcommands
  digest   --corpus C.raw --out D.tsv                     numbers-only program digest of a corpus
  map      --template T (--corpus C | --digest D) [--cache DIR]...
                                                          program map: template states -> game binaries -> our units
  coverage --template T (--corpus C | --digest D) --cache DIR... [--out REPORT.md] [--tsv MISSING.tsv]
                                                          which template states / pipelines our list covers
  measure  --template T (--corpus C | --digest D) --cache DIR...
                                                          converted records vs our journals: recall / precision
  convert  --template T --corpus C --out-cache DIR [--skip-cache DIR]...
                                                          converted records as a cache dir (src/ blobs + pipelines2.nwj);
                                                          `nwiiu_pipeline_merge merge` (NWIIU_PROFILE=<title>) turns it
                                                          into a list with ids recomputed from the blobs

Record fields are mirrors of the runtime (named per function); `measure` checks them against real journals.
Only the gate set the mirrors were verified for is supported (cube + 2D array mask, raster state, render-target
formats, MRT active; no MRT_BLEND, ROP_BLEND, PRIM_LINES, ALPHA_FOLD): see GATES.

Safety: every converted record's pipeline hash, streams and src blob are computed from ONE reconstructed
translator input, so a record whose reconstruction is wrong has a pipeline hash no draw computes (a wasted prewarm),
never a pipeline another draw would pick up. Vertex formats outside VERIFIED_VERTEX_FORMATS are not emitted.
"""
import argparse
import collections
import json
import os
import re
import struct
import sys
import zlib

M64 = 0xFFFFFFFFFFFFFFFF
FNV_BASIS, FNV_PRIME = 0xCBF29CE484222325, 0x100000001B3

# ================================================================ the template (upstream format, reimplemented)
TEMPLATE_MAGIC = b'WWHT0003'
TEMPLATE_MAX_JSON = 1 << 30


def load_template(path):
    data = open(path, 'rb').read()
    if data[:8] != TEMPLATE_MAGIC:
        raise ValueError('%s: not a WWHT0003 shader template (sealed or another format?)' % path)
    dec = zlib.decompressobj()
    raw = dec.decompress(data[8:], TEMPLATE_MAX_JSON + 1)
    if len(raw) > TEMPLATE_MAX_JSON or not dec.eof:
        raise ValueError('%s: template JSON too large or truncated' % path)
    doc = json.loads(raw)
    if not isinstance(doc, dict) or doc.get('version') != 3 or not isinstance(doc.get('states'), list) \
            or not isinstance(doc.get('pipelines'), list):
        raise ValueError('%s: unsupported template layout' % path)
    for s in doc['states']:
        if type(s.get('hash')) is not int or s.get('vertex') not in (0, 1, True, False) \
                or not isinstance(s.get('registers'), list):
            raise ValueError('%s: malformed state' % path)
    return doc


def their_program_hash(code):
    """The template's program hash: FNV-1a over little-endian 64-bit words (last one zero padded), xor length."""
    n = len(code)
    h = FNV_BASIS
    whole = n // 8
    for (w,) in struct.iter_unpack('<Q', code[:whole * 8]):
        h = ((h ^ w) * FNV_PRIME) & M64
    if n % 8:
        h = ((h ^ int.from_bytes(code[whole * 8:], 'little')) * FNV_PRIME) & M64
    return h ^ n


def their_hash_bytes(data, h=0x9E3779B97F4A7C15):
    """The 64-bit mixer their Metal keys use: 8-byte little-endian words, bytewise tail, final xor-shift."""
    whole = len(data) // 8
    for (w,) in struct.iter_unpack('<Q', data[:whole * 8]):
        h = ((h ^ w) * 0xFF51AFD7ED558CCD) & M64
        h ^= h >> 32
    for b in data[whole * 8:]:
        h = ((h ^ b) * FNV_PRIME) & M64
    return h ^ (h >> 29)


# Latte register file indices (register byte address / 4), the numbering the template uses.
R_VTX_SEMANTIC0, R_VS_OUT_ID0, R_VS_OUT_CONFIG, R_CL_VS_OUT = 0xA0E0, 0xA185, 0xA1B1, 0xA207
R_PS_IN_CONTROL0, R_PS_INPUT_CNTL0 = 0xA1B3, 0xA191
R_SQ_CONFIG, R_CB_SHADER_MASK, R_CB_SHADER_CONTROL, R_DB_SHADER_CONTROL, R_SPI_INPUT_Z = \
    0x2300, 0xA08F, 0xA1E8, 0xA203, 0xA1B6
R_ALPHA_TEST, R_CL_VTE, R_CL_CLIP, R_CB_COLOR_CONTROL, R_CB_TARGET_MASK = 0xA104, 0xA206, 0xA204, 0xA202, 0xA08E
R_CB_COLOR0_BASE, R_CB_COLOR0_INFO, R_CB_BLEND0 = 0xA010, 0xA028, 0xA1E0
R_DB_DEPTH_CONTROL, R_DB_DEPTH_BASE, R_DB_STENCILREFMASK, R_PA_SU_SC_MODE = 0xA200, 0xA003, 0xA10C, 0xA205
R_TEX_PS, R_TEX_VS, R_SAMPLER0, R_VTX_ATTR0 = 0xE000, 0xE460, 0xF000, 0xE8C0


def stage_key_words(r, vertex):
    """The stage state their Metal recipes key a shader by (their `stage_words`)."""
    g = r.get
    w = [g(R_VTX_SEMANTIC0 + i, 0) for i in range(32)] + [g(R_VS_OUT_ID0 + i, 0) for i in range(10)]
    w += [g(R_VS_OUT_CONFIG, 0), g(R_CL_VS_OUT, 0)]
    w += [g(R_PS_IN_CONTROL0 + i, 0) for i in range(2)] + [g(R_PS_INPUT_CNTL0 + i, 0) for i in range(32)]
    w += [g(a, 0) for a in (R_SQ_CONFIG, R_CB_SHADER_MASK, R_CB_SHADER_CONTROL, R_DB_SHADER_CONTROL, R_SPI_INPUT_Z,
                            R_ALPHA_TEST, R_CL_VTE, R_CL_CLIP, R_CB_COLOR_CONTROL, R_CB_TARGET_MASK)]
    w += [g(R_CB_COLOR0_INFO + i, 0) for i in range(8)]
    bases = [g(R_CB_COLOR0_BASE + i, 0) & ~0xFF for i in range(8)]
    w += [1 if b else 0 for b in bases]
    w.append(g(R_DB_DEPTH_CONTROL, 0) & 0x83)
    tex = R_TEX_VS if vertex else R_TEX_PS
    for t in range(18):
        t0 = tex + t * 7
        w.append((g(t0, 0) & 7) | (g(t0 + 4, 0) & 0x300))
        w.append(g(t0 + 1, 0) & 0x3F00000)
        base = (g(t0 + 2, 0) << 8) & 0xFFFFFFFF
        w.append(next((1 + i for i in range(8) if base and base == bases[i]), 0))
    w += [g(R_SAMPLER0 + i * 3, 0) & 0xF8000000 for i in range(54)]
    return w


def stride_fold(r, h):
    for b in range(16):
        h = ((h ^ ((r.get(R_VTX_ATTR0 + b * 7 + 2, 0) >> 11) & 0xFFFF)) * 1099511628211) & M64
    return h


def their_stage_key(state, regs, program_hash_bytes):
    vertex = bool(state['vertex'])
    words = stage_key_words(regs, vertex)
    key = their_hash_bytes(struct.pack('<%dI' % len(words), *[x & 0xFFFFFFFF for x in words]),
                           program_hash_bytes ^ (0x1111 if vertex else 0x2222))
    if vertex:
        key ^= (stride_fold(regs, state['fetch']['metal_hash']) * 31) & M64
    return key


# ================================================================ our GX2InitFetchShaderEx (gx2_runtime.cpp init_fetch_shader)
GX2_ATTRIB_BITS = (8, 8, 16, 16, 16, 32, 32, 32, 32, 32, 32, 32, 64, 64, 64, 64, 96, 96, 128, 128)
GX2_ATTRIB_DATA = (1, 2, 5, 6, 7, 13, 14, 15, 16, 22, 26, 25, 29, 30, 31, 32, 47, 48, 34, 35)  # 0x0B -> 25 (FMT_2_10_10_10)
# the template's index -> data format table (their GX2 path; the same since our 0x0B fix)
TEMPLATE_ATTRIB_DATA = (1, 2, 5, 6, 7, 13, 14, 15, 16, 22, 26, 25, 29, 30, 31, 32, 47, 48, 34, 35)
DATA_BITS = {1: 8, 2: 8, 5: 16, 6: 16, 7: 16, 13: 32, 14: 32, 15: 32, 16: 32, 22: 32, 25: 32, 26: 32, 27: 32,
             29: 64, 30: 64, 31: 64, 32: 64, 47: 96, 48: 96, 34: 128, 35: 128}


def _gx2_format_endian(fmt):
    f = fmt & 0x1F
    return 0 if f in (0, 1, 4, 10) else 1 if f in (2, 3, 7, 8, 14, 15) else 2


def fetch_program(attribs):
    """Fetch microcode as our GX2InitFetchShaderEx lays it out (NoTessellation; little-endian words).
    attribs: dicts location, buffer, offset, format (GX2AttribFormat), type, divisor, mask, endian and optionally
    data_format (a game-built fetch shader's own SQ data format; default = our table for `format`)."""
    n = len(attribs)
    cf_count = (n + 15) // 16 + 1
    fetch_offset = (cf_count * 8 + 15) & ~15
    words = [0] * ((16 * n + fetch_offset) // 4)
    divisors, nd, at = [0, 0], 0, fetch_offset // 4
    for a in attribs:
        if a['buffer'] == 16:
            continue
        fmt = a['format']
        df = a.get('data_format', GX2_ATTRIB_DATA[fmt & 0x1F])
        w0 = 1 | ((a['buffer'] + 0xA0) & 0xFF) << 8
        if a['type'] != 0:
            d, sel = a['divisor'], 0
            if d == 1:
                sel = 3
            elif nd >= 1 and d == divisors[0]:
                sel = 1
            elif nd >= 2 and d == divisors[1]:
                sel = 2
            elif nd < 2:
                divisors[nd] = d
                sel = 1 if nd == 0 else 2
                nd += 1
            w0 |= 1 << 5 | sel << 24
        w0 |= ((DATA_BITS[df] // 8 - 1) & 0x3F) << 26
        m = a['mask']
        w1 = (a['location'] & 0x7F) | ((m >> 24) & 7) << 9 | ((m >> 16) & 7) << 12 | ((m >> 8) & 7) << 15 | (m & 7) << 18
        w1 |= (df & 0x3F) << 22 | (2 if fmt & 0x800 else 1 if fmt & 0x100 else 0) << 28 | (1 if fmt & 0x200 else 0) << 30
        endian = _gx2_format_endian(fmt) if a['endian'] == 3 else a['endian'] & 3
        w2 = (a['offset'] & 0xFFFF) | endian << 16 | 1 << 19
        words[at:at + 4] = [w0 & 0xFFFFFFFF, w1, w2, 0]
        at += 4
    cw = 0
    for i in range(cf_count - 1):
        if n == 0:
            break
        fetches = 16 if n >= (i + 1) * 16 else n % 16
        w1 = ((fetches - 1) & 7) << 10 | (((fetches - 1) >> 3) & 1) << 19 | 3 << 23
        words[cw:cw + 2] = [(fetch_offset + 256 * i) // 8, w1]
        cw += 2
    words[cw:cw + 2] = [0, 0x14 << 23 | 1 << 31]
    return struct.pack('<%dI' % len(words), *words)


def fetch_from_template(fetch):
    """Our fetch program for a template vertex state. Game-built fetch shaders ('compact' 0) keep their own data
    format (byte-exact, checkable against the template's hash); GX2InitFetchShaderEx ones ('compact' 1) are what
    OUR encoder emits for the same attribute streams."""
    attribs = []
    for a in fetch['attributes']:
        idx = TEMPLATE_ATTRIB_DATA.index(a['format'])
        fmt = idx | (0x800 if a['numeric'] == 2 else 0x100 if a['numeric'] == 1 else 0) | (0x200 if a['signed'] else 0)
        e = {'location': a['semantic'], 'buffer': a['buffer'], 'offset': a['offset'], 'format': fmt,
             'type': a['fetch_type'], 'divisor': a['divisor'] if a['fetch_type'] else 0,
             'mask': a['x'] << 24 | a['y'] << 16 | a['z'] << 8 | a['w'], 'endian': a['endian']}
        if not fetch['compact']:
            e['data_format'] = a['format']
        attribs.append(e)
    return fetch_program(attribs)


# ================================================================ our formats
SRC_MAGIC, CUBE_MAGIC, JR2_MAGIC, PSF_TAG = 0x43535357, 0x4D435357, 0x324A574E, 0x31465350
FORMAT_VERSION = 1


def fnv64(data, h=0xCBF29CE484222325):
    for b in data:
        h = ((h ^ b) * FNV_PRIME) & M64
    return h


def _wrap(magic, key, payload):
    lo, hi = key
    return struct.pack('<IIQQQQ', magic, FORMAT_VERSION, lo, hi, len(payload), fnv64(payload)) + payload


def _unwrap(magic, data):
    if len(data) < 40:
        return None
    m, ver, lo, hi, size, csum = struct.unpack_from('<IIQQQQ', data, 0)
    payload = data[40:]
    if m != magic or ver != FORMAT_VERSION or size != len(payload) or fnv64(payload) != csum:
        return None
    return (lo, hi), payload


def key_hex(key):
    return '%016x%016x' % (key[1], key[0])


def src_payload(src):
    out = b''
    for name, fmt in (('vs_regs', 'I'), ('ps_regs', 'I')):
        v = src[name]
        out += struct.pack('<I%d%s' % (len(v), fmt), len(v), *v)
    for name in ('vs_program', 'ps_program', 'fetch_program'):
        out += struct.pack('<I', len(src[name])) + src[name]
    return out


def parse_src_payload(p):
    pos, out = 0, {}
    for name in ('vs_regs', 'ps_regs'):
        (n,) = struct.unpack_from('<I', p, pos)
        out[name] = list(struct.unpack_from('<%dI' % n, p, pos + 4))
        pos += 4 + 4 * n
    for name in ('vs_program', 'ps_program', 'fetch_program'):
        (n,) = struct.unpack_from('<I', p, pos)
        out[name] = bytes(p[pos + 4:pos + 4 + n])
        pos += 4 + n
    return out if pos == len(p) else None


def read_src_dir(cache):
    """key hex -> src dict (+ 'cube': mask or None) of a cache dir's src/ blobs."""
    out, d = {}, os.path.join(cache, 'src')
    if not os.path.isdir(d):
        return out
    for name in sorted(os.listdir(d)):
        if not name.endswith('.nwsrc'):
            continue
        u = _unwrap(SRC_MAGIC, open(os.path.join(d, name), 'rb').read())
        s = parse_src_payload(u[1]) if u else None
        if s is None:
            continue
        cube = None
        try:
            c = _unwrap(CUBE_MAGIC, open(os.path.join(d, name[:-6] + '.nwcm'), 'rb').read())
            if c and len(c[1]) == 4:
                cube = struct.unpack('<I', c[1])[0]
        except OSError:
            pass
        s['cube'] = cube
        out[name[:-6]] = s
    return out


def record_payload(r):
    """serialize_record_ext (shader_cache.cpp)."""
    out = struct.pack('<QQQII', r['key'][0], r['key'][1], r['pipeline_hash'], r['blend'], len(r['streams']))
    for s in r['streams']:
        out += struct.pack('<III', *s)
    vs, ps = r.get('vs_id', (0, 0)), r.get('ps_id', (0, 0))
    out += struct.pack('<QQQQQQ', r['format_pack'], r['raster_key'], vs[0], vs[1], ps[0], ps[1])
    out += struct.pack('<8I', r['mrt_masks'], *r['mrt_blend'])
    if r.get('ps_full', (0, 0)) != (0, 0):
        out += struct.pack('<IQQI', PSF_TAG, r['ps_full'][0], r['ps_full'][1], r.get('ps_cube', 0))
    return out


def parse_record_payload(p):
    lo, hi, ph, blend, n = struct.unpack_from('<QQQII', p, 0)
    pos = 32
    streams = [struct.unpack_from('<III', p, pos + 12 * i) for i in range(n)]
    pos += 12 * n
    t = p[pos:]
    r = {'key': (lo, hi), 'pipeline_hash': ph, 'blend': blend, 'streams': streams, 'format_pack': 0,
         'raster_key': 0, 'mrt_masks': 0, 'mrt_blend': [0] * 7}
    if len(t) >= 48:
        fp, rk, vlo, vhi, plo, phi = struct.unpack_from('<6Q', t, 0)
        r.update(format_pack=fp, raster_key=rk, vs_id=(vlo, vhi), ps_id=(plo, phi))
    if len(t) >= 80:
        v = struct.unpack_from('<8I', t, 48)
        r['mrt_masks'], r['mrt_blend'] = v[0], list(v[1:])
    if len(t) >= 104 and struct.unpack_from('<I', t, 80)[0] == PSF_TAG:
        flo, fhi, cube = struct.unpack_from('<QQI', t, 84)
        r['ps_full'], r['ps_cube'] = (flo, fhi), cube
    return r


def read_journal(cache):
    path = os.path.join(cache, 'pipelines2.nwj')
    out = []
    if not os.path.exists(path):
        return out
    b = open(path, 'rb').read()
    pos = 0
    while pos + 16 <= len(b):
        magic, n = struct.unpack_from('<II', b, pos)
        if magic == JR2_MAGIC and pos + 16 + n <= len(b):
            payload = b[pos + 8:pos + 8 + n]
            if struct.unpack_from('<Q', b, pos + 8 + n)[0] == fnv64(payload):
                out.append(parse_record_payload(payload))
                pos += 16 + n
                continue
        pos += 1
    return out


def journal_bytes(records):
    out = b''
    for r in records:
        p = record_payload(r)
        out += struct.pack('<II', JR2_MAGIC, len(p)) + p + struct.pack('<Q', fnv64(p))
    return out


def identity(r):
    """plist::record_identity fields: everything a list dedupes on (not the key, not the ids)."""
    return (r['pipeline_hash'], r['blend'], tuple(tuple(s) for s in r['streams']), r['format_pack'], r['raster_key'],
            r['mrt_masks'], tuple(r['mrt_blend']))


# ---------------------------------------------------------------- NW7R corpus (nWiiURecomp shader_corpus.cpp)
def read_corpus(path):
    """yield (stage 'VS'|'PS', struct words, program bytes, origin) for every corpus record."""
    b = open(path, 'rb').read()
    magic, version, count = struct.unpack_from('<III', b, 0)
    if magic != 0x4E573752 or version != 1:
        raise ValueError('%s: not an NW7R v1 corpus' % path)
    pos = 12

    def blob():
        nonlocal pos
        (n,) = struct.unpack_from('<I', b, pos)
        v = b[pos + 4:pos + 4 + n]
        pos += 4 + n
        return v

    for _ in range(count):
        stage = b[pos]
        pos += 1
        regs, program, origin = blob(), blob(), blob().decode('utf-8', 'replace')
        for _t in range(4):
            (n,) = struct.unpack_from('<I', b, pos)
            pos += 4
            for _e in range(n):
                blob()
                pos += 16
        if stage in (0, 2):
            yield ('VS' if stage == 0 else 'PS', list(struct.unpack('>%dI' % (len(regs) // 4), regs)), bytes(program),
                   origin)


class Programs:
    """(stage, their program hash) -> list of {words, program (corpus only), comp, hb, origins, n}."""

    def __init__(self):
        self.by = collections.defaultdict(list)

    @staticmethod
    def from_corpus(path):
        p = Programs()
        seen = {}
        for stage, words, program, origin in read_corpus(path):
            k = (stage, tuple(words), program)
            e = seen.get(k)
            if e is None:
                e = seen[k] = {'words': words, 'program': program, 'comp': component(words, program),
                               'hb': their_hash_bytes(program), 'origins': [], 'n': 0}
                p.by[(stage, their_program_hash(program))].append(e)
            e['n'] += 1
            if len(e['origins']) < 24:
                e['origins'].append(origin)
        return p

    @staticmethod
    def from_digest(path):
        p = Programs()
        for line in open(path):
            f = line.rstrip('\n').split('\t')
            if len(f) != 8:
                continue
            p.by[(f[0], int(f[1], 16))].append({'hb': int(f[2], 16), 'comp': int(f[3], 16), 'program': None,
                                                'size': int(f[4]), 'n': int(f[5]), 'origins': f[6].split(';'),
                                                'words': [int(x, 16) for x in f[7].split(',')]})
        return p

    def write_digest(self, path):
        with open(path, 'w') as out:
            for (stage, h), entries in sorted(self.by.items()):
                for e in entries:
                    out.write('%s\t%016x\t%016x\t%016x\t%d\t%d\t%s\t%s\n' % (
                        stage, h, e['hb'], e['comp'], len(e['program']), e['n'],
                        ';'.join(o.replace('\t', ' ').replace(';', ',') for o in e['origins']),
                        ','.join('%x' % w for w in e['words'])))

    def get(self, stage, h):
        """the binary of a program hash; None when absent or ambiguous (two struct-word variants)."""
        e = self.by.get((stage, h), [])
        return e[0] if len(e) == 1 else None


# ================================================================ record field mirrors (our runtime)
def component(words, program):
    """gx2_draw_prep.h shader_component_hash: FNV over struct words, size, big-endian program words."""
    h = 1469598103934665603
    for v in words:
        h = ((h ^ v) * 1099511628211) & M64
    h = ((h ^ len(program)) * 1099511628211) & M64
    n = min(len(program), 0x10000) // 4
    for (v,) in struct.iter_unpack('>I', program[:n * 4]):
        h = ((h ^ v) * 1099511628211) & M64
    return h


def _mix64(h, v):
    h ^= (v + 0x9E3779B97F4A7C15 + ((h << 6) & M64) + (h >> 2)) & M64
    h = (h * 0xFF51AFD7ED558CCD) & M64
    return h ^ (h >> 32)


def pipeline_hash(vs_comp, ps_comp, fs_comp, cube):
    """combine_shader_hashes + the cube mix of SplashRenderer::shader_content_hash (shader memo form)."""
    h = 0x9AE16A3B2F90404F
    for c in (vs_comp, ps_comp, fs_comp):
        h = _mix64(h, c)
    return h if cube == 0 else ((h ^ cube) * 1099511628211) & M64


def vertex_inputs(fetch, vs_words):
    """latte_shader.cpp parse_fetch + latte_vertex_inputs (first VTX_TC clause, semantic filter). None = refused."""
    if len(fetch) < 16:
        return None
    w = struct.unpack('<%dI' % (len(fetch) // 4), fetch)
    address, cf = w[0], w[1]
    if address == 0 and (cf >> 23) & 0x7F == 0x14:
        return []
    if (cf >> 23) & 0x7F != 3:
        return None
    out = []
    for i in range(((cf >> 10) & 7) + (((cf >> 19) & 1) << 3) + 1):
        o = address * 2 + i * 4
        if o + 2 >= len(w) or w[o] & 0x1F != 1 or (w[o] >> 8) & 0xFF < 0xA0:
            return None
        w1 = w[o + 1]
        out.append({'semantic': w1 & 0xFF, 'data_format': (w1 >> 22) & 0x3F})
    if len(vs_words) > 17:
        sems = {s & 0xFF for s in vs_words[17:17 + min(vs_words[16], 32, len(vs_words) - 17)]}
        out = [i for i in out if i['semantic'] in sems]
    return out


# SplashRenderer draw path: narrow formats -> FLOAT4, wide float formats by component count; others = CPU fallback.
SDL_FLOAT, SDL_FLOAT2, SDL_FLOAT3, SDL_FLOAT4 = 9, 10, 11, 12
NARROW_FORMATS = {1, 25, 32, 16, 26, 7, 15, 31}
WIDE_FORMATS = {13: (SDL_FLOAT, 1), 14: (SDL_FLOAT, 1), 29: (SDL_FLOAT2, 2), 30: (SDL_FLOAT2, 2),
                47: (SDL_FLOAT3, 3), 48: (SDL_FLOAT3, 3), 34: (SDL_FLOAT4, 4), 35: (SDL_FLOAT4, 4)}
# vertex data formats whose streams `measure` matched against real journals (WWHD 12-08: 3271 / 3271 records)
VERIFIED_VERTEX_FORMATS = {7, 13, 14, 15, 25, 26, 29, 30, 32, 34, 35, 47, 48}


def streams_of(inputs):
    out = []
    for i in inputs:
        df = i['data_format']
        if df not in VERIFIED_VERTEX_FORMATS:
            return None
        fmt, n = (SDL_FLOAT4, 4) if df in NARROW_FORMATS else WIDE_FORMATS[df]
        out.append((i['semantic'], fmt, n * 4))
    return out


# gx2_format.h gx2_color_format_info: GX2 surface format -> HostFormat enum index (0 = rgba8 / fallback)
HOST_FORMAT = {0x001: 2, 0x007: 3, 0x005: 4, 0x00F: 5, 0x01F: 6, 0x019: 14, 0x01B: 14, 0x01A: 0, 0x031: 15,
               0x032: 17, 0x033: 19, 0x034: 21, 0x035: 22, 0x201: 26, 0x207: 27, 0x21A: 25, 0x41A: 1, 0x431: 16,
               0x432: 18, 0x433: 20, 0x806: 7, 0x810: 8, 0x80E: 10, 0x81E: 11, 0x816: 13, 0x818: 13, 0x81F: 9,
               0x820: 9, 0x823: 12}
CB_NUMBER_TYPE = {0: 0x000, 1: 0x200, 4: 0x100, 5: 0x300, 6: 0x400, 7: 0x800}  # CB_COLOR_INFO NUMBER_TYPE -> GX2


def host_format_pack(formats):
    pack = 0
    for i, f in enumerate(formats):
        pack |= f << (i * 5)
    return pack | (len(formats) << 56 if len(formats) > 1 else 0)


def raster_word(r, color_mask_nibble, depth_bound):
    """gx2_raster_state.h decode_raster_state + pack_raster_key, from the registers GX2SetDepthStencilControl /
    GX2SetStencilMask / GX2SetPolygonControl write. None = both faces culled (the renderer draws nothing)."""
    dc, srm, su = r.get(R_DB_DEPTH_CONTROL, 0), r.get(R_DB_STENCILREFMASK, 0), r.get(R_PA_SU_SC_MODE, 0)
    zt, stencil = (dc >> 1) & 1, dc & 1
    zw = zt and (dc >> 2) & 1
    zf = (dc >> 4) & 7 if zt else 7
    front = ((dc >> 8) & 7, (dc >> 14) & 7, (dc >> 17) & 7, (dc >> 11) & 7)  # func, pass, zfail, fail
    back = ((dc >> 20) & 7, (dc >> 26) & 7, (dc >> 29) & 7, (dc >> 23) & 7) if (dc >> 7) & 1 else front
    cmask, wmask = (srm >> 8) & 0xFF, (srm >> 16) & 0xFF
    if not stencil:
        front = back = (7, 0, 0, 0)
        cmask, wmask = 0xFF, 0
    front_cw, cull_front, cull_back = (su >> 2) & 1, su & 1, (su >> 1) & 1
    if cull_front and cull_back:
        return None
    cull = 1 if cull_front else 2 if cull_back else 0
    has_depth = depth_bound and (zt or stencil)
    if not has_depth:
        zt = zw = stencil = 0
        zf = 7
        front = back = (7, 0, 0, 0)
        cmask, wmask = 0xFF, 0
    k = 1 << 63 | int(has_depth) | zt << 1 | int(bool(zw)) << 2 | zf << 3 | stencil << 6
    for face, sh in ((front, 7), (back, 19)):
        k |= face[0] << sh | face[1] << (sh + 3) | face[2] << (sh + 6) | face[3] << (sh + 9)
    return k | cull << 31 | front_cw << 33 | (color_mask_nibble & 0xF) << 34 | cmask << 40 | wmask << 48


GATES = {'cube': True, 'tex_array': True, 'raster_state': True, 'rt_formats': True, 'mrt_active': True}


def draw_fields(r, recipe=None):
    """The pipeline-key words of a draw whose register file is `r` (a template state's snapshot), optionally with
    a Metal recipe's colour state: blend word, format pack, raster word, MRT masks, cube mask candidates."""
    g = lambda a: r.get(a, 0)
    cc = recipe['color_control'] if recipe else g(R_CB_COLOR_CONTROL)
    blend0 = recipe['blend'][0] if recipe else g(R_CB_BLEND0)
    tm = recipe['target_mask'] if recipe else g(R_CB_TARGET_MASK)
    if recipe:
        fmts, depth_bound = list(recipe['formats'][:8]), recipe['formats'][8] != 0
    else:
        fmts = [(((g(R_CB_COLOR0_INFO + i) >> 2) & 0x3F) | CB_NUMBER_TYPE.get((g(R_CB_COLOR0_INFO + i) >> 12) & 7, 0))
                if g(R_CB_COLOR0_BASE + i) else 0 for i in range(8)]
        depth_bound = g(R_DB_DEPTH_BASE) != 0
    shader_mask = g(R_CB_SHADER_MASK)
    active = 0
    for i in range(8):  # gx2_mrt.h active_color_mask: bound, exported, target nibble set
        if fmts[i] and (shader_mask >> (4 * i)) & 0xF and (tm >> (4 * i)) & 0xF:
            active |= 1 << i
    count = max([i for i in range(8) if (active >> i) & 1], default=0) + 1
    mrt_masks = 0x80000000  # pack_mrt_write_masks of plan_mrt
    for i in range(1, count):
        if (active >> i) & 1:
            mrt_masks |= ((tm >> (4 * i)) & 0xF) << (4 * (i - 1))
    rk = raster_word(r, tm & 0xF, depth_bound)
    if rk is None:
        return None
    if not active & 1:
        rk &= ~(0xF << 34)
    host = [HOST_FORMAT.get(fmts[i] & 0xFFF, 0) for i in range(count)]
    cube, optional = 0, []
    for t in range(18):  # latte_layer_mask over the pixel texture dims
        dim = g(R_TEX_PS + t * 7) & 7
        if GATES['cube'] and dim == 3 and t < (16 if GATES['tex_array'] else 32):
            cube |= 1 << t
        elif GATES['tex_array'] and dim == 5 and t < 16:
            optional.append(1 << (16 + t))  # layered unless GPU-written (then flat): both are emitted
    cubes = [cube]
    for bit in optional[:3]:
        cubes += [c | bit for c in cubes]
    blend = (0x80000000 | (blend0 & 0x3FFFFFFF)) if (cc >> 8) & 1 else 0
    return {'blend': blend, 'format_pack': 0 if host == [0] else host_format_pack(host), 'raster_key': rk,
            'mrt_masks': mrt_masks, 'mrt_blend': [0] * 7, 'cubes': cubes}


# ================================================================ conversion
class Converter:
    def __init__(self, doc, programs):
        self.doc, self.programs = doc, programs
        self.states = doc['states']
        self.regs = [{a: v for a, v in s['registers']} for s in self.states]
        self.bin = [programs.get('VS' if s['vertex'] else 'PS', s['hash']) for s in self.states]
        self.fetch = {}
        self.fetch_exact = collections.Counter()
        keys = collections.defaultdict(list)
        for i, s in enumerate(self.states):
            if self.bin[i] is None:
                continue
            if s['vertex']:
                self.fetch[i] = fetch_from_template(s['fetch'])
                if not s['fetch']['compact']:
                    self.fetch_exact[their_hash_bytes(self.fetch[i]) == s['fetch']['hash']] += 1
            keys[their_stage_key(s, self.regs[i], self.bin[i]['hb'])].append(i)
        self.recipes = collections.defaultdict(list)
        self.recipe_count = collections.Counter()
        for p in doc['pipelines']:
            if p.get('backend') != 'metal':
                self.recipe_count[p.get('backend', '?')] += 1
                continue
            hits = [(v, q) for v in keys.get(p['shader_hashes'][0], []) for q in keys.get(p['shader_hashes'][1], [])
                    if self.states[v]['vertex'] and not self.states[q]['vertex']]
            for h in hits:
                self.recipes[h].append(p)
            self.recipe_count['metal linked' if hits else 'metal unlinked'] += 1
        # pairs: Metal recipes, plus a VS and a PS state with the identical register snapshot (same first draw)
        self.pairs = collections.defaultdict(set)
        for h in self.recipes:
            self.pairs[h].add('recipe')
        snap = collections.defaultdict(list)
        for i in self.fetch:
            snap[tuple(sorted(self.regs[i].items()))].append(i)
        for q, s in enumerate(self.states):
            if not s['vertex'] and self.bin[q] is not None:
                for v in snap.get(tuple(sorted(self.regs[q].items())), []):
                    self.pairs[(v, q)].add('snapshot')

    def vs_unit(self, v):
        return (self.states[v]['hash'], self.fetch[v])

    def records(self, recipe_variants=False):
        """identity -> record (+ 'why': set of (field source, pair evidence...)). Fields come from the PS state's
        register snapshot; recipe_variants adds one record per Metal recipe colour state (measured on WWHD 12-08:
        no recall gain, precision 87 -> 72 %, so off by default)."""
        out = {}
        for (v, q), why in sorted(self.pairs.items()):
            dv, dq, fs = self.bin[v], self.bin[q], self.fetch[v]
            ins = vertex_inputs(fs, dv['words'])
            streams = streams_of(ins) if ins is not None else None
            if streams is None:
                continue
            fs_comp = component([], fs)
            variants = [('ps-state', draw_fields(self.regs[q]))]
            if recipe_variants:
                variants += [('recipe', draw_fields(self.regs[q], p)) for p in self.recipes.get((v, q), [])]
            for tag, f in variants:
                if f is None:
                    continue
                for cube in f['cubes']:
                    r = {'pipeline_hash': pipeline_hash(dv['comp'], dq['comp'], fs_comp, cube), 'blend': f['blend'],
                         'streams': streams, 'format_pack': f['format_pack'], 'raster_key': f['raster_key'],
                         'mrt_masks': f['mrt_masks'], 'mrt_blend': f['mrt_blend'], 'cube': cube, 'vs': v, 'ps': q}
                    e = out.setdefault(identity(r), r)
                    e.setdefault('why', set()).add((tag,) + tuple(sorted(why)))
        return out

    def src_of(self, r):
        dv, dq = self.bin[r['vs']], self.bin[r['ps']]
        if dv['program'] is None or dq['program'] is None:
            raise ValueError('convert needs the corpus (program bytes), not the digest')
        return {'vs_regs': dv['words'], 'ps_regs': dq['words'], 'vs_program': dv['program'],
                'ps_program': dq['program'], 'fetch_program': self.fetch[r['vs']]}


# ================================================================ our harvested list
def our_units(caches):
    """records of our cache dirs with their translator input: list of (record, src) (records without a src blob
    are counted only)."""
    out, no_src = [], 0
    for cache in caches:
        src = read_src_dir(cache)
        for r in read_journal(cache):
            s = src.get(key_hex(r['key']))
            if s is None:
                no_src += 1
                continue
            out.append((r, s))
    return out, no_src


def area_of(origins):
    """area labels of a program from its corpus origins: stage names (archives <stage>_Room<n> / <stage>_Stage),
    else actor objects (Common/Object/<name>, packed <name>.szs), else the engine archive."""
    stages, objects, other = set(), set(), set()
    for o in origins:
        outer = o.split('|')[0].split('#')[0]
        parts = outer.split('/')
        leaf = parts[-1]
        m = re.match(r'(.+?)_(Room\d+|Stage)\.szs$', leaf)
        if m:
            stages.add(m.group(1))
        elif leaf.endswith('.szs'):
            objects.add('obj:' + leaf[:-4])
        else:
            other.add('engine:' + leaf)
    if stages:
        return sorted(stages)
    return sorted(objects) or sorted(other) or ['?']


def area_group(areas, family):
    """one harvest-target label: up to three named areas, else 'shared <kind>: <family>'."""
    if len(areas) <= 3:
        return ', '.join(areas)
    kind = 'objects' if areas[0].startswith('obj:') else 'engine' if areas[0].startswith('engine:') else 'stages'
    return 'shared %s (%d): %s' % (kind, len(areas), family)


def family_of(origins):
    names = sorted({o.split('|')[-1].split('#')[0].split('/')[-1] for o in origins})
    return names[0] if names else '?'


# ================================================================ commands
def _programs(args):
    if getattr(args, 'corpus', None):
        return Programs.from_corpus(args.corpus)
    return Programs.from_digest(args.digest)


def cmd_digest(args):
    p = Programs.from_corpus(args.corpus)
    p.write_digest(args.out)
    print('digest: %d programs (%d rows) -> %s' % (len(p.by), sum(len(v) for v in p.by.values()), args.out))
    return 0


def cmd_map(args):
    doc = load_template(args.template)
    progs = _programs(args)
    st = doc['states']
    res = collections.Counter()
    for s in st:
        k = ('VS' if s['vertex'] else 'PS', s['hash'])
        n = len(progs.by.get(k, []))
        res[(k[0], 'resolved' if n == 1 else 'ambiguous' if n > 1 else 'missing')] += 1
    dist = {(('VS' if s['vertex'] else 'PS'), s['hash']) for s in st}
    print('template: %d states (%d VS / %d PS), %d distinct programs; pipelines %d' % (
        len(st), sum(1 for s in st if s['vertex']), sum(1 for s in st if not s['vertex']), len(dist),
        len(doc['pipelines'])))
    for k in sorted(res):
        print('  states %s %s: %d' % (k[0], k[1], res[k]))
    print('  distinct programs resolved: %d / %d' % (sum(1 for k in dist if progs.get(*k)), len(dist)))
    conv = Converter(doc, progs)
    print('  game-built fetch shaders rebuilt byte-exact: %d / %d' % (conv.fetch_exact[True], sum(conv.fetch_exact.values())))
    print('  recipes: %s; linked state pairs %d (+%d snapshot-only)' % (
        dict(conv.recipe_count), len(conv.recipes), sum(1 for w in conv.pairs.values() if w == {'snapshot'})))
    if args.cache:
        units, no_src = our_units(args.cache)
        ours = collections.Counter()
        tv = {(s['hash']) for s in st if s['vertex']}
        tp = {(s['hash']) for s in st if not s['vertex']}
        for r, s in units:
            vh, ph = their_program_hash(s['vs_program']), their_program_hash(s['ps_program'])
            ours['vs in template'] += vh in tv
            ours['ps in template'] += ph in tp
            bv, bp = progs.get('VS', vh), progs.get('PS', ph)
            ours['vs struct words == game file'] += bool(bv and bv['comp'] == component(s['vs_regs'], s['vs_program']))
            ours['ps struct words == game file'] += bool(bp and bp['comp'] == component(s['ps_regs'], s['ps_program']))
        print('  our records with src blobs: %d (+%d without): %s' % (len(units), no_src, dict(ours)))
    return 0


def _ours(units):
    """our identities -> (vs unit, ps program); our program sets"""
    ident = {}
    for r, s in units:
        ident[identity(r)] = ((their_program_hash(s['vs_program']), s['fetch_program']),
                              their_program_hash(s['ps_program']))
    return ident


def cmd_measure(args):
    doc = load_template(args.template)
    conv = Converter(doc, _programs(args))
    units, _ = our_units(args.cache)
    J = _ours(units)
    G = conv.records(args.recipe_variants)
    vs_units = {conv.vs_unit(v) for v in conv.fetch}
    ps_progs = {conv.states[q]['hash'] for q in range(len(conv.states)) if not conv.states[q]['vertex']}
    J_in = {k: v for k, v in J.items() if v[0] in vs_units and v[1] in ps_progs}
    J_pairs = set(J.values())
    print('our distinct identities %d; with VS (+fetch) and PS in the template %d' % (len(J), len(J_in)))
    print('converted records %d (from %d state pairs)' % (len(G), len(conv.pairs)))
    for part in ('all', 'A', 'B'):
        def keep(k):
            return part == 'all' or (fnv64(repr(k).encode()) & 1) == (0 if part == 'A' else 1)
        jin = {k for k in J_in if keep(J_in[k])}
        hit = {k for k in jin if k in G}
        judged = [k for k, r in G.items() if (conv.vs_unit(r['vs']), conv.states[r['ps']]['hash']) in J_pairs
                  and keep((conv.vs_unit(r['vs']), conv.states[r['ps']]['hash']))]
        good = [k for k in judged if k in J]
        print('  split %-3s recall %d / %d = %.1f %%   precision (pairs we harvested) %d / %d = %.1f %%' % (
            part, len(hit), len(jin), 100.0 * len(hit) / max(1, len(jin)), len(good), len(judged),
            100.0 * len(good) / max(1, len(judged))))
    new = [k for k, r in G.items() if (conv.vs_unit(r['vs']), conv.states[r['ps']]['hash']) not in J_pairs]
    print('converted records for state pairs we never harvested: %d' % len(new))
    return 0


def cmd_coverage(args):
    doc = load_template(args.template)
    progs = _programs(args)
    conv = Converter(doc, progs)
    units, no_src = our_units(args.cache)
    J = _ours(units)
    our_vs = {v for v, _ in J.values()}
    our_vs_prog = {v[0] for v in our_vs}
    our_ps = {p for _, p in J.values()}
    our_pairs = set(J.values())
    G = conv.records()
    st = conv.states
    rows = []  # one per template state
    for i, s in enumerate(st):
        b = conv.bin[i]
        origins = b['origins'] if b else []
        if s['vertex']:
            unit = conv.vs_unit(i) if i in conv.fetch else None
            covered = unit in our_vs if unit else False
            prog_cov = s['hash'] in our_vs_prog
        else:
            covered = prog_cov = s['hash'] in our_ps
        rows.append({'i': i, 'stage': 'VS' if s['vertex'] else 'PS', 'hash': s['hash'], 'covered': covered,
                     'program_covered': prog_cov, 'areas': area_of(origins) if b else ['(not in game files)'],
                     'family': family_of(origins) if b else '?'})
    linked = list(conv.recipes.items())
    pair_cov = sum(1 for (v, q), _ in linked if (conv.vs_unit(v), st[q]['hash']) in our_pairs)
    conv_hit = sum(1 for k in G if k in J)
    lines = []
    w = lines.append
    w('# Shader template coverage: %s' % os.path.basename(args.template))
    w('')
    w('Template states %d (VS %d / PS %d), pipelines %d (%s). Our list: %d records with translator input'
      ' (+%d without), %d distinct identities.' % (
          len(st), sum(r['stage'] == 'VS' for r in rows), sum(r['stage'] == 'PS' for r in rows), len(doc['pipelines']),
          ', '.join('%s %d' % kv for kv in sorted(conv.recipe_count.items())), len(units), no_src, len(J)))
    game_vs = sum(1 for k in progs.by if k[0] == 'VS')
    game_ps = sum(1 for k in progs.by if k[0] == 'PS')
    w('')
    w('The template holds what its contributors played: %d VS / %d PS programs of the %d / %d in this dump\'s shader '
      'files. 100 %% here = everything they saw, not the whole game.' % (
          len({s['hash'] for s in st if s['vertex']}), len({s['hash'] for s in st if not s['vertex']}), game_vs, game_ps))
    w('')
    w('| | covered | of | % |')
    w('|---|---|---|---|')
    for stage in ('VS', 'PS'):
        rr = [r for r in rows if r['stage'] == stage]
        c = sum(r['covered'] for r in rr)
        w('| %s states (%s) | %d | %d | %.1f |' % (stage, 'program + fetch' if stage == 'VS' else 'program', c, len(rr),
                                                   100.0 * c / max(1, len(rr))))
        progs_all = {r['hash'] for r in rr}
        progs_cov = {r['hash'] for r in rr if r['program_covered']}
        w('| %s distinct programs | %d | %d | %.1f |' % (stage, len(progs_cov), len(progs_all),
                                                         100.0 * len(progs_cov) / max(1, len(progs_all))))
    w('| linked recipe pairs (VS+fetch, PS) | %d | %d | %.1f |' % (pair_cov, len(linked), 100.0 * pair_cov / max(1, len(linked))))
    w('| converted records already in our list (exact identity) | %d | %d | %.1f |' % (
        conv_hit, len(G), 100.0 * conv_hit / max(1, len(G))))
    w('')
    w('Unmappable without their translator: %s Metal recipes whose stage keys name no template state, %s Vulkan '
      'recipes (keyed by their own translation ids).' % (conv.recipe_count.get('metal unlinked', 0),
                                                           conv.recipe_count.get('vulkan', 0)))
    w('')
    # missing grouped by area
    by_area = collections.defaultdict(lambda: [0, 0, collections.Counter()])
    for r in rows:
        a = by_area[area_group(r['areas'], r['family'])]
        a[1] += 1
        if not r['covered']:
            a[0] += 1
            a[2][r['family']] += 1
    w('## Missing states by area (harvest targets; stage = internal WWHD stage name from the archive path)')
    w('')
    w('| area | missing | of | families (missing) |')
    w('|---|---|---|---|')
    for k, (m, n, fam) in sorted(by_area.items(), key=lambda x: (-x[1][0], x[0])):
        if m:
            w('| %s | %d | %d | %s |' % (k, m, n, ', '.join('%s %d' % f for f in fam.most_common(4))))
    full = [k for k, (m, n, fam) in by_area.items() if m == 0]
    w('')
    w('Fully covered areas (%d): %s' % (len(full), ', '.join(sorted(full)[:60])))
    # stage view: a state counts for every stage it appears in
    per_stage = collections.defaultdict(lambda: [0, 0])
    for r in rows:
        for a in r['areas']:
            per_stage[a][1] += 1
            per_stage[a][0] += 0 if r['covered'] else 1
    w('')
    w('## Per stage / object (a state shared by several counts for each)')
    w('')
    w('| area | missing | of | covered % |')
    w('|---|---|---|---|')
    for k, (m, n) in sorted(per_stage.items(), key=lambda x: (-x[1][0], x[0]))[:80]:
        w('| %s | %d | %d | %.0f |' % (k, m, n, 100.0 * (n - m) / max(1, n)))
    # ours not in theirs
    tv = {(s['hash']) for s in st if s['vertex']}
    tp = {(s['hash']) for s in st if not s['vertex']}
    extra_v = {v for v in our_vs if v[0] not in tv}
    extra_p = {p for p in our_ps if p not in tp}
    w('')
    w('Ours, not in the template: %d VS units / %d PS programs (programs outside the game\'s SHARC-FB files '
      'are runtime / RPX shaders).' % (len(extra_v), len(extra_p)))
    text = '\n'.join(lines) + '\n'
    if args.out:
        open(args.out, 'w').write(text)
    else:
        sys.stdout.write(text)
    if args.tsv:
        with open(args.tsv, 'w') as f:
            f.write('state\tstage\tprogram_hash\tcovered\tprogram_covered\tfamily\tareas\n')
            for r in rows:
                f.write('%d\t%s\t%016x\t%d\t%d\t%s\t%s\n' % (r['i'], r['stage'], r['hash'], r['covered'],
                                                         r['program_covered'], r['family'], ';'.join(r['areas'])))
    return 0


def cmd_convert(args):
    doc = load_template(args.template)
    progs = Programs.from_corpus(args.corpus)
    conv = Converter(doc, progs)
    G = conv.records(args.recipe_variants)
    skip = set()
    if args.skip_cache:
        units, _ = our_units(args.skip_cache)
        skip = set(_ours(units))
    out_src = os.path.join(args.out_cache, 'src')
    os.makedirs(out_src, exist_ok=True)
    journal = os.path.join(args.out_cache, 'pipelines2.nwj')
    if os.path.exists(journal):
        print('convert: %s exists; write to a new directory' % journal, file=sys.stderr)
        return 2
    records, written, skipped = [], 0, 0
    for k in sorted(G, key=lambda k: (G[k]['vs'], G[k]['ps'], k)):
        r = G[k]
        if k in skip:
            skipped += 1
            continue
        src = conv.src_of(r)
        payload = src_payload(src)
        # a deterministic key of this translator input (the runtime re-keys it to its own content key)
        key = (fnv64(payload), fnv64(payload + struct.pack('<I', r['cube']), 0x84222325CBF29CE4))
        path = os.path.join(out_src, key_hex(key) + '.nwsrc')
        if not os.path.exists(path):
            open(path, 'wb').write(_wrap(SRC_MAGIC, key, payload))
            open(path[:-6] + '.nwcm', 'wb').write(_wrap(CUBE_MAGIC, key, struct.pack('<I', r['cube'])))
            written += 1
        rec = dict(r, key=key)
        records.append(rec)
    open(journal, 'wb').write(journal_bytes(records))
    with open(os.path.join(args.out_cache, 'provenance.txt'), 'w') as f:
        f.write('records converted from a code-free shader template (%s) with tools/shader_template_convert.py;\n'
                'template: the upstream Wind Waker HD port\'s release shader template (MPL-2.0 project); programs and\n'
                'struct words from the local game dump. Records: %d, src blobs: %d, skipped (already in %s): %d.\n' % (
                    os.path.basename(args.template), len(records), written, ', '.join(args.skip_cache or []) or '-',
                    skipped))
        why = collections.Counter(tuple(sorted({w[0] for w in r['why']})) for r in records)
        f.write('by source: %s\n' % {'+'.join(k): v for k, v in why.items()})
    print('convert: %d records (%d src blobs, %d skipped as known) -> %s' % (len(records), written, skipped,
                                                                            args.out_cache))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sub = ap.add_subparsers(dest='cmd', required=True)

    def common(p, need_corpus=False):
        p.add_argument('--template', required=True)
        if need_corpus:
            p.add_argument('--corpus', required=True)
        else:
            g = p.add_mutually_exclusive_group(required=True)
            g.add_argument('--corpus')
            g.add_argument('--digest')

    p = sub.add_parser('digest')
    p.add_argument('--corpus', required=True)
    p.add_argument('--out', required=True)
    p = sub.add_parser('map')
    common(p)
    p.add_argument('--cache', action='append', default=[])
    p = sub.add_parser('measure')
    common(p)
    p.add_argument('--cache', action='append', required=True)
    p.add_argument('--recipe-variants', action='store_true')
    p = sub.add_parser('coverage')
    common(p)
    p.add_argument('--cache', action='append', required=True)
    p.add_argument('--out')
    p.add_argument('--tsv')
    p = sub.add_parser('convert')
    common(p, need_corpus=True)
    p.add_argument('--out-cache', required=True)
    p.add_argument('--skip-cache', action='append', default=[])
    p.add_argument('--recipe-variants', action='store_true')
    args = ap.parse_args(argv)
    return {'digest': cmd_digest, 'map': cmd_map, 'measure': cmd_measure, 'coverage': cmd_coverage,
            'convert': cmd_convert}[args.cmd](args)


if __name__ == '__main__':
    sys.exit(main())

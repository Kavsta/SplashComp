#!/usr/bin/env python3
# Unit test for tools/shader_template_convert.py on synthetic data only (no game data, no real template):
# a synthetic WWHT0003 template + NW7R corpus + our cache dir, built in a temp dir.
import json
import os
import struct
import subprocess
import sys
import tempfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(os.path.dirname(HERE), "shader_template_convert.py")
sys.path.insert(0, os.path.dirname(HERE))
import shader_template_convert as stc  # noqa: E402

fails = 0


def expect(cond, what):
    global fails
    if not cond:
        fails += 1
        print("FAIL:", what)


# ---- 1. our GX2InitFetchShaderEx: the runtime's own test vector (gx2_runtime_test.cpp,
#         test_init_fetch_shader_emits_exact_latte_program: 3 per-vertex streams)
attribs = [
    {"location": 0, "buffer": 0, "offset": 0x00, "format": 0x811, "type": 0, "divisor": 0, "mask": 0x00010203, "endian": 3},
    {"location": 1, "buffer": 0, "offset": 0x0C, "format": 0x80D, "type": 0, "divisor": 0, "mask": 0x00010405, "endian": 3},
    {"location": 2, "buffer": 1, "offset": 0x14, "format": 0x00A, "type": 0, "divisor": 0, "mask": 0x03020100, "endian": 0},
]
expected = [0x00000002, 0x01800800, 0x00000000, 0x8A000000, 0x2C00A001, 0x2C0D1000, 0x000A0000, 0x00000000,
            0x1C00A001, 0x27961001, 0x000A000C, 0x00000000, 0x0C00A101, 0x0680A602, 0x00080014, 0x00000000]
prog = stc.fetch_program(attribs)
expect(list(struct.unpack("<16I", prog)) == expected, "fetch program == runtime test vector")
# GX2 0x0B (10_10_10_2) -> FMT_2_10_10_10 (25), as the runtime's encoder; a game-built fetch shader keeps its own
a = dict(attribs[2], format=0x20B)
expect((struct.unpack("<I", stc.fetch_program([a])[20:24])[0] >> 22) & 63 == 25, "GX2 0x0B -> 25 (our encoder)")
expect((struct.unpack("<I", stc.fetch_program([dict(a, data_format=27)])[20:24])[0] >> 22) & 63 == 27,
       "data_format override kept")
# the runtime's gx2_runtime_test vector for SNORM 10_10_10_2 at offset 8, location 1 (test_init_fetch_shader_10_10_10_2)
one = {"location": 1, "buffer": 0, "offset": 8, "format": 0x20B, "type": 0, "divisor": 0, "mask": 0x00010203, "endian": 3}
expect(list(struct.unpack("<8I", stc.fetch_program([one]))) == [0x2, 0x01800000, 0, 0x8A000000, 0x0C00A001, 0x464D1001,
                                                                0x000A0008, 0], "10_10_10_2 runtime test vector")
# our parse_fetch mirror reads the encoder back (semantic filter by the VS semantic table)
vs_words = [0] * 52
vs_words[16] = 2
vs_words[17], vs_words[18] = 0x00, 0x02
ins = stc.vertex_inputs(prog, vs_words)
expect([i["semantic"] for i in ins] == [0, 2] and [i["data_format"] for i in ins] == [48, 26], "vertex inputs")
expect(stc.streams_of(ins) == [(0, stc.SDL_FLOAT3, 12), (2, stc.SDL_FLOAT4, 16)], "streams (wide + narrow)")
expect(stc.streams_of([{"semantic": 0, "data_format": 22}]) is None, "unverified vertex format -> no record")
expect(stc.vertex_inputs(b"\0" * 12, vs_words) is None, "truncated fetch refused")

# ---- 2. their hashes: tail handling + golden values (regression guards)
expect(stc.their_program_hash(b"") == stc.FNV_BASIS ^ 0, "empty program hash")
one = stc.their_program_hash(b"\x01")
expect(one == (((stc.FNV_BASIS ^ 1) * stc.FNV_PRIME) & stc.M64) ^ 1, "tail word zero padded, xor length")
expect(stc.their_program_hash(bytes(range(16))) != stc.their_program_hash(bytes(range(15)) + b"\0"), "length in hash")
expect(stc.their_hash_bytes(b"abcdefgh") != stc.their_hash_bytes(b"abcdefg"), "hash_bytes tail")
expect(stc.their_hash_bytes(b"") == 0x9E3779B97F4A7C15 ^ (0x9E3779B97F4A7C15 >> 29), "hash_bytes empty")

# ---- 3. pipeline hash: the cube mix is invertible as the runtime's recover_cube expects
base = stc.pipeline_hash(1, 2, 3, 0)
for cube in (1, 0x20000, 0xFFFF):
    h = stc.pipeline_hash(1, 2, 3, cube)
    expect(((h * 0xCE965057AFF6957B) & stc.M64) ^ base == cube, "recover_cube inverse for %x" % cube)

# ---- 4. raster word: depth LEQUAL write, cull back, colour mask 0xF, depth bound
regs = {stc.R_DB_DEPTH_CONTROL: 0x36, stc.R_PA_SU_SC_MODE: 0x2, stc.R_DB_STENCILREFMASK: 0xFFFF00}
k = stc.raster_word(regs, 0xF, True)
expect(k >> 63 == 1 and k & 1 and (k >> 1) & 1 and (k >> 2) & 1 and (k >> 3) & 7 == 3, "depth fields")
expect((k >> 31) & 3 == 2 and (k >> 34) & 0xF == 0xF and (k >> 40) & 0xFF == 0xFF and (k >> 48) & 0xFF == 0,
       "cull / colour / stencil masks")
expect(stc.raster_word(regs, 0xF, False) & 0x7F == 0x38, "no depth target: test/write off, func ALWAYS")
expect(stc.raster_word({stc.R_PA_SU_SC_MODE: 0x3}, 0xF, True) is None, "both faces culled -> no draw")
expect(stc.host_format_pack([13]) == 13 and stc.host_format_pack([14, 2]) == 14 | 2 << 5 | 2 << 56, "format pack")

# ---- 5. end to end on synthetic files
def nw7r(entries):
    out = struct.pack("<III", 0x4E573752, 1, len(entries))
    for stage, words, program, origin in entries:
        regs = struct.pack(">%dI" % len(words), *words)
        out += bytes([stage]) + struct.pack("<I", len(regs)) + regs + struct.pack("<I", len(program)) + program
        o = origin.encode()
        out += struct.pack("<I", len(o)) + o + struct.pack("<IIII", 0, 0, 0, 0)
    return out


vs_prog = bytes(range(64)) * 2
ps_prog = bytes(reversed(range(96)))
vs_struct = [0x106, 0, 2, 1] + [0] * 48
vs_struct[16], vs_struct[17], vs_struct[18] = 2, 0x00, 0x01
ps_struct = [0x2, 0x2, 0x14000002, 0] + [0] * 37
ps_struct[37] = 0xF  # CB_SHADER_MASK word (target 0 exported)
fetch_attrs = [
    {"buffer": 0, "semantic": 0, "format": 48, "numeric": 2, "signed": 0, "endian": 2, "x": 0, "y": 1, "z": 2, "w": 5,
     "offset": 0, "fetch_type": 0, "divisor": -1},
    {"buffer": 0, "semantic": 1, "format": 30, "numeric": 2, "signed": 0, "endian": 2, "x": 0, "y": 1, "z": 4, "w": 5,
     "offset": 12, "fetch_type": 0, "divisor": -1},
]
fetch_bytes = stc.fetch_from_template({"compact": 0, "attributes": fetch_attrs})
snapshot = {0xA200: 0x36, 0xA205: 0x2, 0xA10C: 0xFFFF00, 0xA08E: 0xF, 0xA08F: 0xF, 0xA202: 0xCC0100,
            0xA1E0: 0x25040504, 0xA010: 0x1000, 0xA028: (0x19 << 2), 0xA003: 0x2000, 0xE000: 0x1}
vs_state = {"hash": stc.their_program_hash(vs_prog), "vertex": 1, "registers": sorted(snapshot.items()),
            "fetch": {"hash": stc.their_hash_bytes(fetch_bytes), "metal_hash": stc.their_hash_bytes(fetch_bytes),
                      "compact": 0, "attributes": fetch_attrs}}
ps_state = {"hash": stc.their_program_hash(ps_prog), "vertex": 0, "registers": sorted(snapshot.items()), "fetch": None}
# a second PS used with another snapshot and only a Metal recipe linking it (tests the recipe pair path)
ps2_prog = bytes(range(32)) * 3
snap2 = dict(snapshot)
snap2[0xA200] = 0x0
ps2_state = {"hash": stc.their_program_hash(ps2_prog), "vertex": 0, "registers": sorted(snap2.items()), "fetch": None}
snap3 = dict(snapshot)
snap3[0xA1B1] = 0x7
vs2_state = dict(vs_state, registers=sorted(snap3.items()))
vkey = stc.their_stage_key(vs2_state, dict(vs2_state["registers"]), stc.their_hash_bytes(vs_prog))
pkey = stc.their_stage_key(ps2_state, dict(ps2_state["registers"]), stc.their_hash_bytes(ps2_prog))
recipe = {"backend": "metal", "shader_hashes": [vkey, pkey, 0], "formats": [0x19, 0, 0, 0, 0, 0, 0, 0, 0x80E],
          "blend": [0x25040504] * 8, "color_control": 0xCC0000, "target_mask": 0xF, "strides": [20] + [0] * 15}
orphan = dict(recipe, shader_hashes=[1, 2, 3])
doc = {"version": 3, "states": [vs_state, ps_state, ps2_state, vs2_state],
       "pipelines": [recipe, orphan, {"backend": "vulkan", "shader_hashes": [5, 6, 0]}]}

with tempfile.TemporaryDirectory() as d:
    tpl = os.path.join(d, "t.bin")
    open(tpl, "wb").write(stc.TEMPLATE_MAGIC + zlib.compress(json.dumps(doc).encode()))
    corpus = os.path.join(d, "c.raw")
    open(corpus, "wb").write(nw7r([
        (0, vs_struct, vs_prog, "Common/Stage/sea_Room1.szs|yaz0/model.sharcfb#256"),
        (2, ps_struct, ps_prog, "Common/Stage/sea_Room1.szs|yaz0/model.sharcfb#512"),
        (2, ps_struct, ps2_prog, "Common/Object/Link.szs|yaz0/link.sharcfb#256"),
        (0, vs_struct, vs_prog, "Common/Stage/M_Dai_Stage.szs|yaz0/model.sharcfb#256"),
        (3, [], b"\0" * 16, "fetch, ignored")]))
    # loader rejects other files
    bad = os.path.join(d, "bad.bin")
    open(bad, "wb").write(b"WWHS0001" + b"\0" * 64)
    try:
        stc.load_template(bad)
        expect(False, "sealed template refused")
    except ValueError:
        pass

    progs = stc.Programs.from_corpus(corpus)
    expect(len(progs.by) == 3 and progs.get("VS", vs_state["hash"])["n"] == 2, "corpus dedupe (one VS, two origins)")
    dig = os.path.join(d, "d.tsv")
    progs.write_digest(dig)
    back = stc.Programs.from_digest(dig)
    expect(back.get("PS", ps_state["hash"])["comp"] == progs.get("PS", ps_state["hash"])["comp"], "digest roundtrip")
    conv = stc.Converter(stc.load_template(tpl), progs)
    expect(conv.fetch_exact[True] == 2, "game-built fetch rebuilt byte-exact (template hash)")
    expect(conv.recipe_count["metal linked"] == 1 and conv.recipe_count["metal unlinked"] == 1, "recipe linking")
    expect(conv.pairs[(0, 1)] == {"snapshot"} and conv.pairs[(3, 2)] == {"recipe"}, "pair evidence")
    recs = conv.records()
    # snapshot pair: one record, slot 0 is a 2D texture (no cube / array bits)
    r01 = [r for r in recs.values() if (r["vs"], r["ps"]) == (0, 1)]
    expect(len(r01) == 1, "one record for the snapshot pair")
    r = r01[0]
    expect(r["pipeline_hash"] == stc.pipeline_hash(stc.component(vs_struct, vs_prog), stc.component(ps_struct, ps_prog),
                                                   stc.component([], fetch_bytes), 0), "pipeline hash from content")
    expect(r["blend"] == 0x80000000 | (0x25040504 & 0x3FFFFFFF) and r["format_pack"] == 14, "blend + rgb10a2 target")
    expect(r["streams"] == [(0, stc.SDL_FLOAT3, 12), (1, stc.SDL_FLOAT2, 8)], "streams")
    # the "our list" side: a cache dir holding exactly that record + its src blob
    cache = os.path.join(d, "ours")
    os.makedirs(os.path.join(cache, "src"))
    src = conv.src_of(r)
    key = (11, 22)
    open(os.path.join(cache, "src", stc.key_hex(key) + ".nwsrc"), "wb").write(
        stc._wrap(stc.SRC_MAGIC, key, stc.src_payload(src)))
    open(os.path.join(cache, "pipelines2.nwj"), "wb").write(stc.journal_bytes([dict(r, key=key)]) + b"\x00garbage")
    rd = stc.read_journal(cache)
    expect(len(rd) == 1 and stc.identity(rd[0]) == stc.identity(r), "journal roundtrip (damaged tail skipped)")
    expect(stc.read_src_dir(cache)[stc.key_hex(key)]["fetch_program"] == fetch_bytes, "src blob roundtrip")

    def run(*a):
        return subprocess.run([sys.executable, "-I", TOOL] + list(a), capture_output=True, text=True)

    m = run("measure", "--template", tpl, "--corpus", corpus, "--cache", cache)
    expect(m.returncode == 0 and "split all recall 1 / 1" in m.stdout, "measure recall\n" + m.stdout + m.stderr)
    out_md, out_tsv = os.path.join(d, "cov.md"), os.path.join(d, "cov.tsv")
    c = run("coverage", "--template", tpl, "--digest", dig, "--cache", cache, "--out", out_md, "--tsv", out_tsv)
    text = open(out_md).read() if os.path.exists(out_md) else ""
    expect(c.returncode == 0 and "| VS states (program + fetch) | 2 | 2 |" in text and "| PS states (program) | 1 | 2 |" in text,
           "coverage table\n" + text + c.stderr)
    expect("obj:Link" in text and "sea, M_Dai" not in text, "missing state grouped by its object archive")
    rows = open(out_tsv).read().splitlines()
    expect(len(rows) == 5 and rows[3].split("\t")[3] == "0", "per-state tsv")
    mp = run("map", "--template", tpl, "--digest", dig, "--cache", cache)
    expect(mp.returncode == 0 and "distinct programs resolved: 3 / 3" in mp.stdout, "map\n" + mp.stdout + mp.stderr)
    oc = os.path.join(d, "conv")
    v = run("convert", "--template", tpl, "--corpus", corpus, "--out-cache", oc, "--skip-cache", cache)
    expect(v.returncode == 0 and "skipped as known" in v.stdout, "convert\n" + v.stdout + v.stderr)
    got = stc.read_journal(oc)
    expect(len(got) == len(recs) - 1, "convert skips records our list has")
    blobs = stc.read_src_dir(oc)
    for g in got:  # every record's pipeline hash is the content hash of its own src blob (+ cube sidecar)
        s = blobs[stc.key_hex(g["key"])]
        h = stc.pipeline_hash(stc.component(s["vs_regs"], s["vs_program"]), stc.component(s["ps_regs"], s["ps_program"]),
                              stc.component([], s["fetch_program"]), s["cube"])
        expect(h == g["pipeline_hash"], "converted record consistent with its blob")
        ins = stc.vertex_inputs(s["fetch_program"], s["vs_regs"])
        expect(stc.streams_of(ins) == [tuple(x) for x in g["streams"]], "converted streams consistent with its blob")
    again = run("convert", "--template", tpl, "--corpus", corpus, "--out-cache", oc)
    expect(again.returncode == 2, "convert never overwrites an existing journal")
    expect(open(os.path.join(oc, "provenance.txt")).read().find("upstream Wind Waker HD port") >= 0, "provenance")
    nodig = run("convert", "--template", tpl, "--digest", dig, "--out-cache", os.path.join(d, "x"))
    expect(nodig.returncode != 0, "convert needs the corpus")

print("shader_template_convert_test: %s" % ("FAIL (%d)" % fails if fails else "ok"))
sys.exit(1 if fails else 0)

#!/usr/bin/env python3
# Unit test for tools/pm_save_warp.py on a synthetic save text (no game data).
import os, subprocess, sys, tempfile, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(os.path.dirname(HERE), "pm_save_warp.py")
fails = 0


def expect(cond, what):
    global fails
    if not cond:
        fails += 1
        print("FAIL:", what)


BODY = ("<Header\ncourseName=Fld_AA\n>\n<Pouch\ncourse_name=Fld_AA\nmap_name=Fld_AA_Room1\n"
        "bero_name=*1.00,2.00,3.00,4.00\nis_world_map=01\nlast_play_course=Fld_AA\n>\n"
        "<Fld_AA\n>\n<Fld_AA_Room1\n>\n<Fld_BB\n>\n<Fld_BB_Yard\n>\n").encode()


def save(path, body):
    open(path, "wb").write(body + ("%08x" % zlib.crc32(body)).encode())


def run(*a):
    return subprocess.run([sys.executable, "-I", TOOL, *a], capture_output=True, text=True)


with tempfile.TemporaryDirectory() as d:
    src, out = os.path.join(d, "in.bin"), os.path.join(d, "out.bin")
    save(src, BODY)
    r = run("check", src)
    expect(r.returncode == 0 and "OK" in r.stdout and "map_name=Fld_AA_Room1" in r.stdout, "check ok on fresh save")
    r = run("list", src)
    expect(r.stdout.split() == ["Fld_AA_Room1", "Fld_BB_Yard"], "list rooms: %r" % r.stdout)
    r = run("warp", src, "--map", "Fld_BB_Yard", "--bero", "*0.00,1.00,0.00,0.00", "--world-map", "0", "--out", out)
    expect(r.returncode == 0, "warp ok: " + r.stderr)
    r = run("check", out)
    expect(r.returncode == 0 and "OK" in r.stdout, "edited save CRC round trip")
    for want in ("courseName=Fld_BB", "course_name=Fld_BB", "map_name=Fld_BB_Yard",
                 "bero_name=*0.00,1.00,0.00,0.00", "is_world_map=00"):
        expect(want in r.stdout, "field " + want)
    raw = open(out, "rb").read()
    expect(raw[-8:].decode() == "%08x" % zlib.crc32(raw[:-8]), "trailer is crc32 of body")
    expect(open(src, "rb").read() == BODY + ("%08x" % zlib.crc32(BODY)).encode(), "input untouched")
    r = run("warp", src, "--map", "Fld_BB_Yard", "--out", src)
    expect(r.returncode != 0, "refuses to write over its input")
    bad = os.path.join(d, "bad.bin")
    open(bad, "wb").write(BODY + b"00000000")
    expect(run("check", bad).returncode != 0, "bad crc detected")

sys.exit(1 if fails else 0)

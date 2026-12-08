#!/usr/bin/env python3
"""tools/smoke_all.sh + tools/smoke_check.py on synthetic data (no game, no GPU).

A fake runner writes small BMP frames whose content depends on the swap (plus per-run noise), FPS / PACE-STATS /
SHADER-LIVE-COUNT / EXIT-SWAP / ENV-PROFILE lines like the real runner, and takes FAKE_* variables (through
smoke_all.sh --env) as deliberate regressions. Checks: goldens g1/g2 are recorded, an unchanged build PASSes, each
regression (dark frames, crash, slow, live compile, missing exit swap, missing profile) FAILs on the right check,
titles without a runner on this machine SKIP, labels are never reused, plus unit cases of the spec parser, the BMP
reader (24-bit bottom-up, 32-bit bit-field top-down) and the noise rule."""
import os
import shutil
import stat
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import smoke_check  # noqa: E402

FAILS = []


def expect(cond, what, detail=""):
    if not cond:
        FAILS.append(what)
        print("FAIL:", what, detail[-1500:] if detail else "")
    else:
        print("ok:", what)


FAKE = r'''#!/usr/bin/env python3
import os, random, struct, sys
env = os.environ
def bmp(path, w, h, px, top_down):
    rows = []
    for y in range(h):
        r = bytearray()
        for x in range(w):
            r += bytes(px(x, y)) + b"\xff"
        rows.append(bytes(r))
    if not top_down:
        rows = rows[::-1]
    data = b"".join(rows)
    hdr = struct.pack("<2sIHHI", b"BM", 138 + len(data), 0, 0, 138)
    dib = struct.pack("<IiiHHIIiiII", 124, w, -h if top_down else h, 1, 32, 3, len(data), 0, 0, 0, 0)
    dib += struct.pack("<IIII", 0xFF, 0xFF00, 0xFF0000, 0xFF000000) + bytes(124 - 56)
    open(path, "wb").write(hdr + dib + data)
exit_swap = int(env.get("NWIIU_EXIT_SWAP", "0"))
dump = env.get("NWIIU_FRAME_DUMP")
step = int(env.get("NWIIU_FRAME_DUMP_INTERVAL", "64"))
lo, hi = int(env.get("NWIIU_FRAME_DUMP_FROM", "0")), int(env.get("NWIIU_FRAME_DUMP_TO", "999999"))
rnd = random.Random(os.getpid())
dark = env.get("FAKE_DARK") == "1"
spot = env.get("FAKE_SPOT") == "1"
if env.get("FAKE_NOPROFILE") != "1" and env.get("NWIIU_PROFILE"):
    print("ENV-PROFILE name=%s source=config:%s set=3" % (env["NWIIU_PROFILE"], env.get("NWIIU_TITLE_CONFIG")), file=sys.stderr)
fps = 20.0 if env.get("FAKE_SLOW") == "1" else 30.0
last = exit_swap if env.get("FAKE_SHORT") != "1" else exit_swap // 2
for swap in range(1, last + 1):
    if swap % 50 == 0:
        print("FPS nWiiURecomp | %.1f fps | %.1f ms | swap %d" % (fps + rnd.uniform(-0.1, 0.1), 1000 / fps, swap), file=sys.stderr)
        print("PACE-STATS flips/s=30.00 vsync_waits/s=30 interval=2 guest_time_ratio=%.3f os_time_reads/s=0" % (1.0 if env.get("FAKE_SLOWGAME") != "1" else 0.6), file=sys.stderr)
    if dump and swap % step == 0 and lo <= swap <= hi:
        os.makedirs(dump, exist_ok=True)
        j = rnd.randint(0, 1)  # run-to-run noise: one level
        def px(x, y, s=swap):
            if spot and 20 <= x < 24 and 8 <= y < 12:  # one 4x4 cell of the 16x9 grid
                return (255, 255, 255)
            v = ((x * 3 + y * 5 + s) & 0x7F) + 60 + j
            return (v // 4, v // 4, v // 4) if dark else (v, v + 20, v // 2)
        bmp(os.path.join(dump, "frame_%d.bmp" % swap), 64, 36, px, swap % 2 == 0)
    if env.get("FAKE_CRASH") == "1" and swap == last // 2:
        print("GuestFault at pc=02000000 (fake)", file=sys.stderr)
        sys.exit(139)
live = 3 if env.get("FAKE_LIVE") == "1" else 0
print("SHADER-LIVE-COUNT translate=%d pipeline=0 async=0 stalls=0 stall_ms=0 swap=%d at=exit-swap" % (live, last), file=sys.stderr)
if last == exit_swap:
    print("EXIT-SWAP swap=%d reached" % exit_swap, file=sys.stderr)
'''

TIMEOUT = "#!/bin/bash\nshift\nexec \"$@\"\n"


def write_exe(path, text):
    with open(path, "w") as f:
        f.write(text)
    os.chmod(path, os.stat(path).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def setup(tmp):
    root = os.path.join(tmp, "repo")
    os.makedirs(os.path.join(root, "tools"))
    for f in ("smoke_all.sh", "smoke_check.py", "pm_shadergate.sh", "pm_shadergate.py"):
        shutil.copy(os.path.join(ROOT, "tools", f), os.path.join(root, "tools", f))
    for t, gate in (("fake-a", "fake-a"), ("fake-b", "-")):
        d = os.path.join(root, "configs", t)
        os.makedirs(d)
        with open(os.path.join(root, "configs", t + ".toml"), "w") as f:
            f.write('project_name = "%s"\n[env_profile.%s]\nNWIIU_X = "1"\n' % (t, t))
        with open(os.path.join(d, "live-allow.tsv"), "w") as f:
            f.write("# empty: zero live compiles\n")
        with open(os.path.join(d, "smoke.tsv"), "w") as f:
            f.write("# synthetic title\nrpx\tcode/main.rpx\nprofile\t%s\npad\t-\nsave\tslot\ncap\t60\n"
                    "exit_swap\t1000\ndumps\t200:800:200\nwarmup\t1\ngate\t%s\nfps_from\t100\nfps_min\t25\n"
                    "fps_drop\t3\nspeed_tol\t0.01\ndiff_pct\t2.0\ndiff_mad\t3.0\nnoise_k\t1.5\nblk_fail\t%s\n" % (t, gate, "1" if t == "fake-a" else "0"))
    game = os.path.join(tmp, "game")
    os.makedirs(os.path.join(game, "code"))
    open(os.path.join(game, "code", "main.rpx"), "w").close()
    save = os.path.join(tmp, "save-master")
    os.makedirs(save)
    open(os.path.join(save, "data00.bin"), "w").write("x")
    exe = os.path.join(tmp, "fake-native")
    write_exe(exe, FAKE)
    to = os.path.join(tmp, "fake-timeout")
    write_exe(to, TIMEOUT)
    local = os.path.join(tmp, "machine.env")
    with open(local, "w") as f:
        f.write("SMOKE_OUT=%s/out\nSMOKE_GOLDEN=%s/golden\nSMOKE_GAME_FAKE_A=%s\nSMOKE_EXE_FAKE_A=%s\n"
                "SMOKE_SAVE_SLOT=%s\nSMOKE_FLOOR_GB=0\nSMOKE_TIMEOUT=%s\n" % (tmp, tmp, game, exe, save, to))
    return root, local, save


def smoke(root, local, *extra):
    p = subprocess.run(["bash", os.path.join(root, "tools", "smoke_all.sh"), "--local", local] + list(extra),
                       capture_output=True, text=True, timeout=600)
    return p.returncode, p.stdout + p.stderr


def test_end_to_end():
    with tempfile.TemporaryDirectory() as tmp:
        root, local, save = setup(tmp)
        rc, o = smoke(root, local, "--label", "g1", "--golden", "g1")
        expect(rc == 0 and "TITLE fake-a GOLDEN g1 recorded" in o, "golden g1 recorded", o)
        expect("TITLE fake-b SKIP" in o, "title without a runner on this machine is skipped", o)
        rc, o = smoke(root, local, "--label", "g2", "--golden", "g2")
        expect(rc == 0 and "GOLDEN g2 recorded" in o, "golden g2 recorded", o)
        rc, o = smoke(root, local, "--label", "g2b", "--golden", "g2")
        expect(rc == 1 and "not recorded" in o, "an existing golden is never overwritten", o)
        rc, o = smoke(root, local, "--label", "ok")
        expect(rc == 0 and "TITLE fake-a PASS" in o and "SMOKE PASS" in o, "unchanged build passes", o)
        expect(open(os.path.join(save, "data00.bin")).read() == "x" and
               os.path.isdir(os.path.join(tmp, "out", "ok", "fake-a", "save-run")),
               "the save master is copied, never run in place")
        rc, o = smoke(root, local, "--label", "ok")
        expect(rc == 2 and "exists" in o, "a label is never reused", o)
        cases = [
            ("dark", "FAKE_DARK=1", "frames=FAIL"),
            ("spot", "FAKE_SPOT=1", "frames=FAIL"),  # the spec of fake-a sets blk_fail 1
            ("crash", "FAKE_CRASH=1", "CHECK crash FAIL"),
            ("slow", "FAKE_SLOW=1", "CHECK fps FAIL"),
            ("speed", "FAKE_SLOWGAME=1", "CHECK speed FAIL"),
            ("live", "FAKE_LIVE=1", "gate=FAIL"),
            ("short", "FAKE_SHORT=1", "CHECK exit FAIL"),
            ("noprof", "FAKE_NOPROFILE=1", "CHECK profile FAIL"),
        ]
        for label, env, want in cases:
            rc, o = smoke(root, local, "--label", label, "--env", env)
            expect(rc == 1 and "TITLE fake-a FAIL" in o and want in o and "SMOKE FAIL" in o,
                   "regression %s is caught (%s)" % (env, want), o)
        # blk_fail 0 (default): the same local change is a WARN, the title passes.
        spec_a = os.path.join(root, "configs", "fake-a", "smoke.tsv")
        txt = open(spec_a).read()
        open(spec_a, "w").write(txt.replace("blk_fail\t1", "blk_fail\t0"))
        rc, o = smoke(root, local, "--label", "spotwarn", "--env", "FAKE_SPOT=1")
        expect(rc == 0 and "TITLE fake-a PASS" in o and "WARN blk" in o,
               "blk_fail 0: a local change is a WARN, not a FAIL", o)
        open(spec_a, "w").write(txt)
        rc, o = smoke(root, local, "--label", "nowarm", "--no-warmup")
        expect(rc == 0 and "TITLE fake-a PASS" in o and "warmup:" not in o and
               not os.path.exists(os.path.join(tmp, "out", "nowarm", "fake-a", "warmup.log")),
               "--no-warmup runs only the scored run", o)
        # A run that cannot start (disk below the floor) is NOT-RUN (exit 3), never a FAIL or a traceback:
        # a control smoke that did not run must not read as a build verdict.
        rc, o = smoke(root, local, "--label", "nodisk", "--env", "FAKE_X=1")
        expect(rc == 0, "control still passes", o)
        with open(local, "a") as f:
            f.write("SMOKE_FLOOR_GB=99999999\n")
        rc, o = smoke(root, local, "--label", "nodisk2")
        expect(rc == 3 and "NOT-RUN" in o and "SMOKE NOT-RUN" in o and "Traceback" not in o and "FAIL" not in o,
               "disk below the floor is NOT-RUN (exit 3), no traceback, no FAIL", o)
        rc, o = smoke(root, local, "--label", "nodisk3", "--no-warmup")
        expect(rc == 3 and "TITLE fake-a NOT-RUN" in o and "Traceback" not in o, "NOT-RUN also without warm-up", o)
        rc, o = smoke(root, local, "--label", "dry", "--dry-run")
        expect(rc == 0 and "(dry)" in o and not os.path.exists(os.path.join(tmp, "out", "dry")),
               "dry run plans without running", o)


def write_bmp24(path, w, h, px):
    stride = (w * 3 + 3) & ~3
    rows = []
    for y in range(h - 1, -1, -1):  # bottom-up
        r = bytearray()
        for x in range(w):
            rr, gg, bb = px(x, y)
            r += bytes((bb, gg, rr))
        rows.append(bytes(r) + bytes(stride - w * 3))
    data = b"".join(rows)
    hdr = struct.pack("<2sIHHI", b"BM", 54 + len(data), 0, 0, 54)
    dib = struct.pack("<IiiHHIIiiII", 40, w, h, 1, 24, 0, len(data), 0, 0, 0, 0)
    with open(path, "wb") as f:
        f.write(hdr + dib + data)


def test_units():
    with tempfile.TemporaryDirectory() as tmp:
        p = os.path.join(tmp, "a.bmp")
        write_bmp24(p, 5, 3, lambda x, y: (x * 10, y * 20, 7))
        w, h, rows = smoke_check.read_bmp(p)
        expect((w, h) == (5, 3) and rows[0][0][4] == 40 and rows[2][1][0] == 40 and rows[1][2][3] == 7,
               "24-bit bottom-up BMP reads top-down RGB")
        size, th = smoke_check.thumbnail(p, 5, 3)
        expect(size == (5, 3) and th[0] == (0.0, 0.0, 7.0), "thumbnail of a small frame keeps its pixels")
        q = os.path.join(tmp, "b.bmp")
        write_bmp24(q, 5, 3, lambda x, y: (x * 10 + 100, y * 20, 7))
        pct, mad, blk = smoke_check.compare(smoke_check.thumbnail(p, 5, 3)[1], smoke_check.thumbnail(q, 5, 3)[1], 5)
        expect(pct == 100.0 and abs(mad - 100 / 3) < 1e-9 and abs(blk - 100 / 3) < 1e-9,
               "compare: pct of pixels > 24 apart, mean abs diff, worst cell")
        # A local change (a 20x20 patch of a 320x180 frame: a title card, a glyph run) hardly moves pct / mad
        # but moves the worst 20x20 cell of the 16x9 grid.
        a = [(50.0, 50.0, 50.0)] * (320 * 180)
        b = list(a)
        for y in range(40, 60):
            for x in range(100, 120):
                b[y * 320 + x] = (200.0, 200.0, 200.0)
        pct, mad, blk = smoke_check.compare(a, b, 320)
        expect(pct < 2.0 and mad < 3.0 and blk > 30.0, "compare: a local patch stays under the pct / mad floors but shows in blk",
               "%.2f %.2f %.2f" % (pct, mad, blk))
        # blk is held to its floor against the closer golden: goldens that differ locally (two valid outcomes)
        # do not widen it, so a third local variant fails with --blk-fail while a copy of either golden passes.
        for name, spot in (("g1", None), ("g2", (4, 2)), ("bad", (40, 20)), ("ok", (4, 2))):
            d = os.path.join(tmp, name)
            os.makedirs(d)
            write_bmp24(os.path.join(d, "frame_10.bmp"), 64, 36,
                        lambda x, y, sp=spot: (250, 250, 250) if sp and sp[0] <= x < sp[0] + 6 and sp[1] <= y < sp[1] + 6
                        else (40, 80, 120))
        for cand, want in (("ok", 0), ("bad", 1)):
            p = subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "smoke_check.py"), "frames",
                                "--cand", os.path.join(tmp, cand), "--golden", os.path.join(tmp, "g1"),
                                "--golden", os.path.join(tmp, "g2"), "--swaps", "10", "--blk-fail"],
                               capture_output=True, text=True)
            expect(p.returncode == want, "blk vs the closer golden, not widened by golden noise: %s" % cand, p.stdout)
        s = os.path.join(tmp, "s.tsv")
        for text, why in (("rpx\tx\n", "missing keys"),
                          ("rpx\tx\nprofile\tp\ncap\t500\nexit_swap\t1\ndumps\t1:2:1\n", "cap over 180 s"),
                          ("rpx\tx\nprofile\tp\ncap\t60\nexit_swap\t1\ndumps\t3:9:2\n", "from not a multiple of step"),
                          ("rpx\tx\nprofile\tp\ncap\t60\nexit_swap\t1\ndumps\t2:8:2\nbogus\t1\n", "unknown key"),
                          ("rpx\tx\nrpx\ty\n", "duplicate key"),
                          ("rpx x\n", "no tab")):
            open(s, "w").write(text)
            try:
                smoke_check.parse_spec(s)
                expect(False, "spec refused: " + why)
            except ValueError:
                expect(True, "spec refused: " + why)
        open(s, "w").write("rpx\tcode/a b.rpx\nprofile\tp\ncap\t60\nexit_swap\t9\ndumps\t2:8:2\nenv\tA=1 B='x'\n")
        o = subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "smoke_check.py"), "spec", s],
                           capture_output=True, text=True).stdout
        env = subprocess.run(["bash", "-c", o + "\nprintf '%s|%s|%s' \"$SMOKE_SPEC_RPX\" \"$SMOKE_SPEC_ENV\" \"$SMOKE_SPEC_SWAPS\""],
                             capture_output=True, text=True).stdout
        expect(env == "code/a b.rpx|A=1 B='x'|2,4,6,8", "spec export is shell safe", env)


if __name__ == "__main__":
    test_units()
    test_end_to_end()
    print("%d failure(s)" % len(FAILS))
    sys.exit(1 if FAILS else 0)

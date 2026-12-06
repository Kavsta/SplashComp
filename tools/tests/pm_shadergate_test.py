#!/usr/bin/env python3
# Unit test for tools/pm_shadergate.py (csshaderlist S4) on synthetic logs only.
import os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(HERE)
sys.path.insert(0, TOOLS)
import pm_shadergate as g  # noqa: E402

fails = 0


def expect(cond, what, lines=None):
    global fails
    if not cond:
        fails += 1
        print("FAIL:", what)
        for line in lines or []:
            print("   ", line)


PREP_OK = """SHADER-LIST-CONFIG profile list=/r/configs/t/t.nwpl
SHADER-PREPARE-SCAN ran=1 skipped=0 ms=2100 files=48 archives=48 archive_errors=0 ps_catalog=775 vs_translated=120 vs_cached=0 sig_records=300 sig_matched=290 index=120 failures=0
SHADER-PREWARM-LIST list ok entries=420 merged=430 active=410 stage_index=120
SHADER-PREWARM-LIST built=410 staged=400 skipped=0 failed=0 ps_exact=300 unresolved_vs=0 unresolved_ps=0 unresolved_legacy=0
SHADER-PREWARM entries=410 built=410 skipped=0 failed=0 hold=1 ms=9000 opt_runs=0 opt_cache=1
SHADER-PREPARE scan_ms=2100 prewarm_ms=9000 total_ms=11100 hold=1
SHADER-FIRSTFRAME ms=11300
"""
GAME_OK = """SHADER-LIVE-COUNT translate=0 pipeline=0 async=0 stalls=0 stall_ms=0 swap=600 at=periodic
SHADER-LIVE-COUNT translate=0 pipeline=0 async=0 stalls=0 stall_ms=0 swap=5450 at=exit-swap
"""

ok, lines = g.judge_prepare(PREP_OK)
expect(ok, "clean prepare passes", lines)
expect(any("allowlist: 0 entries, allowed total 0" in l for l in lines), "allowlist count always printed", lines)
expect(any("11100 ms" in l for l in lines), "card time reported", lines)

ok, lines = g.judge_prepare(PREP_OK.replace("list ok entries=420 merged=430 active=410",
                                            "list refused: pipeline key version 3 != 2"))
expect(not ok and any("list refused" in l for l in lines), "refused list fails", lines)
ok, lines = g.judge_prepare("\n".join(l for l in PREP_OK.splitlines() if "list ok" not in l))
expect(not ok, "no list loaded fails", lines)
ok, lines = g.judge_prepare(PREP_OK.replace("skipped=0 failed=0 ps_exact", "skipped=0 failed=2 ps_exact"))
expect(not ok, "failed list builds fail", lines)
ok, lines = g.judge_prepare(PREP_OK.replace("skipped=0 failed=0 ps_exact", "skipped=3 failed=0 ps_exact")
                            .replace("unresolved_legacy=0", "unresolved_legacy=0 staged_cached=0 ms_load=1 ms_build=2 "
                                     "ms_build_staged=3 deadline_skipped=2 cancelled=1"))
expect(not ok and any("3 list entries skipped (2 cut by the prewarm deadline, 1 cancelled by a quit)" in l for l in lines),
       "a cut prewarm fails and says why", lines)
ok, lines = g.judge_prepare(PREP_OK.replace("unresolved_legacy=0", "unresolved_legacy=7"))
expect(not ok and any("7 list records unresolved" in l for l in lines), "unresolved fails without an allow row", lines)
ok, lines = g.judge_prepare(PREP_OK.replace("unresolved_legacy=0", "unresolved_legacy=7"),
                            {"prepare_unresolved": (7, "legacy records", "2026-12-05")})
expect(ok and any("allowlist: 1 entry, allowed total 7" in l for l in lines), "allowlisted unresolved passes", lines)
ok, lines = g.judge_prepare(PREP_OK.replace("total_ms=11100 hold=1", "total_ms=11100 hold=0"))
expect(not ok, "prepare without hold fails", lines)
ok, lines = g.judge_prepare("\n".join(l for l in PREP_OK.splitlines() if not l.startswith("SHADER-PREPARE ")))
expect(not ok, "card never completed fails", lines)
ok, lines = g.judge_prepare(PREP_OK.replace("failures=0", 'failures=0 why="refusing to scan"'))
expect(not ok, "refused scan fails", lines)
ok, lines = g.judge_prepare(PREP_OK.replace("ran=1 skipped=0", 'ran=0 skipped=1').replace("failures=0", 'failures=0 why="marker"'))
expect(ok, "a skipped scan (marker) is fine", lines)
ok, lines = g.judge_prepare(PREP_OK.replace("index=120", "variants=6/6 index=120"))
expect(ok, "every register variant rebuilt passes", lines)
ok, lines = g.judge_prepare(PREP_OK.replace("index=120", "variants=4/6 index=120"))
expect(not ok and any("register variants built 4 of 6" in l for l in lines), "a variant the scan did not rebuild fails", lines)
ok, lines = g.judge_prepare(PREP_OK.replace("index=120", "variants=4/6 index=120"),
                            {"prepare_unresolved": (99, "x", "2026-12-06"), "prepare_skipped": (99, "x", "2026-12-06")})
expect(not ok, "a variant miss is never covered by the allowlist", lines)
ok, lines = g.judge_prepare(PREP_OK.replace("ran=1 skipped=0", "ran=0 skipped=1")
                            .replace("index=120", "variants=0/0 index=120").replace("failures=0", 'failures=0 why="marker"'))
expect(ok, "a warm launch (scan skipped, variants 0/0) passes", lines)

ok, lines = g.judge_game(GAME_OK)
expect(ok, "zero live passes", lines)
ok, lines = g.judge_game(GAME_OK + "SHADER-LIVE-COUNT translate=0 pipeline=3 async=0 stalls=3 stall_ms=500 swap=5450 at=exit\n")
expect(not ok and any("3 live pipeline" in l for l in lines), "live pipelines fail (last count line wins)", lines)
ok, lines = g.judge_game(GAME_OK.replace("async=0 stalls=0 stall_ms=0 swap=5450", "async=2 stalls=0 stall_ms=0 swap=5450"))
expect(not ok, "async compiles fail too", lines)
ok, lines = g.judge_game(GAME_OK.replace("translate=0 pipeline=0 async=0 stalls=0 stall_ms=0 swap=5450",
                                         "translate=2 pipeline=0 async=0 stalls=1 stall_ms=40 swap=5450"),
                         {"game_translate": (2, "known", "2026-12-05")})
expect(ok, "allowlisted translates pass", lines)
ok, lines = g.judge_game("no counter here\n")
expect(not ok, "no count line fails (nothing proves zero)", lines)

# review-shader: a run killed after a live compile has only an older periodic count (0): the SHADER-LIVE lines
# after the last count line are added to it
STALE = ("SHADER-LIVE-COUNT translate=0 pipeline=0 async=0 stalls=0 stall_ms=0 swap=600 at=periodic\n"
         "SHADER-LIVE pipeline 0000000100000002 blend=80000000 ms=3 fmt=0000000000000000 raster=0000000000000000\n")
ok, lines = g.judge_game(STALE)
expect(not ok and any("1 live pipeline" in l for l in lines) and any("after the last count line" in l for l in lines),
       "a live pipeline after a stale periodic count fails", lines)
ok, lines = g.judge_game(STALE.replace("SHADER-LIVE pipeline 0000000100000002", "SHADER-LIVE translate 0000000100000002"))
expect(not ok and any("1 live translate" in l for l in lines), "a live translate after the last count fails", lines)
ok, lines = g.judge_game(STALE, {"game_pipeline": (1, "known", "2026-12-06")})
expect(ok, "the allowlist still covers counted + uncounted lines", lines)
ok, lines = g.judge_game("SHADER-LIVE pipeline 0000000100000002 blend=80000000 ms=3\n" + GAME_OK)
expect(ok, "SHADER-LIVE lines before the last count are already in it", lines)
ok, lines = g.judge_game(STALE + "SHADER-LIVE-COUNT translate=0 pipeline=1 async=0 stalls=0 stall_ms=0 swap=900 at=exit\n",
                         {"game_pipeline": (1, "known", "2026-12-06")})
expect(ok, "a line followed by its exit count is counted once", lines)

# several logs: each is judged on its own (a clean log after a failing one cannot hide it)
GAME_BAD = GAME_OK.replace("pipeline=0 async=0 stalls=0 stall_ms=0 swap=5450", "pipeline=2 async=0 stalls=0 stall_ms=0 swap=5450")
for order in ((("a.log", GAME_BAD), ("b.log", GAME_OK)), (("a.log", GAME_OK), ("b.log", GAME_BAD))):
    ok, lines = g.judge_logs("game", list(order))
    expect(not ok and any(l.startswith("a.log: ") for l in lines) and any(l.startswith("b.log: ") for l in lines),
           "a failing game log fails the gate whatever its position", lines)
ok, lines = g.judge_logs("game", [("a.log", GAME_OK), ("b.log", GAME_OK), ("tool.err", "unrelated\n")])
expect(ok, "every log clean passes; a log without SHADER- lines is ignored", lines)
ok, lines = g.judge_logs("game", [("tool.err", "unrelated\n")])
expect(not ok and any("no SHADER- lines" in l for l in lines), "no log with SHADER- lines fails", lines)
PREP_BAD = PREP_OK.replace("skipped=0 failed=0 ps_exact", "skipped=0 failed=2 ps_exact")
ok, lines = g.judge_logs("prepare", [("a.log", PREP_BAD), ("b.log", PREP_OK)])
expect(not ok, "prepare: a failing first run is not hidden by a clean second run", lines)
ok, lines = g.judge_logs("prepare", [("only.log", PREP_OK)])
expect(ok and lines == g.judge_prepare(PREP_OK)[1], "one log: the same lines as before", lines)

with tempfile.TemporaryDirectory() as tmp:
    bad = os.path.join(tmp, "a.tsv")
    open(bad, "w").write("game_pipeline\t3\tno date\n")
    try:
        g.read_allow(bad)
        expect(False, "a row without a date is refused")
    except ValueError:
        pass
    open(bad, "w").write("game_bogus\t3\treason\t2026-12-05\n")
    try:
        g.read_allow(bad)
        expect(False, "an unknown kind is refused")
    except ValueError:
        pass
    # the shell wrapper: title allowlist + exit codes
    log = os.path.join(tmp, "run.log")
    open(log, "w").write(GAME_OK)
    wrapper = os.path.join(TOOLS, "pm_shadergate.sh")
    rc = subprocess.run(["bash", wrapper, "game", "color-splash", log], capture_output=True, text=True)
    expect(rc.returncode == 0 and "allowlist:" in rc.stdout, "wrapper passes a clean log", [rc.stdout, rc.stderr])
    open(log, "w").write(GAME_OK.replace("pipeline=0 async=0 stalls=0 stall_ms=0 swap=5450", "pipeline=1 async=0 stalls=0 stall_ms=0 swap=5450"))
    rc = subprocess.run(["bash", wrapper, "game", "color-splash", tmp], capture_output=True, text=True)
    expect(rc.returncode == 1 and "FAIL" in rc.stdout, "wrapper fails a live compile (run dir form)", [rc.stdout])
    rc = subprocess.run(["bash", wrapper, "game"], capture_output=True, text=True)
    expect(rc.returncode == 2, "wrapper usage exit 2", [rc.stdout])
    runs = os.path.join(tmp, "runs")
    os.makedirs(runs)
    open(os.path.join(runs, "r1.log"), "w").write(GAME_BAD)
    open(os.path.join(runs, "r2.log"), "w").write(GAME_OK)
    rc = subprocess.run(["bash", wrapper, "game", "color-splash", runs], capture_output=True, text=True)
    expect(rc.returncode == 1 and "r1.log: FAIL" in rc.stdout, "wrapper: a run dir with one failing log fails", [rc.stdout])

if fails:
    sys.exit(1)
print("pm_shadergate_test: ok")

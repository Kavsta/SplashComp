#!/usr/bin/env python3
# Unit test for tools/run_pace.py and tools/run_summary.py on a synthetic runner log
# (same line formats as splash_renderer.h FPS / FRAME-SPIKE and gx2_runtime.cpp PACE-STATS).
import os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(HERE)

LOG = """\
FPS nWiiURecomp | 12.0 fps | 83.3 ms | swap 100
PACE-STATS flips/s=12.00 vsync_waits/s=0.00 interval=2 guest_time_ratio=0.500 os_time_reads/s=10 pace_sleep_ms/flip=0.00 idle_sleep_ms/flip=0.00 hist[<20,20-28,28-38,38-52,>=52]=0,0,0,0,12 swap_blocks=0
FPS nWiiURecomp | 30.0 fps | 33.3 ms | swap 4300
PACE-STATS flips/s=30.00 vsync_waits/s=0.00 interval=2 guest_time_ratio=1.000 os_time_reads/s=10 pace_sleep_ms/flip=1.00 idle_sleep_ms/flip=16.00 hist[<20,20-28,28-38,38-52,>=52]=0,0,29,1,0 swap_blocks=0
FRAME-SPIKE swap=4310 ms=60.0
FPS nWiiURecomp | 29.0 fps | 34.5 ms | swap 4450
PACE-STATS flips/s=29.00 vsync_waits/s=0.00 interval=2 guest_time_ratio=0.990 os_time_reads/s=10 pace_sleep_ms/flip=1.00 idle_sleep_ms/flip=15.00 hist[<20,20-28,28-38,38-52,>=52]=0,0,28,0,1 swap_blocks=0
FRAME-SPIKE swap=4460 ms=120.0
FPS nWiiURecomp | 30.0 fps | 33.3 ms | swap 4600
exit 0
"""


def run(script, *args):
    out = subprocess.run([sys.executable, "-I", os.path.join(TOOLS, script), *args],
                         check=True, capture_output=True, text=True).stdout
    return out


def expect(cond, what, out):
    if not cond:
        print("FAIL:", what)
        print(out)
        sys.exit(1)


def main():
    with tempfile.TemporaryDirectory() as d:
        p = os.path.join(d, "run.log")
        with open(p, "w") as f:
            f.write(LOG)
        out = run("run_pace.py", p, "4300")
        expect("last_swap=4600 fps_med=30.0 fps_min=29.0 n=3" in out, "pace fps window", out)
        # only the two PACE-STATS lines inside the window are summed: 0,0,57,1,1 of 59
        expect("= [0, 0, 57, 1, 1] (n=59)" in out, "pace histogram", out)
        expect(">38 ms 3.39 %, >=52 ms 1.69 %" in out, "pace percentages", out)
        expect("spikes>50ms=2 >100ms=1 max=120.0 ms" in out, "pace spikes", out)
        expect("guest_time_ratio min=0.99 max=1.0" in out, "pace ratio", out)
        out = run("run_summary.py", p, "4300")
        expect("swaps_last=4600 fps_med=30.0 fps_min=29.0 fps_max=30.0 n=3" in out, "summary fps", out)
        expect("exit=exit 0 issues=0" in out, "summary exit", out)
    print("run_log_tools_test PASS")


if __name__ == "__main__":
    main()

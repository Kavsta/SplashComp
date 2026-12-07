#!/usr/bin/env python3
# Guard test for tools/pgo-regen.sh: it refuses to run without a generated program, and it
# refuses a work dir that is not git-ignored (profile data must never be committed).
# Synthetic dirs only; nothing is built.
import os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(os.path.dirname(HERE), "pgo-regen.sh")
fails = 0


def expect(cond, what, extra=""):
    global fails
    if not cond:
        fails += 1
        print("FAIL:", what, extra)


def run(env_extra, *args):
    env = dict(os.environ)
    env.pop("NWIIU_GENERATED_PROGRAM", None)
    env.pop("PGO_WORK", None)
    env.update(env_extra)
    return subprocess.run(["bash", SCRIPT, *args], capture_output=True, text=True, env=env)


with tempfile.TemporaryDirectory() as tmp:
    prog = os.path.join(tmp, "program")
    os.mkdir(prog)
    r = run({"NWIIU_GENERATED_PROGRAM": os.path.join(tmp, "missing")}, "game")
    expect(r.returncode == 2 and "generated program not found" in r.stderr, "missing program dir is refused", r.stderr)
    r = run({"NWIIU_GENERATED_PROGRAM": prog, "PGO_WORK": os.path.join(tmp, "work")}, "game")
    expect(r.returncode == 2 and "not git-ignored" in r.stderr, "a work dir outside the ignore rules is refused", r.stderr)
    r = run({})
    expect(r.returncode != 0 and "usage" in r.stderr, "no game argument prints usage", r.stderr)
    text = open(SCRIPT).read()
    expect("-DNWIIU_PGO=gen" in text and "-DNWIIU_PGO=use" in text and "-DNWIIU_LTO=thin" in text,
           "script builds gen, then use + thin")

if fails:
    sys.exit(1)
print("pgo_regen_test: ok")

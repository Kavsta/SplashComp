#!/usr/bin/env python3
# Unit test for tools/run-color-splash-macos.sh: the launcher must leave host
# threads and the async renderer to the profile (cutscene frame drops when it
# forced NWIIU_HOST_THREADS=3 + NWIIU_ASYNC_RENDER=1), still honour an explicit
# opt-in, and keep its other defaults. Fake binary and fake RPX, no game data.
import os, stat, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
LAUNCHER = os.path.join(os.path.dirname(HERE), "run-color-splash-macos.sh")


def launch(tmp, extra_env, launcher_options=(), game_archive=None, runner_options=()):
    binary = os.path.join(tmp, "fake-native")
    with open(binary, "w") as f:
        f.write("#!/bin/sh\nenv | grep '^NWIIU_' | sort\necho ARGS \"$@\"\n")
    os.chmod(binary, os.stat(binary).st_mode | stat.S_IXUSR)
    if game_archive is None:
        game = os.path.join(tmp, "game")
        code = os.path.join(game, "code")
        os.makedirs(code, exist_ok=True)
        open(os.path.join(code, "main.rpx"), "wb").close()
    else:
        game = os.path.join(tmp, game_archive)
        open(game, "wb").close()
    env = {k: v for k, v in os.environ.items() if not k.startswith("NWIIU_")}
    env.update({"NWIIU_NATIVE_BINARY": binary, "NWIIU_SHARED_FONT": "/nonexistent",
                "HOME": tmp})
    env.update(extra_env)
    out = subprocess.run(
        ["bash", LAUNCHER, *launcher_options, game, *runner_options],
        env=env, check=True, capture_output=True, text=True,
    ).stdout
    return dict(line.split("=", 1) for line in out.splitlines() if "=" in line
                and line.startswith("NWIIU_")), out


def expect(cond, what, out):
    if not cond:
        print("FAIL:", what)
        print(out)
        sys.exit(1)


with tempfile.TemporaryDirectory() as tmp:
    env, out = launch(tmp, {})
    expect("NWIIU_HOST_THREADS" not in env, "launcher does not force host threads", out)
    expect("NWIIU_ASYNC_RENDER" not in env, "launcher does not force the async renderer", out)
    expect(env.get("NWIIU_PROFILE") == "color-splash-fast", "profile default kept", out)
    expect(env.get("NWIIU_GPU_BACKEND") == "metal", "Metal default kept", out)
    expect(env.get("NWIIU_FPS_CAP") == "30", "desktop pacing cap defaults to 30", out)
    expect("ARGS" in out and "main.rpx" in out, "game RPX passed to the runner", out)
    args = out.split("ARGS", 1)[1].split()
    budget = int(args[args.index("--max-instructions") + 1])
    expect(budget >= 10**15, "desktop launch budget does not stop a session early", out)

with tempfile.TemporaryDirectory() as tmp:
    archive = "color splash.wua"
    save_root = os.path.join(tmp, "existing saves")
    env, out = launch(tmp, {}, game_archive=archive,
                      runner_options=("--save-root", save_root))
    expect(f"ARGS {os.path.join(tmp, archive)} --max-instructions " in out,
           "WUA path passed directly to the runner", out)
    expect(f"--save-root {save_root}" in out, "save root passed through for WUA launch", out)
    expect(env.get("NWIIU_SHADER_CACHE_DIR") ==
           os.path.join(tmp, "Library", "Caches", "nWiiURecomp", "color-splash", "shaders"),
           "WUA launch reuses the shader cache location", out)

with tempfile.TemporaryDirectory() as tmp:
    env, out = launch(tmp, {"NWIIU_HOST_THREADS": "3", "NWIIU_ASYNC_RENDER": "1"})
    expect(env.get("NWIIU_HOST_THREADS") == "3" and env.get("NWIIU_ASYNC_RENDER") == "1",
           "explicit opt-in is honoured", out)

with tempfile.TemporaryDirectory() as tmp:
    debug_env = {
        "NWIIU_GPU_DRAW_TRACE": "1",
        "NWIIU_SHADER_TRACE": "1",
        "NWIIU_SHADER_DUMP": os.path.join(tmp, "shader dump"),
        "NWIIU_FRAME_DUMP_INTERVAL": "1",
    }
    env, out = launch(tmp, debug_env)
    expect(debug_env.keys().isdisjoint(env), "play clears inherited diagnostics", out)
    env, out = launch(tmp, debug_env, ("--debug-env",))
    expect(all(env.get(key) == value for key, value in debug_env.items()),
           "debug mode retains requested diagnostics", out)
    expect("--debug-env" not in out.split("ARGS", 1)[1],
           "the debug option belongs to the launcher", out)

with tempfile.TemporaryDirectory() as tmp:
    controller_dir = os.path.join(tmp, "Library", "Application Support", "nWiiURecomp")
    os.makedirs(controller_dir)
    mappings = os.path.join(controller_dir, "controllers.txt")
    open(mappings, "w").close()
    with open(os.path.join(controller_dir, "dsu-server.txt"), "w") as f:
        f.write("192.0.2.1:26760")
    env, out = launch(tmp, {"NWIIU_SWAP_PACE": "0"})
    expect("NWIIU_FPS_CAP" not in env, "explicit unpaced runs keep the benchmark override", out)
    expect(env.get("NWIIU_CONTROLLER_MAPPINGS") == mappings, "desktop mapping file discovered", out)
    expect(env.get("NWIIU_DSU_SERVER") == "192.0.2.1:26760", "desktop Wii U address discovered", out)
    env, out = launch(tmp, {"NWIIU_DSU_SERVER": ""})
    expect(env.get("NWIIU_DSU_SERVER") == "", "explicit empty address disables DSU", out)

print("launcher_env_test OK")

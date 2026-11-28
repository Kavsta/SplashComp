#!/bin/bash
# fresh-build-check.sh <git-url|bundle|repo-path> <branch> <new-dir>
# Clean-checkout check: clone into a NEW directory, configure + build the tools, run ctest and,
# when the game RPX paths are given, generate and build the native runners. No build dir is reused.
#   PM_RPX=/path/to/color-splash/code/<main>.rpx     optional: Color Splash generate + native build
#   WWHD_RPX=/path/to/wind-waker-hd/code/<main>.rpx  optional: Wind Waker HD generate + native build
#   J=<jobs> (default 6). Game files stay outside the checkout; nothing here copies them.
# Prints TOOLS_EXIT / CTEST_EXIT / GEN_*_EXIT / NATIVE_*_EXIT lines; logs stay in <new-dir>.
set -u
[ $# -eq 3 ] || { echo "usage: $0 <git-url|bundle|repo-path> <branch> <new-dir>"; exit 1; }
SRC=$1 BR=$2 D=$3
[ -e "$D" ] && { echo "$D exists: refusing"; exit 2; }
BREW=$(brew --prefix)
export PKG_CONFIG_PATH="$(brew --prefix shaderc)/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
R=(-DCMAKE_BUILD_TYPE=Release "-DOPENSSL_ROOT_DIR=$(brew --prefix openssl@3)" "-DCMAKE_PREFIX_PATH=$BREW")
J=${J:-6}
date; git clone -q -b "$BR" "$SRC" "$D" && cd "$D" || exit 3
D=$(pwd)
echo "HEAD $(git rev-parse HEAD) $(git log -1 --format=%s)"; git status --short | head
echo "== tools"; s=$SECONDS
cmake -S . -B build "${R[@]}" > cfg.log 2>&1 && cmake --build build -j"$J" > tools.log 2>&1
echo "TOOLS_EXIT $? $((SECONDS-s))s"; grep -E "error:" tools.log | head
echo "== ctest"; s=$SECONDS; ctest --test-dir build -j4 > ctest.log 2>&1
echo "CTEST_EXIT $? $((SECONDS-s))s"; grep -E "tests passed|tests failed|\(Failed\)|Not Run|\*\*\*" ctest.log | head -20
native() { # <name> <config> <rpx> <prefix> <target>
    echo "== generate $1"
    ./build/nWiiURecomp/nwiiu-recompile --config "configs/$2" "$3" "export/$1" > "gen-$1.log" 2>&1
    echo "GEN_$1_EXIT $?"
    echo "== native $1"; s=$SECONDS
    cmake -S . -B "build/$1" "${R[@]}" "-DNWIIU_GENERATED_PROGRAM=$D/export/$1" "-DNWIIU_GENERATED_PREFIX=$4" \
        > "cfg-$1.log" 2>&1 && cmake --build "build/$1" --target "$5" -j"$J" > "native-$1.log" 2>&1
    echo "NATIVE_$1_EXIT $? $((SECONDS-s))s"; grep -E "error:" "native-$1.log" | head
    ls -la "build/$1/$5"
}
[ -n "${PM_RPX:-}" ] && native color-splash color-splash.toml "$PM_RPX" paper-mario-color-splash paper-mario-color-splash-native
[ -n "${WWHD_RPX:-}" ] && native wwhd wwhd-eu-v0.toml "$WWHD_RPX" wwhd wwhd-native
date; echo DONE

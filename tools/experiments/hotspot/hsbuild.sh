#!/bin/bash
# hsbuild.sh <tree under ~/wiiu/hotspot> [gen args...]: tools + regenerate + native game exe, nice -j4, gated by hsgate.sh.
# Uses the "all" target of build/color-splash so the game exe name is not in our command line (other agents grep for it).
# LINES=1 adds -gline-tables-only (needed by hspc.py/hsmap.py; +1.4 GB of objects). Prints the exe sha256.
export PATH=/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin
D=$HOME/wiiu/hotspot/$1; shift; cd $D || exit 3
export PKG_CONFIG_PATH="$(brew --prefix shaderc)/lib/pkgconfig"
R=(-DCMAKE_BUILD_TYPE=Release "-DOPENSSL_ROOT_DIR=$(brew --prefix openssl@3)" "-DCMAKE_PREFIX_PATH=/opt/homebrew")
[ "${LINES:-0}" = 1 ] && R+=("-DCMAKE_CXX_FLAGS=-gline-tables-only")
J=${J:-4}; date
[ -e build/CMakeCache.txt ] || cmake -S . -B build -G Ninja "${R[@]}" > cfg.log 2>&1
nice ninja -C build -j$J > tools.log 2>&1; echo "TOOLS_EXIT $?"
nice ctest --test-dir build -j4 > ctest.log 2>&1; echo "CTEST_EXIT $?"; grep -E "tests passed|tests failed" ctest.log
RPX="$HOME/wiiu/Games/Decrypted/Paper Mario Color Splash [Game] [000500001f600b00]/code/main.rpx"
./build/nWiiURecomp/nwiiu-recompile --config configs/color-splash.toml "$@" "$RPX" export/color-splash > gen.log 2>&1; echo "GEN_EXIT $?"
[ -e build/color-splash/CMakeCache.txt ] || cmake -S . -B build/color-splash -G Ninja "${R[@]}" -DNWIIU_GENERATED_PROGRAM=$D/export/color-splash -DNWIIU_GENERATED_PREFIX=paper-mario-color-splash > cfg-cs.log 2>&1
nice ninja -C build/color-splash -j$J all > native.log 2>&1; echo "NATIVE_EXIT $?"; grep -E "error:" native.log | head
ls -la build/color-splash/paper-mario-color-splash-native; shasum -a 256 build/color-splash/paper-mario-color-splash-native
date; echo DONE

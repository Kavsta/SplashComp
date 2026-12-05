#!/bin/bash
# c3build.sh <tree> <tools|reuse:<recompile-bin>> [gen options...]: (tools + ctest) + generate + native Color Splash exe,
# nice -j4, paused (SIGSTOP) while another agent's perf LOCK is held; relinks to the patched SDL; sha in log.
export PATH=/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin
set -u
D=$1; MODE=$2; shift 2; cd $D || exit 3
export PKG_CONFIG_PATH="$(brew --prefix shaderc)/lib/pkgconfig"
R=(-DCMAKE_BUILD_TYPE=Release "-DOPENSSL_ROOT_DIR=$(brew --prefix openssl@3)" "-DCMAKE_PREFIX_PATH=/opt/homebrew")
G=(-G Ninja); J=${J:-4}
foreign_perf() { [ -e $HOME/nps5val/LOCK ] && grep -q "perf" $HOME/nps5val/LOCK && ! grep -q "agent=combo3" $HOME/nps5val/LOCK; }
gated() { # run "$@" in its own process group, stopped while a foreign perf run holds the LOCK
  set -m; nice "$@" & local P=$!; set +m; local S=0
  while kill -0 $P 2>/dev/null; do
    if foreign_perf; then [ $S = 0 ] && { kill -STOP -$P 2>/dev/null; S=1; echo "PAUSE $(date +%H:%M:%S)"; }
    else [ $S = 1 ] && { kill -CONT -$P 2>/dev/null; S=0; echo "RESUME $(date +%H:%M:%S)"; }; fi
    /bin/sleep 3
  done
  wait $P
}
trap 'kill -CONT 0 2>/dev/null' EXIT
date
RPX="$HOME/wiiu/Games/Decrypted/Paper Mario Color Splash [Game] [000500001f600b00]/code/main.rpx"
if [ "$MODE" = tools ]; then
  [ -e build/CMakeCache.txt ] || cmake -S . -B build "${G[@]}" "${R[@]}" > cfg.log 2>&1
  gated cmake --build build -j$J > tools.log 2>&1; echo "TOOLS_EXIT $?"; grep -E "error:" tools.log | head
  gated ctest --test-dir build -j4 > ctest.log 2>&1; echo "CTEST_EXIT $?"; grep -E "tests passed|tests failed|\(Failed\)" ctest.log | head
  REC=./build/nWiiURecomp/nwiiu-recompile
else REC=${MODE#reuse:}; fi
rm -rf export/color-splash
$REC --config configs/color-splash.toml "$@" "$RPX" export/color-splash > gen.log 2>&1; echo "GEN_EXIT $? opts=$*"
[ -e build/color-splash/CMakeCache.txt ] || cmake -S . -B build/color-splash "${G[@]}" "${R[@]}" -DNWIIU_GENERATED_PROGRAM=$D/export/color-splash -DNWIIU_GENERATED_PREFIX=paper-mario-color-splash > cfg-cs.log 2>&1
gated cmake --build build/color-splash --target paper-mario-color-splash-native -j$J > native.log 2>&1; echo "NATIVE_EXIT $?"; grep -E "error:" native.log | head
E=build/color-splash/paper-mario-color-splash-native
OLD=$(otool -L $E | awk '/libSDL3/{print $1}')
[ -n "$OLD" ] && [ "$OLD" != $HOME/wiiu/heapscan/sdlp/lib/libSDL3.0.dylib ] && install_name_tool -change "$OLD" $HOME/wiiu/heapscan/sdlp/lib/libSDL3.0.dylib $E && codesign -f -s - $E 2>/dev/null
otool -L $E | grep SDL
shasum -a 256 $E build/color-splash/libpaper-mario-color-splash-module.dylib 2>/dev/null
grep -c NWIIU_GPU_TIME $E; ls -l $E
date; echo DONE

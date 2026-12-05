#!/bin/bash
# c3run.sh <listfile>: one LOCK hold, at most 3 runs. Line: "<label> <A|B> [ENV=..]" (A/B = exe + arm env from A.env/B.env).
# KIND=perf|diag. Whole route (EXIT_SWAP 5450), NWIIU_GPU_TIME=2 in every run. Fresh copy of the read-only master save per run.
export PATH=/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin
P=$HOME/wiiu/combo3
LK=$HOME/nps5val/LOCK; W=0
FREE=$(df -g $HOME | tail -1 | awk '{print $4}'); [ "$FREE" -ge 15 ] || { echo "disk $FREE GB free, floor 15: no run"; exit 5; }
while :; do
  if [ ! -e $LK ] && [ ! -e $HOME/nps5val/gui/LOCK ] && ! pgrep -f "[c]olor-splash-native .*main.rpx|[w]whd-native .*rpx|[K]yty|[k]yty_|[n]ps5-title|[e]boot.bin" >/dev/null; then
    ( set -C; echo "owner=combo3 agent=combo3 kind=${KIND:-perf} pid=$$ since=$(date +%H:%M:%S) runs=$(awk '{printf "%s ",$1}' $1) purpose=Color Splash combo3 benchmark + GPU time (USER 12-05), ${KIND:-perf}, max 3 runs per hold, ~4 min each" > $LK ) 2>/dev/null && break
  fi
  HP=$(grep -o "pid=[0-9]*" $LK 2>/dev/null | head -1 | cut -d= -f2)
  if [ -n "$HP" ] && kill -0 $HP 2>/dev/null; then
    while kill -0 $HP 2>/dev/null && grep -q "pid=$HP\b" $LK 2>/dev/null; do /bin/sleep 1; W=$((W+1)); [ $W -ge ${WAITLOCK:-7200} ] && break; done
  else /bin/sleep 2; W=$((W+2)); fi
  [ $W -ge ${WAITLOCK:-7200} ] && { echo "LOCK wait timeout: $(cat $LK 2>/dev/null)"; exit 6; }
done
echo "LOCK-TAKEN $(date +%H:%M:%S) waited ${W}s"
SR=""
cleanup() { grep -q "pid=$$ " $LK 2>/dev/null && rm -f $LK; [ -n "$SR" ] && rm -rf $SR; }
trap cleanup EXIT
mkdir -p $P/saves $P/logs $P/frames
[ -d $P/shc ] || cp -cR $HOME/wiiu/heapscan/shc $P/shc
GAME="$HOME/wiiu/Games/Decrypted/Paper Mario Color Splash [Game] [000500001f600b00]"
N=0
while read -r L ARM REST; do
  [ -z "$L" ] && continue; [ "${L:0:1}" = "#" ] && continue
  N=$((N+1)); [ $N -gt 3 ] && { echo "max 3 runs per hold"; break; }
  B=$P/exe$ARM/paper-mario-color-splash-native; AENV=$(cat $P/$ARM.env)
  SR=$P/saves/$L; rm -rf $SR; cp -Rp $HOME/wiiu/from-b2/pm-save-prisma-MASTER-2026-11-29 $SR; chmod -R u+w $SR
  LOG=$P/logs/$L.log
  echo "EXE-SHA $(shasum -a 256 $B | cut -c1-16) MOD-SHA $(shasum -a 256 $(dirname $B)/libpaper-mario-color-splash-module.dylib 2>/dev/null | cut -c1-16) exe=$B label=$L arm=$ARM env=$AENV $REST $(date)" > $LOG
  cd $(dirname $B)
  env NWIIU_PROFILE=color-splash-fast NWIIU_NATIVE_MOVIE=2 NWIIU_NATIVE_MOVIE_MATRIX=bt601_full NWIIU_NATIVE_MOVIE_GAMMA=2.2 \
    NWIIU_SHADER_CACHE=1 NWIIU_SHADER_CACHE_DIR=$P/shc NWIIU_SWAP_PACE_STATS=1 NWIIU_FLIGHTREC=1 \
    NWIIU_HOST_THREADS=0 NWIIU_ASYNC_RENDER=0 NWIIU_FRAME_TIMES=2 NWIIU_FRAME_COST=2 NWIIU_GPU_TIME=2 \
    NWIIU_PAD_SCRIPT_ONLY=1 NWIIU_PAD_SCRIPT=$HOME/wiiu/from-b2/pmb2/prisma-pad6.txt NWIIU_EXIT_SWAP=${EXIT_SWAP:-5450} \
    NWIIU_HAPTICS=0 NWIIU_RUMBLE_SCALE=0 NWIIU_AUDIO=dummy $AENV $REST \
    timeout ${CAP:-330} $B "$GAME/code/main.rpx" --window --max-instructions 100000000000 --save-root $SR >> $LOG 2>&1
  echo "exit $? $(date)" >> $LOG
  rm -rf $SR; SR=""
  echo "$L done: $(tail -1 $LOG)"
  /bin/sleep ${GAP:-5}
done < "$1"
echo "HOLD-DONE $(date)"

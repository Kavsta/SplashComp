#!/bin/bash
# hsrun.sh <label> [ENV=..]  Color Splash prisma-pad6 route on box 3 (cshotspot agent, diag/profile runs).
#  Fresh copy of the read-only from-b2 master save per run. Holds ~/nps5val/LOCK; waits (WAITLOCK s, default 1500) for it.
#  KIND=perf|diag (LOCK text, default diag), AGENT=<name>, CENSUS=0 for speed arms (the census costs two clock reads
#  per import call), BIN=<tree under ~/wiiu/hotspot> (default src), EXE=<path> to run a kept binary.
#  SAMPLE_FROM=<swap> SAMPLE_SECS=<s>: run `sample` on the game for that window (default 3650 / 12; SAMPLE_FROM=0 = off).
export PATH=/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin
L=$1; shift
P=$HOME/wiiu/hotspot; T=$P/${BIN:-src}; B=${EXE:-$T/build/color-splash/paper-mario-color-splash-native}
LK=$HOME/nps5val/LOCK
FREE=$(df -g $HOME | tail -1 | awk '{print $4}'); [ "$FREE" -ge 16 ] || { echo "disk $FREE GB free, floor 15: no run"; exit 5; }
W=0
while :; do
  if [ ! -e $LK ] && [ ! -e $HOME/nps5val/gui/LOCK ] && ! pgrep -f "[c]olor-splash-native .*main.rpx|[w]whd-native .*rpx|[K]yty|[k]yty_|[n]ps5-title|[e]boot.bin" >/dev/null; then
    ( set -C; echo "owner=cshotspot agent=${AGENT:-cshotspot} kind=${KIND:-diag} pid=$$ since=$(date +%H:%M:%S) run=$L purpose=Color Splash guest hot-spot profile (USER 12-05), diag run, 1 run per hold" > $LK ) 2>/dev/null && break
  fi
  HP=$(grep -o "pid=[0-9]*" $LK 2>/dev/null | head -1 | cut -d= -f2)   # wait on the holder PID when the LOCK names one
  if [ -n "$HP" ] && kill -0 $HP 2>/dev/null; then
    while kill -0 $HP 2>/dev/null && grep -q "pid=$HP\b" $LK 2>/dev/null; do /bin/sleep 1; W=$((W+1)); [ $W -ge ${WAITLOCK:-2400} ] && break; done
  else
    /bin/sleep 2; W=$((W+2))
  fi
  [ $W -ge ${WAITLOCK:-2400} ] && { echo "LOCK wait timeout: $(cat $LK 2>/dev/null)"; exit 6; }
done
SR=$P/saves/$L
cleanup() { grep -q "pid=$$ " $LK 2>/dev/null && rm -f $LK; rm -rf $SR; }
trap cleanup EXIT
rm -rf $SR; mkdir -p $P/saves $P/logs $P/samples $P/shc; cp -Rp $HOME/wiiu/from-b2/pm-save-prisma-MASTER-2026-11-29 $SR; chmod -R u+w $SR
GAME="$HOME/wiiu/Games/Decrypted/Paper Mario Color Splash [Game] [000500001f600b00]"
LOG=$P/logs/$L.log
echo "EXE-SHA $(shasum -a 256 $B | cut -c1-16) tree=$T label=$L env=$* $(date)" > $LOG
cd $(dirname $B)
env NWIIU_PROFILE=color-splash-fast NWIIU_NATIVE_MOVIE=2 NWIIU_NATIVE_MOVIE_MATRIX=bt601_full NWIIU_NATIVE_MOVIE_GAMMA=2.2 \
  NWIIU_SHADER_CACHE=1 NWIIU_SHADER_CACHE_DIR=$P/shc NWIIU_SWAP_PACE_STATS=1 NWIIU_FLIGHTREC=1 \
  NWIIU_HOST_THREADS=0 NWIIU_ASYNC_RENDER=0 NWIIU_FRAME_TIMES=2 NWIIU_FRAME_COST=2 NWIIU_GUEST_CENSUS=${CENSUS:-1} \
  NWIIU_PAD_SCRIPT_ONLY=1 NWIIU_PAD_SCRIPT=$HOME/wiiu/from-b2/pmb2/prisma-pad6.txt NWIIU_EXIT_SWAP=${EXIT_SWAP:-4100} \
  NWIIU_HAPTICS=0 NWIIU_RUMBLE_SCALE=0 NWIIU_AUDIO=dummy "$@" \
  timeout ${CAP:-240} $B "$GAME/code/main.rpx" --window --max-instructions 100000000000 --save-root $SR >> $LOG 2>&1 &
TP=$!
SF=${SAMPLE_FROM:-3650}
if [ "$SF" != 0 ]; then
  GP=""
  for i in $(seq 1 600); do
    kill -0 $TP 2>/dev/null || break
    [ -z "$GP" ] && GP=$(pgrep -P $TP | head -1)
    S=$(tail -c 2000 $LOG | grep -a -o "FT swap=[0-9]*" | tail -1 | cut -d= -f2)
    if [ -n "$GP" ] && [ -n "$S" ] && [ "$S" -ge "$SF" ]; then
      echo "SAMPLE-START swap=$S pid=$GP $(date +%H:%M:%S)" >> $LOG.sample-meta
      sample $GP ${SAMPLE_SECS:-12} 1 -file $P/samples/$L.sample.txt > /dev/null 2>&1
      S2=$(tail -c 2000 $LOG | grep -a -o "FT swap=[0-9]*" | tail -1 | cut -d= -f2)
      echo "SAMPLE-END swap=$S2 $(date +%H:%M:%S)" >> $LOG.sample-meta
      break
    fi
    /bin/sleep 0.5
  done
fi
wait $TP
echo "exit $? $(date)" >> $LOG
echo "$L done: $(tail -1 $LOG) $(cat $LOG.sample-meta 2>/dev/null | tr '\n' ' ')"

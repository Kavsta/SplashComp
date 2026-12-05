#!/bin/bash
# hsgate.sh <ninja pid>: cshotspot build gate (box 3 queue rule 12-05): no builds while another agent LOCK says "perf".
# Pauses (SIGSTOP) only OUR ninja + its compiler children while a foreign LOCK is perf (or does not say diag); resumes after.
N=$1; ST=run
while kill -0 $N 2>/dev/null; do
  T=$(cat $HOME/nps5val/LOCK 2>/dev/null)
  if [ -n "$T" ] && ! echo "$T" | grep -q "owner=cshotspot" && ! echo "$T" | grep -qw diag; then W=stop; else W=run; fi
  if [ $W = stop ]; then
    kill -STOP $N 2>/dev/null; for c in $(pgrep -P $N); do kill -STOP $c 2>/dev/null; for g in $(pgrep -P $c); do kill -STOP $g 2>/dev/null; done; done
  elif [ $ST = stop ]; then
    for c in $(pgrep -P $N); do for g in $(pgrep -P $c); do kill -CONT $g 2>/dev/null; done; kill -CONT $c 2>/dev/null; done; kill -CONT $N 2>/dev/null
  fi
  [ $W != $ST ] && echo "$(date +%H:%M:%S) build $W ($T)" >> $HOME/wiiu/hotspot/gate.log
  ST=$W; /bin/sleep 3
done
echo "$(date +%H:%M:%S) ninja gone" >> $HOME/wiiu/hotspot/gate.log

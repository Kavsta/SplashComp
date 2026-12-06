#!/bin/bash
# sample.sh <out>: ~1 s: epoch, game cpu%, MTLCompilerService total cpu%, whole-machine idle%  (top 2nd sample; 100% = 1 core)
o=$1; : > $o
while :; do
  top -l 2 -s 1 -n 40 -o cpu -stats command,cpu 2>/dev/null | awk -v t=$(date +%s) "/^Processes/{n++} n==2 && /^paper-mario/{g+=\$NF} n==2 && /^MTLCompiler/{c+=\$NF} n==2 && /^CPU usage/{idle=\$7} END{print t, g+0, c+0, idle}" >> $o
done

#!/bin/bash
# an.sh <offA> <offB> <on> : per swap stats into cc/vis/out
F=$HOME/wiiu/pmb2-frames; O=$HOME/wiiu/pmb2/cc/vis/out; mkdir -p $O; T=$HOME/wiiu/pmb2/cc/vis/bmpcmp
A=$1 B=$2 C=$3
for f in $F/$A/frame_*.bmp; do s=$(basename $f .bmp); s=${s#frame_}
  [ -f $F/$B/frame_$s.bmp ] && [ -f $F/$C/frame_$s.bmp ] || { echo "swap $s missing in an arm"; continue; }
  echo "swap $s offA-offB: $($T pair $F/$A/frame_$s.bmp $F/$B/frame_$s.bmp $O/h_${A}_${B}_$s.ppm)"
  echo "swap $s offA-on:   $($T pair $F/$A/frame_$s.bmp $F/$C/frame_$s.bmp $O/h_${A}_${C}_$s.ppm)"
  echo "swap $s offB-on:   $($T pair $F/$B/frame_$s.bmp $F/$C/frame_$s.bmp $O/h_${B}_${C}_$s.ppm)"
  echo "swap $s masked:    $($T triple $F/$A/frame_$s.bmp $F/$B/frame_$s.bmp $F/$C/frame_$s.bmp $O/m_${C}_$s.ppm)"
done

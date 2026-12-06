#!/bin/bash
# exp2.sh <label> <mode> <modearg> [env...]: hvrun2 gate run on HVT (default CC) with a CPU sampler; env = extra exe env (XENV)
export PATH=/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin
L=$1 M=$2 A=$3; shift 3; export XENV="$*"
bash $HOME/wiiu/pmb2/cc/sample.sh $HOME/wiiu/pmb2/cc/$L.cpu & S=$!
HVT=${HVT:-CC} bash $HOME/wiiu/pmb2/cc/hvrun2.sh $L $M $A
# stop only this run's sampler (other agents sample their own runs on the
# same box); its last `top -l 2` exits by itself within ~2 s
kill $S; wait $S 2>/dev/null

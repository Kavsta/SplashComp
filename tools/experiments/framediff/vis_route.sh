#!/bin/bash
# vis.sh <label> [extra env]: deterministic-route frame dumps (prisma-pad6, fresh save copy, EXIT_SWAP 4000, every 10th swap 3420..3990 = plaza entry .. fountain)
export PATH=/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin
L=$1; shift
H=$HOME/wiiu/pmb2/VR-src; C=$HOME/wiiu/pmb2/sl/c-vis; mkdir -p $C
CAP=400 INTV=10 bash $HOME/wiiu/pmb2/abrun.sh VR $L NWIIU_SHADER_CACHE_DIR=$C NWIIU_TITLE_CONFIG=$H/configs/color-splash.toml NWIIU_EXIT_SWAP=4000 NWIIU_FRAME_DUMP_FROM=3420 NWIIU_FRAME_DUMP_TO=3990 "$@"
ls $HOME/wiiu/pmb2-frames/$L | wc -l; du -sh $HOME/wiiu/pmb2-frames/$L; grep -E "SHADER-PREPARE|SHADER-LIVE-COUNT|PACE-STATS" $HOME/wiiu/pmb2-frames/$L.log | tail -4

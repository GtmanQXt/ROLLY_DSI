#!/bin/bash
# run2.sh ELF ROOM FRAMES OUTDIR : per-frame instruction counts (pf.so)
S=${ROLLY_SIM:?define ROLLY_SIM}; d=$4/$2; rm -rf $d; mkdir -p $d/save
for f in $S/atk_v31h/*; do case $f in *log*|*/save|*.txt) ;; *) ln -sf $f $d/;; esac; done
M=$(printf "0x%x" $(( 0x$(nm $1 | awk '/ sim_frame_marker/{print $1}') & ~1 )))
cd $d && timeout ${TMO:-900} $S/qemu-src/build/qemu-arm -plugin $S/qplug/pf.so,tick=$M,out=$d/pf.txt $1 data.win $3 save $S/sweep/mash.txt x 0 0:0 $2 > log.txt 2>&1; echo "rc=$?" >> log.txt

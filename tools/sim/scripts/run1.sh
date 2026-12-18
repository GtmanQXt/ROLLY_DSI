#!/bin/bash
# run1.sh ELF ROOM FRAMES OUTDIR
S=${ROLLY_SIM:?define ROLLY_SIM}; d=$4/$2; rm -rf $d; mkdir -p $d/save
for f in $S/atk_v31h/*; do case $f in *log*|*/save|*.txt) ;; *) ln -sf $f $d/;; esac; done
cd $d && timeout ${TMO:-900} $S/qemu-src/build/qemu-arm $1 data.win $3 save $S/sweep/mash.txt x ${EAT:-0} 0:0 $2 > log.txt 2>&1; echo "rc=$?" >> log.txt

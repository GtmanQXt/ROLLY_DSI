#!/bin/bash
# pfdir.sh ELF OUT DIR : pf run in a fresh directory DIR (must not exist)
S=${ROLLY_SIM:?define ROLLY_SIM}
mkdir -p "$3/save"
for f in $S/atk_v31h/*; do case $f in *log*|*/save) ;; *) ln -sf $f "$3/";; esac; done
M=$(printf "0x%x" $(( 0x$(nm $1 | awk '/ sim_frame_marker/{print $1}') & ~1 )))
cd "$3" && $S/qemu-src/build/qemu-arm -plugin $S/qplug/pf.so,tick=$M,out=$2 $1 data.win 17000 save navatk.txt > log.txt 2>&1

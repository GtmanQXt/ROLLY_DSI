#!/bin/bash
# prof.sh ELF ROOM START END TOP : function profile of frames START..END after starting at ROOM
TAGA=${TAGA:-021b1350}; S=${ROLLY_SIM:?define ROLLY_SIM}; ELF=$1; R=$2; a=$3; b=$4
T=$(basename $ELF .elf); cd $S/sim
[ -f $T.arm ] || { ./armranges.sh $ELF > $T.arm; $S/tc/wrap/arm-none-eabi-nm $ELF | awk '$2 ~ /^[tTwW]$/ {print $1}' | sort -u > $T.funcs; }
M=0x$($S/tc/wrap/arm-none-eabi-nm $ELF | grep ' sim_frame_marker' | cut -d' ' -f1)
d=$S/sweep/prt_$R; rm -rf $d; mkdir -p $d/save
for f in $S/atk_v31h/*; do case $f in *log*|*/save|*.txt) ;; *) ln -sf $f $d/;; esac; done
(cd $d && $S/qemu-src/build/qemu-arm -plugin $S/qplug/dsicache_tag.so,tag=0x$TAGA,tick=$M,start=$a,end=$b,arm=$S/sim/$T.arm,funcs=$S/sim/$T.funcs,out=$d/out.txt $ELF data.win $b save $S/sweep/mash.txt x 0 0:0 $R > $d/log.txt 2>&1)
grep -v '^[a-z]' $d/out.txt > $d/o.txt; (echo "frames $((b-a))"; cat $d/o.txt) > $d/o2.txt
python3 $S/sim/tags.py $d/out.txt $((b-a)) ${5:-25}

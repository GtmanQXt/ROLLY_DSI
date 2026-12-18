#!/bin/bash
# batchcmp.sh ELF ROOM... : top-screen images and ms/frame with and without the batch (nobatch.txt)
S=${ROLLY_SIM:?define ROLLY_SIM}
ELF=$1; shift
M=$(printf "0x%x" $(( 0x$(nm $ELF | awk '/ sim_frame_marker/{print $1}') & ~1 )))
run() {
  d=$(mktemp -d -p $S tp.XXXX)
  mkdir -p $d/save
  for f in $S/atk_v31h/*; do case $f in *log*|*/save|*.txt) ;; *) ln -sf $f $d/;; esac; done
  echo "100-400:50" > $d/simtop.txt
  if test "$3" = "n"; then echo 1 > $d/nobatch.txt; fi
  (cd $d && $S/qemu-src/build/qemu-arm -plugin $S/qplug/pf.so,tick=$M,out=$d/pf.txt $ELF data.win 400 save $S/sweep/mash.txt x 0 0:0 $1 > log.txt 2>&1)
  echo $d > $S/tpdir_$2
}
for r in "$@"; do run $r ${r}_b b & run $r ${r}_n n & done
wait
for r in "$@"; do
  a=$(cat $S/tpdir_${r}_b); b=$(cat $S/tpdir_${r}_n)
  python3 -c "
def m(p):
  x=[int(l) for l in open(p)][100:400]; return round(sum(x)/len(x)/62000,1)
print('$r batch',m('$a/pf.txt'),'ms  sin batch',m('$b/pf.txt'),'ms')"
  n=0; for f in $a/top_*.ppm; do n=$((n+1)); cmp -s $f $b/$(basename $f) || echo "  $(basename $f) DISTINTO"; done; echo "  $n imagenes comparadas"
done

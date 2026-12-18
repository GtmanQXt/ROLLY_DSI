#!/bin/bash
# eqchk.sh ROOM FRAMES : frame hash with and without native scripts
S=${ROLLY_SIM:?define ROLLY_SIM}; cd $S/games/ut
d=$(mktemp -d -p $S eqXXXX); mkdir -p $d/a $d/b
A=$($S/regml-static/regml run data.win --headless --frames $2 --seed 1 --save-dir $d/a --start-room $1 --input-script $S/sweep/mash.txt 2>&1 | grep "Frame hash")
B=$(REGML_NO_NATIVE_SCRIPTS=1 $S/regml-static/regml run data.win --headless --frames $2 --seed 1 --save-dir $d/b --start-room $1 --input-script $S/sweep/mash.txt 2>&1 | grep "Frame hash")
[ "$A" = "$B" ] && echo "OK   $1 $A" || echo "DIFF $1 [$A] [$B]"

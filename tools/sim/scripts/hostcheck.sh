#!/bin/bash
S=${ROLLY_SIM:?define ROLLY_SIM}
cd $S/regml-host && make -j4 2>&1 | grep -E "error:" | head -5
ctest 2>&1 | grep "tests passed"
$S/verify.sh $S/vout 2>&1 | tail -1
R=$S/regml-host/regml
cd $S/games/a; for fr in 3000 5000; do rm -rf ${ROLLY_SIM:?define ROLLY_SIM}/games/a/sv; $R run data.win --headless --frames $fr --seed 1 --save-dir sv --input-script play.txt 2>&1 | grep -i "frame hash"; done
cd $S/games/utm; for fr in 10600 12500 14200; do rm -rf ${ROLLY_SIM:?define ROLLY_SIM}/svh; $R run data.win --headless --frames $fr --seed 1 --save-dir $S/svh --input-script nav15.txt 2>&1 | grep -i "frame hash"; done
echo "expect: e6eafcbea3abb8bd c44323bea320515f b485954122656d03 d9f16a05f6341b29 c03609ce69854825 5e14d97c616bde7d"

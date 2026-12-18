#!/bin/bash
# armranges.sh ELF > ranges : address ranges of ARM-mode code from $a/$t/$d mapping symbols
${ROLLY_SIM:?define ROLLY_SIM}/tc/wrap/arm-none-eabi-readelf -sW $1 | awk '{if ($8 ~ /^\$[atd]$/ || $8 ~ /^\$[atd]\./) print $2, substr($8,2,1)}' | sort -u | python3 -c '
import sys
ev = sorted((int(a,16), m) for a, m in (l.split() for l in sys.stdin))
cur = None
for i,(a,m) in enumerate(ev):
    if m == "a":
        end = ev[i+1][0] if i+1 < len(ev) else a+4
        print(f"{a:08x} {end:08x}")
'

#!/bin/bash
# dis.sh NAME : compact disassembly of a code entry
S=${ROLLY_SIM:?define ROLLY_SIM}; D=$S/atk_v31h/data.win
c=$(python3 $S/codeidx.py $D "$1" | awk -v n="$1" '$2==n{print $1}')
echo "## $1 ($c)"
$S/regml-host/regml disasm $D $c --linked 2>&1 | grep -E "^  0x" -A1 | sed -E 's/^  0x([0-9a-f]+)  ([0-9a-f]{4})([0-9a-f]{4})  /\1 [\3] /; s/ reference=0x[0-9a-f]+//; s/reference-kind=0x[0-9a-f]+//; s/^--$//' | paste -sd' ' | sed 's/ \{2,\}/ /g; s/\(variable: "[^"]*"\)/\1\n/g; s/\(function: "[^"]*"\)/\1\n/g; s/\(-> 0x[0-9a-f]*\)/\1\n/g'

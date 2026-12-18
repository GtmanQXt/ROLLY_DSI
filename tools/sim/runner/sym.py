import os
import sys, subprocess, bisect, collections
out, elf = sys.argv[1], sys.argv[2]
top = int(sys.argv[3]) if len(sys.argv) > 3 else 40
nf = int(sys.argv[4]) if len(sys.argv) > 4 else 0
nm = subprocess.run([os.environ['ROLLY_SIM']+'/tc/wrap/arm-none-eabi-nm', '-n', '-C', '--defined-only', elf], capture_output=True, text=True).stdout
syms = []
for line in nm.splitlines():
    p = line.split(' ', 2)
    if len(p) == 3 and p[1] in 'tTwW':
        syms.append((int(p[0], 16) & ~1, p[2]))
syms.sort()
addrs = [a for a, _ in syms]
agg = collections.defaultdict(lambda: [0]*7)
frames = 0
for line in open(out):
    p = line.split()
    if p[0] == 'frames': frames = int(p[1]); continue
    if p[0] in ('incl', 'edge', 'cyc'): continue
    if p[0] == 'other': name = '?other'
    else:
        a = int(p[0], 16); i = bisect.bisect_right(addrs, a) - 1
        name = syms[i][1] if i >= 0 else '?'
    v = list(map(int, p[1:]))
    for k in range(7): agg[name][k] += v[k]
# cost model (cycles): insn 1.2, I-miss 36, D read miss 36, D write to RAM (miss) 6, writeback 16
def cost(v): return v[0]*1.2 + v[1]*36 + v[2]*36 + v[3]*6 + v[4]*16
tot = [sum(v[k] for v in agg.values()) for k in range(7)]
T = cost(tot)
print(f'frames={frames} insns={tot[0]} imiss={tot[1]} drmiss={tot[2]} dwmiss={tot[3]} wb={tot[4]} est_cycles={T:.3e}')
if nf: frames = nf
if frames: print(f'per frame: insns={tot[0]/frames:.0f} est_ms@134MHz={T/frames/134e3:.1f}')
print(f'{"cost%":>6} {"insn%":>6} {"Imiss":>9} {"Drmiss":>9} {"Dwmiss":>9}  function')
for name, v in sorted(agg.items(), key=lambda kv: -cost(kv[1]))[:top]:
    print(f'{100*cost(v)/T:6.2f} {100*v[0]/tot[0]:6.2f} {v[1]:9d} {v[2]:9d} {v[3]:9d}  {name[:120]}')

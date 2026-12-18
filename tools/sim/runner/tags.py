import os
import sys,re
out,nf=sys.argv[1],int(sys.argv[2]); top=int(sys.argv[3]) if len(sys.argv)>3 else 30
names={}
for l in open(os.environ['ROLLY_SIM']+'/games/ut/code.txt'):
    m=re.match(r'\s*code\[(\d+)\] "([^"]+)"',l)
    if m: names[int(m.group(1))]=m.group(2)
names[65535]='(engine: tick/draw/natives fuera de scripts)'; names[65534]='(writer: resto)'; names[65533]='(writer: draw_text_transformed)'; names[65532]='(writer: dsi_subtext_letter)'; names[65531]='(writer: font/color/shake)'; names[65530]='(writer: escala/round/args + nudges)'
t=[]
for l in open(out):
    if l.startswith('tag '):
        _,a,b=l.split(); t.append((int(b),int(a)))
tot=sum(c for c,_ in t)
print(f'total {tot/10/nf/134e3:.1f} ms/frame')
for c,a in sorted(t,reverse=True)[:top]:
    print(f'{100*c/tot:6.2f}% {c/10/nf/134e3:5.2f} ms  {names.get(a,a)}')

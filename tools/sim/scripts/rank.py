import os,re,sys
def load(S):
    K=62000.0; rows={}
    for r in os.listdir(S):
        f=S+'/'+r+'/pf.txt'
        if not os.path.exists(f): continue
        v=[int(x) for x in open(f) if x.strip()][30:]
        if not v: continue
        ms=sorted(x/K for x in v)
        rooms=[m.group(1) for m in re.finditer(r'frame \d+ room (\S+)',open(S+'/'+r+'/log.txt',errors='ignore').read())]
        rows[r]=(sum(ms)/len(ms),ms[int(len(ms)*.9)],rooms[-1] if rooms else '')
    return rows
a=load(sys.argv[1]); b=load(sys.argv[2])
top=sorted(b,key=lambda r:-b[r][0])[:int(sys.argv[3]) if len(sys.argv)>3 else 30]
print("before_avg -> after_avg  (p90)  start -> end")
for r in top: print(f"{a.get(r,(0,0,''))[0]:6.1f} -> {b[r][0]:6.1f} ({b[r][1]:6.1f})  {r} -> {b[r][2]}")

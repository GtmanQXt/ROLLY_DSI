import sys
a=[int(x) for x in open(sys.argv[1])]; b=[int(x) for x in open(sys.argv[2])]
K=62000.0
def ms(v): return v/K
wins=[("entrada combate",14518,14522),("polvo dummy",14775,14791),("ruins3 Toriel",12206,12562),("pellets Flowey",5303,5455),("nombre",1715,2075),("vuelta area1_2",6224,6225),("inicio Flowey",4054,4055)]
for n,s,e in wins:
    A=a[s:e]; B=b[s:e]
    print("%-16s v34 avg=%6.1f max=%6.1f | new avg=%6.1f max=%6.1f"%(n,ms(sum(A)/len(A)),ms(max(A)),ms(sum(B)/len(B)),ms(max(B))))
for nm,x in (("v34",a),("new",b)):
    print(nm,"frames>33ms:",sum(1 for v in x[1:] if v/K>33),"total",sum(x[1:])/K/1000,"s")

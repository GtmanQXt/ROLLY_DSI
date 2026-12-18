import struct,sys
d=open(sys.argv[1],'rb').read()
u32=lambda o:struct.unpack_from('<I',d,o)[0]
s=lambda p:d[p:p+u32(p-4)].decode('latin1')
ch={};o=8
while o<len(d):
    n=d[o:o+4].decode();z=u32(o+4);ch[n]=(o+8,z);o+=8+z
b=ch['CODE'][0];n=u32(b)
for i in range(n):
    nm=s(u32(u32(b+4+4*i)))
    if any(k in nm for k in sys.argv[2:]): print(i,nm)

import struct, sys
p = sys.argv[1]
d = bytearray(open(p, 'rb').read())
phoff, = struct.unpack_from('<I', d, 28); phentsize, phnum = struct.unpack_from('<HH', d, 42)
for i in range(phnum):
    o = phoff + i * phentsize
    t, off, va, pa, fs, ms = struct.unpack_from('<6I', d, o)
    if t == 1 and ms == 0:
        struct.pack_into('<I', d, o, 0)
open(p, 'wb').write(d)

# PROJECT:     LoonieDX
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Print the faulting thread of a 32-bit minidump and the return addresses on its stack
# COPYRIGHT:   Copyright 2026 LoonieDX contributors
import sys; sys.path.insert(0,__import__("os").path.dirname(__import__("os").path.abspath(__file__)))
from minidump import *
D=Dmp(sys.argv[1]); d=D.d; r=D.st[6][1]; tid=struct.unpack_from('<I',d,r)[0]; csz,co=struct.unpack_from('<II',d,r+160)
c=ctx(d,co); print('tid',tid,{k:hex(v) for k,v in c.items()})
print('code',(D.read(c['eip']-48,96) or b'').hex())
for t in D.thr:
    m=ctx(d,t[5]); print('thread',t[0],hex(m['eip']),D.mod(m['eip']))
a=c['esp']; n=0
print('stack', hex(a))
for i in range(int(sys.argv[2]) if len(sys.argv)>2 else 400):
    v=D.u32(a+4*i)
    if v is None: break
    m=D.mod(v)
    if m and m[1]>=0x1000: print(hex(a+4*i),hex(v),m[0],hex(m[1]))

#!/usr/bin/env python3
# Usage: dmpstack.py <64-bit triage dump> <module substring> <image with symbols>: stack values that point into the module
import struct,sys,subprocess,re
d=open(sys.argv[1],'rb').read(); u32=lambda o:struct.unpack_from('<I',d,o)[0]; u64=lambda o:struct.unpack_from('<Q',d,o)[0]
T=0x2000
names=['ServicePack','SizeOfDump','ValidOffset','ContextOffset','ExceptionOffset','MmOffset','UnloadedOffset','PrcbOffset','ProcessOffset','ThreadOffset','CallStackOffset','SizeOfCallStack','DriverListOffset','DriverCount','StringPoolOffset','StringPoolSize']
h={n:u32(T+4*i) for i,n in enumerate(names)}
rsp=u64(0x348+0x98); mods=[]
for i in range(h['DriverCount']):
    o=h['DriverListOffset']+i*0xA0
    if o+0xa0>len(d): break
    n=u32(o); best=None
    e=o+8
    base,size=u64(e+0x30),u32(e+0x40)
    ln=u32(n) if n+4<len(d) else 0
    name=d[n+4:n+4+2*ln].decode('utf-16le','replace') if 0<ln<300 else '?'
    if base>>47==0x1ffff and 0<size<0x8000000 and name.lower().endswith((".sys",".exe",".dll")): mods.append((base,size,name))
def who(v):
    for b,s,n in mods:
        if b<=v<b+s: return n,v-b
s=h['CallStackOffset']; mine=[]
for i in range(0,h['SizeOfCallStack'],8):
    w=who(u64(s+i))
    if w: print('%4x %-24s +%x'%(i,w[0],w[1])); 
    if w and sys.argv[2].lower() in w[0].lower(): mine.append(w[1])
print('mine',[hex(x) for x in mine])

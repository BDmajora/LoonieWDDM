# PROJECT:     LoonieDX
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Read 32-bit minidumps: modules, threads, memory
# COPYRIGHT:   Copyright 2026 LoonieDX contributors
import struct,sys,subprocess,os,bisect
R=os.environ.get('SYM')
class Dmp:
    def __init__(s,f):
        s.d=d=open(f,'rb').read(); _,_,n,rva=struct.unpack_from('<4sIII',d,0); s.st={}
        for i in range(n):
            t,z,r=struct.unpack_from('<III',d,rva+12*i)
            if t: s.st[t]=(z,r)
        s.mods=[]; r=s.st[4][1]; c,=struct.unpack_from('<I',d,r)
        for j in range(c):
            b,sz,cs,tm,nr=struct.unpack_from('<QIIII',d,r+4+108*j); l,=struct.unpack_from('<I',d,nr)
            s.mods.append((b,b+sz,d[nr+4:nr+4+l].decode('utf-16le').split('\\')[-1],tm))
        s.mem=[]
        if 5 in s.st:
            r=s.st[5][1]; c,=struct.unpack_from('<I',d,r)
            for j in range(c):
                a,z,o=struct.unpack_from('<QII',d,r+4+16*j); s.mem.append((a,z,o))
        s.mem.sort()
        s.thr=[]; r=s.st[3][1]; c,=struct.unpack_from('<I',d,r)
        for j in range(c):
            tid,su,pc,p,teb,sa,ssz,so,csz,co=struct.unpack_from('<IIIIQQIIII',d,r+4+48*j); s.thr.append((tid,sa,ssz,so,csz,co))
    def read(s,a,n):
        for b,z,o in s.mem:
            if b<=a and a+n<=b+z: return s.d[o+a-b:o+a-b+n]
        for t in s.thr:
            if t[1]<=a and a+n<=t[1]+t[2]: return s.d[t[3]+a-t[1]:t[3]+a-t[1]+n]
    def u32(s,a):
        x=s.read(a,4); return struct.unpack('<I',x)[0] if x else None
    def mod(s,a):
        for b,e,n,t in s.mods:
            if b<=a<e: return n,a-b,t
def ctx(d,off):
    v=struct.unpack_from('<I',d,off)[0]
    g=struct.unpack_from('<14I',d,off+0x8c)
    return dict(zip('gs fs es ds edi esi ebx edx ecx eax ebp eip cs efl'.split(),g),esp=struct.unpack_from('<I',d,off+0xc4)[0])

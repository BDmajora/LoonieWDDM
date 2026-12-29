# PROJECT:     LoonieDX
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     gdb script: user stacks of the processes named in PROC=a.exe,b.exe
# COPYRIGHT:   Copyright 2026 LoonieDX contributors
import gdb,struct,subprocess,json,sys
import os
S=os.environ['LDX_WORK']; SY=os.environ['LDX_OUT64']+'/symbols/'
gdb.execute('set pagination off'); gdb.execute('set confirm off')
base=int(open(S+'/kbase').read(),16)
gdb.execute('symbol-file -o %#x %sntoskrnl.exe'%(base-0x400000,SY))
gdb.execute('target remote %s/gdb.sock'%S)
inf=gdb.selected_inferior()
def rd(a,n): return bytes(inf.read_memory(a,n))
def q(a): return struct.unpack('<Q',rd(a,8))[0]
E=lambda s:int(gdb.parse_and_eval(s))
off=lambda t,f:E('(long)&((%s*)0)->%s'%(t,f))
mods=[]
h=E('(long)&PsLoadedModuleList')&(2**64-1); p=q(h)
while p!=h:
    b=q(p+0x30); sz=struct.unpack('<I',rd(p+0x40,4))[0]; l=struct.unpack('<H',rd(p+0x58,2))[0]; n=rd(q(p+0x60),l).decode('utf-16le'); mods.append((b,b+sz,n)); p=q(p)
AL=off('struct _EPROCESS','ActiveProcessLinks'); TH=off('struct _EPROCESS','ThreadListHead'); NM=off('struct _EPROCESS','ImageFileName')
TL=off('struct _ETHREAD','ThreadListEntry')
KS=off('struct _KTHREAD','KernelStack'); SB=off('struct _KTHREAD','InitialStack'); ST=off('struct _KTHREAD','State'); WR=off('struct _KTHREAD','WaitReason')
SU=off('struct _KTHREAD','SuspendCount')

import os
WANT=os.environ['PROC'].split(',')
def phys(on): gdb.execute('maintenance packet Qqemu.PhyMemMode:%d'%on,to_string=True)
CR=off('struct _KPROCESS','DirectoryTableBase'); TF=off('struct _KTHREAD','TrapFrame'); PB=off('struct _EPROCESS','Peb')
RS=off('struct _KTRAP_FRAME','Rsp'); RI=off('struct _KTRAP_FRAME','Rip')
def pg(cr3,va):
    t=cr3&0xffffffffff000
    for lv in (39,30,21,12):
        e=q(t+((va>>lv)&511)*8)
        if not e&1: return None
        t=e&0xffffffffff000
        if lv in (30,21) and e&0x80: return (t&~((1<<lv)-1))|(va&((1<<lv)-1)&~0xfff)
    return t
def ur(cr3,va,n):
    r=b''
    while n:
        p=pg(cr3,va); k=min(n,0x1000-(va&0xfff))
        if p is None: return r
        r+=rd(p+(va&0xfff),k); va+=k; n-=k
    return r
U=lambda c,a:struct.unpack('<Q',ur(c,a,8))[0]
out=[]
h=E('(long)&PsActiveProcessHead')&(2**64-1); p=q(h); L=[]
while p!=h:
    e=p-AL; n=rd(e+NM,15).split(b'\0')[0].decode(errors='replace')
    if n in WANT:
        t=q(e+TH); T=[]
        while t!=e+TH:
            f=q(t-TL+TF); T.append((t-TL,q(f+RI),q(f+RS))); t=q(t)
        L.append((n,q(e+CR),q(e+PB),T))
    p=q(p)
phys(1)
for n,cr,peb,T in L:
    m=[]; ld=U(cr,peb+0x18); x=U(cr,ld+0x10)
    while x!=ld+0x10:
        nl=struct.unpack('<H',ur(cr,x+0x58,2))[0]; m.append((U(cr,x+0x30),struct.unpack('<I',ur(cr,x+0x40,4))[0],ur(cr,U(cr,x+0x60),nl).decode('utf-16le','replace'))); x=U(cr,x)
    for T_,ip,sp in T:
        fr=[]; d=struct.pack('<Q',ip)+ur(cr,sp,0x3000)
        for i in range(0,len(d)-7,8):
            v=struct.unpack_from('<Q',d,i)[0]
            for b,sz,nm in m:
                if b+0x1000<=v<b+sz:
                    c=ur(cr,v-7,7)
                    if i==0 or len(c)==7 and (c[2]==0xe8 or 0xff in c): fr.append((nm,v-b))
                    break
        out.append((n,hex(T_),0,0,0,fr))
phys(0)
json.dump(out,open(S+'/threads.json','w')); print(len(out))

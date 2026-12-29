# PROJECT:     LoonieDX
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     gdb script: every thread of every process with the return addresses on its kernel stack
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
out=[]
h=E('(long)&PsActiveProcessHead')&(2**64-1); p=q(h)
while p!=h:
    e=p-AL; n=rd(e+NM,15).split(b'\0')[0].decode(errors='replace')
    t=q(e+TH)
    while t!=e+TH:
        T=t-TL; ks=q(T+KS); sb=q(T+SB); fr=[]
        try:
            d=rd(ks,min(sb-ks,0x6000)) if 0<sb-ks else b""
            for i in range(0,len(d)-7,8):
                v=struct.unpack_from('<Q',d,i)[0]
                for b,en,m in mods:
                    if b+0x1000<=v<en:
                        try: c=rd(v-7,7)
                        except gdb.error: fr.append((m,v-b)); break
                        if c[2]==0xe8 or c[5]==0xff or c[4]==0xff or c[1]==0xff or c[0]==0xff or c[3]==0xff: fr.append((m,v-b))
                        break
        except (gdb.error,ValueError): pass
        out.append((n,hex(T),rd(T+ST,1)[0],rd(T+WR,1)[0],rd(T+SU,1)[0],fr)); t=q(t)
    p=q(p)
json.dump(out,open(S+'/threads.json','w'))
print(len(out),'threads',len(mods),'modules')

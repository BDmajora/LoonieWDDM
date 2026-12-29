# PROJECT:     LoonieDX
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Backtrace a stopped kernel through the QEMU monitor, no gdb needed
# COPYRIGHT:   Copyright 2026 LoonieDX contributors
# ksym.py <vm dir>/r2 <cpu> <rip> <rsp> [qwords]: backtrace a stopped kernel through the monitor
import socket,json,sys,os,struct,subprocess
R=(os.environ['LDX_OUT64']+'/symbols/'); T=os.environ['PWD']+'/ks.bin'
s=socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]+'/qmp'); f=s.makefile('rw'); f.readline()
def c(x,**a):
    f.write(json.dumps({'execute':x,'arguments':a})+'\n'); f.flush()
    while True:
        r=json.loads(f.readline())
        if 'return' in r or 'error' in r: return r
c('qmp_capabilities'); cpu=int(sys.argv[2])
def rd(a,n):
    r=c('memsave',**{'val':a if a<1<<63 else a-(1<<64),'size':n,'filename':T,'cpu-index':cpu})
    if 'error' in r: r=c('human-monitor-command',**{'command-line':'cpu %d'%cpu}); r=c('human-monitor-command',**{'command-line':'memsave 0x%x %d "%s"'%(a,n,T)}); 
    if r.get('return') not in ({},''): return None
    return open(T,'rb').read()
imgs={}
for n in ('win32k.sys','dxgkrnl.sys','ntoskrnl.exe','cdd.dll'):
    if os.path.exists(R+n):
        d=open(R+n,'rb').read(); e=struct.unpack('<I',d[0x3c:0x40])[0]; k=struct.unpack('<H',d[e+6:e+8])[0]; o=e+24+struct.unpack('<H',d[e+20:e+22])[0]
        imgs[n]=(d,[struct.unpack('<8sIIII',d[o+40*i:o+40*i+24]) for i in range(k)],struct.unpack('<I',d[e+0x50:e+0x54])[0])
mods={}; miss=set()
def sym(a):
    for b,(z,n) in mods.items():
        if b<=a<b+z: return n,a-b
    p=a&~0xfff
    if p in miss: return None
    m=rd(p,4096)
    if m:
        for n,(d,secs,z) in imgs.items():
            for nm,vs,va,rs,ro in secs:
                for off in range(0,rs,4096):
                    x=d[ro+off:ro+off+4096]
                    if len(x)==4096 and x[256:260]==m[256:260] and sum(i==j for i,j in zip(x,m))>3300:
                        mods[p-va-off]=(z,n); print('#',n,hex(p-va-off)); return n,a-(p-va-off)
    miss.add(p); return None
def show(a,t):
    r=sym(a)
    if not r: return
    n,o=r; q=subprocess.run([os.environ['LDX_SYMBOLIZER'],'--obj='+(os.environ['LDX_OUT64']+'/symbols/')+n,'--relative-address','-s','0x%x'%(o-(t!='RIP'))],capture_output=True,text=True).stdout.split('\n')
    print(t,' <- '.join('%s %s'%(q[i],q[i+1]) for i in range(0,len(q)-2,2)))
rip=int(sys.argv[3],16); rsp=int(sys.argv[4],16); show(rip,'RIP'); N=int(sys.argv[5]) if len(sys.argv)>5 else 1200
for k in range(0,N*8,4096):
    b=rd(rsp+k,min(4096,N*8-k))
    if not b: break
    for i in range(0,len(b)-7,8):
        v=struct.unpack('<Q',b[i:i+8])[0]
        if 0xffff800000000000<=v<0xffff800008000000 or 0xfffff80030000000<=v<0xfffff80034000000:
            w=rd(v-7,7)
            if w and (w[2]==0xe8 or w[5]==0xff or w[4]==0xff or w[1]==0xff or w[0]==0xff): show(v,'+%x'%(k+i))

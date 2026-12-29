# PROJECT:     LoonieDX
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     gdb script: find the kernel in memory and store its base for the other scripts
# COPYRIGHT:   Copyright 2026 LoonieDX contributors
import gdb,struct
gdb.execute('set pagination off'); gdb.execute('set architecture i386:x86-64')
gdb.execute('target remote %s/gdb.sock'%__import__('os').environ['LDX_WORK'])
inf=gdb.selected_inferior()
def rd(a,n): return bytes(inf.read_memory(a,n))
def q(a): return struct.unpack('<Q',rd(a,8))[0]
a=0xfffff80032323000
base=None
for i in range(0x4000):
    p=a-i*0x1000
    try: h=rd(p,2)
    except gdb.error: continue
    if h==b'MZ':
        try:
            e=struct.unpack('<I',rd(p+0x3c,4))[0]
            if e<0x1000 and rd(p+e,4)==b'PE\0\0': base=p;break
        except gdb.error: pass
print('base',hex(base))
E=struct.unpack('<I',rd(base+0x3c,4))[0]; print('preferred now',hex(q(base+E+24+24)))
open(__import__('os').environ['LDX_WORK']+'/kbase','w').write(hex(base))

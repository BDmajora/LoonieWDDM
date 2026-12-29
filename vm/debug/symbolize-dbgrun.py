# PROJECT:     LoonieDX
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Add symbols to the output of guest/dbgrun.c
# COPYRIGHT:   Copyright 2026 LoonieDX contributors
import sys,re,subprocess
import os
D=os.environ['LDX_OUT64']+'/_wow64_i386/symbols/'
import os
f,a,b=sys.argv[1],int(sys.argv[2]),int(sys.argv[3])
for l in open(f,errors='replace').read().split('\n')[a-1:b]:
    m=re.match(r'\s*(at|eip|s) (\w+) (\S+)\+(\w+)',l)
    if m and os.path.exists(D+m[3]) :
        o=subprocess.run([os.environ['LDX_SYMBOLIZER'],'--obj='+D+m[3],'--relative-address','--no-inlines','-s','0x%x'%(int(m[4],16)-(m[1]=='s'))],capture_output=True,text=True).stdout.split('\n')
        if o[0]!='??': print(m[1],m[3],o[0],o[1])
    elif not l.startswith(' s'): print(l)

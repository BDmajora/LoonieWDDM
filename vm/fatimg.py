#!/usr/bin/env python3
# PROJECT:     LoonieDX
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Make and read FAT32 disk images for the guest without mounting them
# COPYRIGHT:   Copyright 2026 LoonieDX contributors
"""fatimg.py put IMG MB files... | has IMG name | get IMG dir  : FAT32 image, files in the root; get copies the tree out"""
import sys,os,struct,subprocess
SEC=512
OFF=2048*512
class F:
    def __init__(s,p):
        s.f=open(p,'r+b' if sys.argv[1]=='put' else 'rb'); s.f.seek(OFF); b=s.f.read(512)
        s.spc=b[13]; s.res=struct.unpack_from('<H',b,14)[0]; s.nf=b[16]; s.fsz=struct.unpack_from('<I',b,36)[0]; s.root=struct.unpack_from('<I',b,44)[0]
        s.data=OFF+(s.res+s.nf*s.fsz)*SEC; s.cl=s.spc*SEC; s.f.seek(OFF+s.res*SEC); s.fat=bytearray(s.f.read(s.fsz*SEC))
    def nx(s,c): return struct.unpack_from('<I',s.fat,c*4)[0]&0x0fffffff
    def chain(s,c):
        o=[];n=0
        while 2<=c<0x0ffffff8 and n<2000000: s.f.seek(s.data+(c-2)*s.cl); o.append(s.f.read(s.cl)); c=s.nx(c); n+=1
        return b''.join(o)
    def ls(s,c):
        d=s.chain(c); l={}
        for i in range(0,len(d),32):
            e=d[i:i+32]
            if e[0]==0: break
            if e[0]==0xe5: l={}; continue
            if e[11]==15: l[e[0]&31]=(e[1:11]+e[14:26]+e[28:32]).decode('utf-16le','replace'); continue
            if e[11]&8: l={}; continue
            sn=e[:8].decode('latin-1').rstrip(); x=e[8:11].decode('latin-1').rstrip(); sn=(sn+'.'+x if x else sn).lower()
            nm=''.join(l[k] for k in sorted(l)).split('\0')[0].rstrip('\uffff') if l else sn; l={}
            yield nm,e[11]&16,struct.unpack_from('<H',e,20)[0]<<16|struct.unpack_from('<H',e,26)[0],struct.unpack_from('<I',e,28)[0]
    def get(s,c,out):
        os.makedirs(out,exist_ok=True)
        for n,d,cl,sz in s.ls(c):
            if n in('.','..','System Volume Information') or '/' in n: continue
            if d: s.get(cl,os.path.join(out,n))
            else: open(os.path.join(out,n),'wb').write(s.chain(cl)[:sz] if cl else b'')
def put(img,mb,files):
    open(img,'wb').truncate(int(mb)<<20); subprocess.run(['/usr/sbin/mkfs.vfat','-F','32','--offset','2048','-h','2048',img,str((int(mb)-1)*1024)],check=True,stdout=subprocess.DEVNULL)
    m=open(img,'r+b'); m.seek(446); m.write(struct.pack('<B3sB3sII',0,b'\xfe\xff\xff',12,b'\xfe\xff\xff',2048,(int(mb)-1)*2048)); m.seek(510); m.write(b'\x55\xaa'); m.close(); s=F(img); nc=3; ents=b''
    for k,p in enumerate(files):
        b=open(p,'rb').read(); n=max(1,(len(b)+s.cl-1)//s.cl); c=nc; nc+=n
        for j in range(c,c+n): struct.pack_into('<I',s.fat,j*4,j+1 if j<c+n-1 else 0x0fffffff)
        s.f.seek(s.data+(c-2)*s.cl); s.f.write(b); sn=(b'F%07d'%k)+b'   '; ck=0
        for ch in sn: ck=((ck&1)<<7)+(ck>>1)+ch&255
        u=os.path.basename(p)+'\0'; u=u if (len(u)-1)%13 else u[:-1]; u=[u[i:i+13] for i in range(0,len(u),13)]
        for i in range(len(u),0,-1):
            w=u[i-1].encode('utf-16le').ljust(26,b'\xff'); ents+=bytes([i|(64 if i==len(u) else 0)])+w[:10]+b'\x0f\0'+bytes([ck])+w[10:22]+b'\0\0'+w[22:26]
        ents+=sn+b'\x20'+b'\0'*8+struct.pack('<HHHHI',c>>16,0,0x5a21,c&65535,len(b))
    n=(len(ents)+32+s.cl-1)//s.cl; cs=[s.root]+list(range(nc,nc+n-1)); nc+=n-1
    for i,c in enumerate(cs): struct.pack_into('<I',s.fat,c*4,cs[i+1] if i+1<len(cs) else 0x0fffffff); s.f.seek(s.data+(c-2)*s.cl); s.f.write(ents[i*s.cl:(i+1)*s.cl].ljust(s.cl,b'\0'))
    for i in range(s.nf): s.f.seek(OFF+(s.res+i*s.fsz)*SEC); s.f.write(s.fat)
    s.f.seek(OFF+SEC+488); s.f.write(b'\xff'*8); s.f.close()
if __name__=='__main__':
    a=sys.argv
    if a[1]=='put': put(a[2],a[3],a[4:])
    elif a[1]=='has': s=F(a[2]); sys.exit(0 if any(n.lower()==a[3].lower() for n,*_ in s.ls(s.root)) else 1)
    else: s=F(a[2]); s.get(s.root,a[3])

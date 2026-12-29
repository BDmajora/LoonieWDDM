import re,sys
# etwcut.py <xml> <out>: one line per event (time, provider:id, fields); drops memory and scheduling noise
out=open(sys.argv[2],'w'); ev=''
with open(sys.argv[1],errors='replace') as f:
    for l in f:
        ev+=l
        if '</Event>' in l:
            p=re.search(r'Provider Name="([^"]*)',ev); t=re.search(r'<EventID>(\d+)',ev); tm=re.search(r'SystemTime="[^"]*T([\d:.]*)',ev); pid=re.search(r'ProcessID="(\d+)',ev)
            k=(p.group(1) if p else '?').split('-')[-1]; i=t.group(1) if t else '?'
            if k=='Core' or i in ('24','25','168','184','259','386','103','1071','428','171','172','252','256','360','516'):
                out.write('%s %s %s:%s %s\n'%(tm.group(1)[:15] if tm else '',pid.group(1) if pid else '',k,i,' '.join(a+'='+b.strip() for a,b in re.findall(r'<Data Name="([^"]*)">([^<]*)',ev))))
            ev=''

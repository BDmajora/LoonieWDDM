# etwerr.py <dxg.xml>: the graphics kernel's own error texts (494) and adapter start failures (549), in order
import re,sys
ev=''
for l in open(sys.argv[1],errors='replace'):
    ev+=l
    if '</Event>' in l:
        i=re.search(r'<EventID>(\d+)',ev)
        if i and i.group(1) in ('494','549'):
            t=re.search(r'SystemTime="[^"]*T([\d:.]*)',ev).group(1)[:15]
            d=dict(re.findall(r'<Data Name="([^"]*)">([^<]*)',ev))
            if i.group(1)=='549': print(t,'START FAILED',d,(re.search(r'<Message>([^<]*)',ev) or [0,''])[1][-90:])
            else: print(t,d.get('EventDescription'),*[hex(int(d.get('EventData%d'%k,'0'))) for k in range(1,5)])
        ev=''

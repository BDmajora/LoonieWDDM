# etwphase.py <dxg.xml> <n>: counts of the graphics kernel's events after each device start; shows those that differ between the last n phases
import re,sys,collections
ph=[collections.Counter()]; ev=[]
for l in open(sys.argv[1],errors='replace'):
    ev.append(l)
    if '</Event>' in l:
        t=''.join(ev); ev=[]
        i=re.search(r'<EventID>(\d+)',t); 
        if not i: continue
        if i.group(1)=='494' and 'StartDevice has completed' in t: ph.append(collections.Counter())
        n=re.search(r'<Task>([^<]*)',t); m=re.search(r'<Task>([^<]*)</Task>\s*<Opcode>([^<]*)',t); k=re.findall(r'<(?:Task|EventName|Opcode)>([^<]*)',t)
        ph[-1][(i.group(1),'/'.join(k))]+=1
print(len(ph),'phases')
keys=set().union(*ph); N=int(sys.argv[2])
rows=[(k,[p[k] for p in ph[-N:]]) for k in keys]
rows.sort(key=lambda r:-max(r[1]))
for k,v in rows:
    if min(v)*4<max(v): print(k,v)

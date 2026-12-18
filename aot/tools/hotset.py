# Methods hot in one profile and not another (-Dzero.profile dumps), e.g. draw against boot.
#   python3 aot/tools/hotset.py <profile a> <profile b>
import sys, collections
def load(f):
    d={}
    for line in open(f):
        if line.startswith('#'): continue
        e,b,rest=line.rstrip('\n').split(' ',2)
        name,size=rest.rsplit(' ',1)
        a=d.setdefault(name,[0,0,int(size)]); a[0]+=int(e); a[1]+=int(b)
    return d
boot=load(sys.argv[1]); bench=load(sys.argv[2])
delta={}
for k,(e,b,s) in bench.items():
    e0,b0,_=boot.get(k,(0,0,0)); de,db=max(0,e-e0),max(0,b-b0)
    if de+db>0: delta[k]=(de,db,s)
def report(title,d):
    items=sorted(d.items(),key=lambda kv:-(kv[1][0]+kv[1][1]))
    tot=sum(e+b for _,(e,b,s) in items)
    print(f'== {title}: {len(items)} methods, {tot:,} events (entries+backedges)')
    acc=0;size=0;marks=[0.5,0.8,0.9,0.95,0.99];i=0
    for n,(k,(e,b,s)) in enumerate(items,1):
        acc+=e+b; size+=s
        while i<len(marks) and acc>=marks[i]*tot:
            print(f'  {int(marks[i]*100)}%: {n} methods, {size:,} bytecode bytes'); i+=1
    pk=collections.Counter()
    for k,(e,b,s) in items:
        c=k.split('.')[0]; parts=c.split('/'); pk['/'.join(parts[:2])]+=e+b
    print('  by package:',', '.join(f'{p} {v*100/tot:.1f}%' for p,v in pk.most_common(8)))
    print('  top:')
    for k,(e,b,s) in items[:12]: print(f'   {e:>10,} {b:>10,} {k[:110]}')
report('boot (hello+mount)',boot)
report('frames (bench minus boot: 40 frames)',delta)

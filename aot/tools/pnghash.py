# Short hashes of every PNG in an NRP log: frames identical across builds have identical hashes.
#   python3 aot/tools/pnghash.py <log>...
import sys,re,json,hashlib
for f in sys.argv[1:]:
    hs=[]
    for line in open(f,errors='replace'):
        if '"png"' not in line: continue
        try: j=json.loads(line[line.index('{'):])
        except Exception: continue
        def walk(o):
            if isinstance(o,dict):
                for k,v in o.items():
                    if k=='png' and isinstance(v,str): hs.append(hashlib.sha256(v.encode()).hexdigest()[:8])
                    else: walk(v)
            elif isinstance(o,list):
                for v in o: walk(v)
        walk(j)
    print(f.split('/')[-1], len(hs), ' '.join(hs))

# The Java time per frame of an NRP log: median of each "frames" answer (first 2 frames skipped).
#   python3 aot/tools/frames.py <log>...
import json,sys,statistics as st
for f in sys.argv[1:]:
    res=[]
    for line in open(f):
        if line.startswith('NRP ') and '"bench"' in line:
            m=json.loads(line[4:]); j=m['javaMs'][2:]  # skip 2 warm-up frames
            res.append(f"{m['anim']} median {st.median(j):.1f} ms (min {min(j):.1f})")
    print(f, '; '.join(res))

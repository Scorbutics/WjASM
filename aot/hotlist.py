# The hot set: methods covering <share> of the events of a profile (or of bench minus boot).
#   python3 aot/hotlist.py <share> <bench profile> [<boot profile>] > list
import sys
def load(f):
    d = {}
    for line in open(f):
        if line.startswith('#'): continue
        e, b, rest = line.rstrip('\n').split(' ', 2)
        name = rest.rsplit(' ', 1)[0]
        a = d.setdefault(name, [0, 0]); a[0] += int(e); a[1] += int(b)
    return d
share = float(sys.argv[1]); bench = load(sys.argv[2]); boot = load(sys.argv[3]) if len(sys.argv) > 3 else {}
w = {k: max(0, e - boot.get(k, [0, 0])[0]) + max(0, b - boot.get(k, [0, 0])[1]) for k, (e, b) in bench.items()}
items = sorted((x for x in w.items() if x[1] > 0), key=lambda x: -x[1])
tot = sum(v for _, v in items); acc = 0
for k, v in items:
    if acc >= share * tot: break
    acc += v
    print(k)

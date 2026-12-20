#!/usr/bin/env python3
"""The functions of a WebAssembly module, by size: index, body bytes, name (from the "name" section, if any).
    wasm_funcs.py MODULE.wasm [N]    prints totals and the N largest (default 20); --tsv: every function."""
import sys


def uleb(b, p):
    v = s = 0
    while True:
        x = b[p]; p += 1
        v |= (x & 0x7F) << s; s += 7
        if not x & 0x80:
            return v, p


def functions(path):
    b = open(path, "rb").read()
    p, imported, bodies, names = 8, 0, [], {}
    while p < len(b):
        sid = b[p]; size, p = uleb(b, p + 1); end = p + size
        if sid == 2:  # imports: functions count before the module's own
            n, q = uleb(b, p)
            for _ in range(n):
                for _ in range(2):
                    l, q = uleb(b, q); q += l
                kind = b[q]; q += 1
                if kind == 0: _, q = uleb(b, q); imported += 1
                elif kind == 1: q += 1; f, q = uleb(b, q); _, q = uleb(b, q); q = uleb(b, q)[1] if f & 1 else q
                elif kind == 2: f, q = uleb(b, q); _, q = uleb(b, q); q = uleb(b, q)[1] if f & 1 else q
                elif kind == 3: q += 2
                elif kind == 4: q += 1; _, q = uleb(b, q)
        elif sid == 10:
            n, q = uleb(b, p)
            for _ in range(n):
                s, q = uleb(b, q); bodies.append(s); q += s
        elif sid == 0:
            l, q = uleb(b, p)
            if b[q:q + l] == b"name":
                q += l
                while q < end:
                    k, q = b[q], q + 1; s, q = uleb(b, q); e = q + s
                    if k == 1:
                        n, q = uleb(b, q)
                        for _ in range(n):
                            i, q = uleb(b, q); l, q = uleb(b, q); names[i] = b[q:q + l].decode(errors="replace"); q += l
                    q = e
        p = end
    return [(imported + i, s, names.get(imported + i, "")) for i, s in enumerate(bodies)]


if __name__ == "__main__":
    fs = functions(sys.argv[1])
    if "--tsv" in sys.argv:
        for f in fs: print("%d\t%d\t%s" % f)
        sys.exit()
    total = sum(s for _, s, _ in fs)
    print("%d functions, %.1f MB of code" % (len(fs), total / 1e6))
    for lim in (10_000, 100_000, 500_000):
        big = [s for _, s, _ in fs if s > lim]
        print("  over %7d bytes: %5d functions, %.1f MB" % (lim, len(big), sum(big) / 1e6))
    for i, s, n in sorted(fs, key=lambda f: -f[1])[:int(([a for a in sys.argv[2:] if a.isdigit()] or [20])[0])]:
        print("%10d  %6d  %s" % (s, i, n[:100]))

#!/usr/bin/env python3
"""Compare conformance outputs: oracle.txt translated.txt tests.inc -> one line per failing test."""
import re
import sys

def load(p):
    return {(l.split()[0], l.split()[1]): bytes.fromhex(l.split()[2]) for l in open(p) if l.strip()}

a, b = load(sys.argv[1]), load(sys.argv[2])
desc = dict(re.findall(r'T\((\w+), "(.*)"\)', open(sys.argv[3]).read()))
fails = {}
for key, va in a.items():
    vb = b.get(key)
    if vb is None:
        fails.setdefault(key[0], []).append((key[1], "missing"))
        continue
    regs = []
    for i in range(0, 768, 8):
        if va[i:i + 8] != vb[i:i + 8]:
            r = f"x{i // 8}" if i < 240 else ("flags" if i < 256 else f"v{(i - 256) // 16}.{(i - 256) % 16 // 8}")
            regs.append(f"{r}={va[i:i + 8][::-1].hex()}/{vb[i:i + 8][::-1].hex()}")
    if regs:
        fails.setdefault(key[0], []).append((key[1], " ".join(regs[:3])))
print(f"{len(a) // 4} tests, {len(fails)} differ", file=sys.stderr)
for w, l in sorted(fails.items(), key=lambda kv: desc.get(kv[0], "")):
    print(f"{w} {desc.get(w, '?'):45s} inputs {','.join(k for k, _ in l)}: {l[0][1]}")

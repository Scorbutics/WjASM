#!/usr/bin/env python3
# Summarises a renderer replay's stderr ("[jvm-node] seq N <type> at T ms, answered in M ms"): the total,
# and the median per answer type.   jit/test/replay-stats.py <stderr>...
import re, sys, statistics
for path in sys.argv[1:]:
    by, total, n = {}, 0, 0
    for m in re.finditer(r'\[jvm-node\] seq (\d+) (\w+) at \d+ ms, answered in (\d+) ms', open(path, errors='replace').read()):
        ms = int(m.group(3)); by.setdefault(m.group(2), []).append(ms); total += ms; n += 1
    med = ' '.join(f'{k}={statistics.median(v):.0f}ms(x{len(v)})' for k, v in sorted(by.items(), key=lambda kv: -len(kv[1])))
    print(f'{path}: {n} answers, {total / 1000:.1f} s in all | median {med}')

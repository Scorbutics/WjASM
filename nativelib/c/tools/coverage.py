#!/usr/bin/env python3
"""How much of a translated library ran: the "ecv-coverage" lines a module built with ECV_COVERAGE=1 printed (rt/modules.inc),
against the sizes of the module's functions (wasm_funcs.py) in a module of the same library, with or without counters.
    coverage.py LOG... --module LIB.so.wasm [--name NAME] [--top N]
The counts of the last dump of each log are added (one run per log)."""
import collections
import re
import sys
import os

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wasm_funcs  # noqa: E402

args = sys.argv[1:]
opt = lambda k, d=None: args[args.index(k) + 1] if k in args else d
logs = [a for i, a in enumerate(args) if not a.startswith("--") and (i == 0 or not args[i - 1].startswith("--"))]
name, top = opt("--name"), int(opt("--top", 15))

calls, snaps = collections.Counter(), []
for log in logs:
    dumps = collections.defaultdict(dict)  # dump number -> offset -> calls (a dump is several lines)
    for line in open(log, errors="replace"):
        i = line.find("ecv-coverage ")
        if i < 0: continue
        p = line[i:].split()
        if name and p[1] != name: continue
        for item in p[3:]:
            if not re.fullmatch(r"[0-9a-f]+:[0-9]+", item): continue  # (a line cut short)
            off, n = item.split(":"); dumps[int(p[2])][int(off, 16)] = int(n)
    for d in sorted(dumps): snaps.append((log, d, len(dumps[d])))
    if dumps:
        for off, n in dumps[max(dumps)].items(): calls[off] += n
size, link = {}, None
for _, s, n in wasm_funcs.functions(opt("--module")):
    m = re.search(r"_([0-9a-f]{9,})(\.\w+)*$", n)
    if not m: continue
    a = int(m.group(1), 16); link = link or (a & ~0xFFFFFFF)
    size[a - (a & ~0xFFFFFFF)] = size.get(a - (a & ~0xFFFFFFF), 0) + s
total, ran = sum(size.values()), sum(size.get(o, 0) for o in calls)
print("functions: %d of %d ran (%.1f%%)" % (len(calls), len(size), 100 * len(calls) / max(1, len(size))))
print("code: %.1f MB of %.1f MB ran (%.1f%%)" % (ran / 1e6, total / 1e6, 100 * ran / max(1, total)))
for log, t, n in snaps[-12:]: print("  %s, dump %d: %d functions" % (os.path.basename(log), t, n))
allc = sum(calls.values())
hot = sorted(calls.items(), key=lambda x: -x[1])
acc, k = 0, 0
for k, (o, n) in enumerate(hot, 1):
    acc += n
    if acc >= 0.99 * allc: break
print("calls: %d; 99%% of them in %d functions, %.2f MB" % (allc, k, sum(size.get(o, 0) for o, _ in hot[:k]) / 1e6))
print("largest that ran:")
for o in sorted(calls, key=lambda o: -size.get(o, 0))[:top]: print("  +%x  %8d bytes  %12d calls" % (o, size.get(o, 0), calls[o]))
print("most called:")
for o, n in hot[:top]: print("  +%x  %8d bytes  %12d calls" % (o, size.get(o, 0), n))

#!/usr/bin/env python3
# ab-summary.py <ab-dir>: per site and tier, the median over runs of each run's frame medians
# (javaMs, first 2 frames skipped, as frames.py) and of the first answer; loads listed per run.
import re, sys, statistics, glob, os, subprocess
d = sys.argv[1]
frames = '/tmp/claude-1000/s/930930282619/scratchpad/frames.py'
rows = {}
for log in sorted(glob.glob(os.path.join(d, '*.log'))):
    m = re.match(r'(.+)-(lo|tf)-(\d+)\.log$', os.path.basename(log))
    if not m: continue
    out = subprocess.run([sys.executable, frames, log], capture_output=True, text=True).stdout
    dm = (re.findall(r'draw median ([\d.]+)', out) or [None])[-1]; rm = (re.findall(r'recompose median ([\d.]+)', out) or [None])[-1]  # the warm (last) pass
    err = open(log[:-4] + '.err', errors='replace').read()
    am = re.search(r'answered in (\d+) ms', err)
    rows.setdefault((m[1], m[2]), []).append((float(dm) if dm else None, float(rm) if rm else None, int(am[1]) / 1000 if am else None))
loads = open(os.path.join(d, 'runs.txt')).read() if os.path.exists(os.path.join(d, 'runs.txt')) else ''
med = lambda xs: statistics.median([x for x in xs if x is not None]) if any(x is not None for x in xs) else float('nan')
print('| build | tiers | runs | draw | recompose | first answer |\n| :-- | :-- | --: | --: | --: | --: |')
for (site, tier), v in sorted(rows.items(), key=lambda kv: (kv[0][1], kv[0][0])):
    print(f'| {site} | {"Liftoff only" if tier == "lo" else "default"} | {len(v)} | {med([x[0] for x in v]):.1f} ms | {med([x[1] for x in v]):.1f} ms | {med([x[2] for x in v]):.1f} s |')
print('\nruns (round tier site load-before load-after answer):\n' + loads)

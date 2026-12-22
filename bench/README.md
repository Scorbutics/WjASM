# The bare JVM suite

What the engine is measured and tuned on: plain Java, with no Android, no motu and no app, so that no
optimisation is made for one program.

- `src/Ops.java`: 43 workloads, one kind of bytecode or VM service each (a call, a lock, an allocation, a
  native). They say *what* is slow.
- `src/Programs.java`: 16 programs on the JDK's own code (javac, XML, JSON, regex, streams, big integers,
  threads, a GC under load). They say whether fixing it matters.
- `run.js`: runs them on HotSpot and on a WjASM site, compares every checksum, prints the times.

```bash
node bench/run.js out/snap-plain                               # against HotSpot's C1
node bench/run.js out/before --vs out/after --rounds 5         # two builds, runs alternating
node bench/run.js out/snap-plain --vs-props "-Djit.inline=false" --group ops --only "call-.*"
```

Exit 0: every answer is HotSpot's. 1: a wrong answer, whatever the speed. 2: a run did not finish.

Rules:
- Compare two builds in one command, never with a figure from another day or machine.
- An optimisation is kept for the programs' sake: an `ops` gain that no program shows is worth little, and
  a loss on any program has to be explained.
- Do not edit a workload to suit an optimisation. New ones are welcome.

`bench/compare.sh <before> <after>` does a whole comparison: the first build against itself, for the noise, then both
against HotSpot's C1.

## Where it stands (2026-12-22, evening)

The branch `jit/next` (docs/jit.md, "All of it together") against main's build of that day (`d5db777`), `run.js --vs` with
five rounds, on a cloud machine shared with others (4 threads of a Xeon at 2.1 GHz, Node 24.24). Nothing else of ours ran, but
the host's own speed changed by 10 to 20% during each run; two runs of the programs agree to 0.1%. Every answer is HotSpot's.

| geometric mean | before, times C1's | after, times C1's | after against before | the first build against itself |
| :-- | --: | --: | --: | --: |
| 16 programs, warm | 16.4 | 6.8 | 58% less time (58.2, 58.2) | +4% |
| 16 programs, first run | 8.0 | 6.0 | 25% less (25.7, 24.2) | +1% |
| 43 ops, warm | 11.0 | 2.7 | 76% less | +5% |
| 43 ops, first run | 4.9 | 3.7 | 24% less | +6% |

Warm programs, time against before (two runs): garbage -79 -79, serialization -77 -74, proxies -73 -73, SHA-256 -72 -71,
text formatting -70 -69, JSON -68 -69, collections -67 -68, streams -62 -69, n-queens -64 -63, regex -51 -51, XML -51 -48,
big integers -45 -44, threads -32 -32, javac -27 -28, matrix multiplication -10 -11, gzip -4 -4 (its work is in C).
In first runs only matrix multiplication (-74 -77: one long loop), collections and garbage are beyond the noise in one run or both.

Furthest from C1 now: calls (static 2, virtual and interface 6, lambda 18), method handles 18, `HashMap.get` 10, a list's
iterator 12, JSON 9, serialization 11, javac 11.

No ARM machine and no browser has run it.

## Where it stood (2026-12-22, morning)

One round of 0.2 s per workload on an i7-9750H that was doing other work: good for the order of things,
not for small differences. `out/snap-plain`, JIT on, AOT off, times HotSpot C1's.

| | geometric mean | the furthest |
| :-- | --: | :-- |
| ops, warm | 14.2 | currentThread 678, atomic increment 202, Math functions 123, identityHashCode 108, lambda call 92, recursive call 67, arraycopy of 16 66 |
| programs, warm | 19.2 | JSON 62, serialization 52, threads 50, XML 41, text formatting 40, SHA-256 38, garbage 27 |
| programs, first run | 8.0 | threads 35, JSON 27, collections 20, regex 20, garbage 20 |

The nearest: long arithmetic 1.2, int division 1.3, gzip 2.7 (its work is in C), matrix multiplication 3.1.

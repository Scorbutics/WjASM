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

## Where it stood (2026-12-22)

One round of 0.2 s per workload on an i7-9750H that was doing other work: good for the order of things,
not for small differences. `out/snap-plain`, JIT on, AOT off, times HotSpot C1's.

| | geometric mean | the furthest |
| :-- | --: | :-- |
| ops, warm | 14.2 | currentThread 678, atomic increment 202, Math functions 123, identityHashCode 108, lambda call 92, recursive call 67, arraycopy of 16 66 |
| programs, warm | 19.2 | JSON 62, serialization 52, threads 50, XML 41, text formatting 40, SHA-256 38, garbage 27 |
| programs, first run | 8.0 | threads 35, JSON 27, collections 20, regex 20, garbage 20 |

The nearest: long arithmetic 1.2, int division 1.3, gzip 2.7 (its work is in C), matrix multiplication 3.1.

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
node bench/run.js out/snap-plain --host c2,c1 --seconds 3      # against its full JIT, given time to compile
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

## Against OpenJDK's full JIT (2026-12-23)

The engine of 2026-12-22 (main, `f5f45db`), `--host c2,c1 --rounds 3 --seconds 3`; the interpreter from one round of 1 s, `--host
c2,int`. A cloud machine shared with others (4 threads of a Xeon at 2.1 GHz, Node 24.24), nothing else of ours running
but light work now and then. Every answer is HotSpot's. WjASM's time over HotSpot's, geometric means:

| | C2 (its default) | C1 | -Xint |
| :-- | --: | --: | --: |
| 16 programs, warm | 15.9 | 6.9 | 0.43 |
| 16 programs, first run | 4.2 | 5.6 | 2.7 |
| 43 ops, warm | 6.1 | 2.6 | 0.24 |
| 43 ops, first run | 3.3 | 3.7 | 3.5 |

- Programs against C2, warm: gzip 1.6, garbage 5.9, n-queens 7.5, threads 8.6, matrix multiplication 9.4, streams 12, big integers 13,
  javac 14, collections 19, JSON 19, serialization 19, text formatting 25, regex 27, XML 34, SHA-256 85, proxies 103.
- Ops against C2, warm, the furthest: exception thrown 542, `currentThread` 188, a list's iterator 92, reflection 66, `HashMap.get` 39,
  allocation 24, method handles 21, lambda 14. In the first three C2 leaves next to nothing to run (0.01 to 0.5 ns).
- Give C2 time: with `--seconds 1` it is not done compiling the larger programs. The 16 programs with 10 s each take HotSpot
  6% more time than with 3 (geometric mean, one run: noise), but javac 28 ms instead of 52. WjASM was not given 10 s.
- Unset `JAVA_TOOL_OPTIONS` and `_JAVA_OPTIONS` first: HotSpot would take them, WjASM would not.

**On a phone** (Galaxy S21, Snapdragon 888, Android 15, Chrome 159), the build of 2026-12-22 against the one before, two runs, no
wrong answer:

| time against before | run 1 | run 2 | x86, Chromium |
| :-- | --: | --: | --: |
| 16 programs, warm | -52.8% | -52.5% | -58% |
| 16 programs, first run | -25.3% | -24.8% | -27% |
| 43 ops, warm | -74.4% | -74.6% | -75% |
| 43 ops, first run | -16.7% | -17.9% | -19% |

Its fast cores were held back by heat almost to the end: good for comparing the two builds, not for the phone's top speed. Recursion that starts
interpreted reached 1,000 calls before the browser's stack ended, against 1,250 before; compiled, 2,500 against 1,750. The memory
reorderings only ARM makes never showed in the tests, so the fences against them are not proven by it.

## Jumps, loops and references (2026-12-23)

`jit/map-handles` against main of that day (`02893da`; docs/jit.md, "Jumps, loops and references"): `run.js out/<main> --vs out/<new> --rounds 5
--seconds 0.4`, one run on a cloud machine that stayed steady (4 threads, Node 24.24). Every answer is HotSpot's.

| geometric mean | before, times C1's | after, times C1's | after against before |
| :-- | --: | --: | --: |
| 16 programs, warm | 5.1 | 3.8 | 26% less time |
| 16 programs, first run | 5.7 | 5.5 | 4% less |
| 43 ops, warm | 2.3 | 1.8 | 24% less |
| 43 ops, first run | 3.6 | 3.5 | 1.5% less (noise) |

Warm programs, time against before (and times C1's now): matrix multiplication -46 (2.6), big integers -39 (2.2), collections -35 (2.6), serialization -34
(6.5), SHA-256 -33 (3.1), JSON -30 (4.4), regex -30 (5.2), text formatting -29 (5.2), n-queens -28 (3.0), XML -27 (7.0), threads -24 (1.5), garbage -17
(3.7), streams -11 (4.1), javac -10 (8.9), proxies -9 (noise; 7.0), gzip -1 (1.9).

Ops: `switch` -60, bytes in an array -59, method handles -52 (15 to 7.3), lambda -50, casts -45, `HashMap.get` -24 (9.0 to 6.9), virtual and interface calls -16
to -25. None is slower beyond noise. Not measured on a phone.

## Cheaper calls (2026-12-23)

`jit/next-calls` against main of that day (`54fa7ac`; docs/jit.md, "Cheaper calls"): `run.js out/<main> --vs out/<new> --rounds 5 --seconds 0.6`,
a cloud machine shared with others (4 threads, Node 24.24). Its speed changed by 30% during each run, so three runs, and of each workload
the best of the three: a neighbour only adds time. Every answer is HotSpot's.

| geometric mean | before, times C1's | after, times C1's | after against before | the three runs apart |
| :-- | --: | --: | --: | --: |
| 16 programs, warm | 6.5 | 5.2 | 20% less time | -28, -24, -18 |
| 16 programs, first run | 5.7 | 5.7 | +0.5% (noise) | -17, 0, +7 |
| 43 ops, warm | 2.7 | 2.3 | 14% less | -14, -13, -16 |
| 43 ops, first run | 3.6 | 3.6 | -2% (noise) | +1, -2, -5 |

Warm programs, time against before (and times C1's now): collections -46 (3.9), regex -35 (7.4), threads -30 (2.6), text formatting -28 (6.9),
XML -27 (9.0), proxies -27 (7.2), JSON -27 (6.3), n-queens -19 (4.2), streams -18 (4.7), serialization -17 (9.6), SHA-256 -15 (4.6), garbage -11
(4.5), big integers -4 (3.7), javac -3 (10.3), gzip -3 (1.8), matrix multiplication 0 (4.8). Below 10% is noise here.

Ops: lambda -82 (3.0), list iterator -82 (2.2), `String.equals` -55 (0.7), virtual and interface calls -23 to -29 (4.1 to 5.0), static -25 (1.7),
`HashMap.get` -23 (8.5), recursion -19 (6.9). Method handles are where they were (15). Not measured on a phone.

## Before and after the JIT's tracks (2026-12-22, evening)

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

## Where it stood (2026-12-22, morning)

One round of 0.2 s per workload on an i7-9750H that was doing other work: good for the order of things,
not for small differences. `out/snap-plain`, JIT on, AOT off, times HotSpot C1's.

| | geometric mean | the furthest |
| :-- | --: | :-- |
| ops, warm | 14.2 | currentThread 678, atomic increment 202, Math functions 123, identityHashCode 108, lambda call 92, recursive call 67, arraycopy of 16 66 |
| programs, warm | 19.2 | JSON 62, serialization 52, threads 50, XML 41, text formatting 40, SHA-256 38, garbage 27 |
| programs, first run | 8.0 | threads 35, JSON 27, collections 20, regex 20, garbage 20 |

The nearest: long arithmetic 1.2, int division 1.3, gzip 2.7 (its work is in C), matrix multiplication 3.1.

# Brief: cheaper calls in the JIT (cloud session, the next task)

Asked for by the user on 2026-12-23: two points, in this order, once your current task is done. The rules, the
build, the way to work in parallel and the list for accepting a change are those of
[jit-cloud-brief.md](jit-cloud-brief.md); only what differs is here. Its baseline figures are old: the ones below
replace them.

## Why calls

Once warm, against HotSpot (geometric means, [bench/README.md](../bench/README.md)):

| | C1 | C2 |
| :-- | --: | --: |
| 16 programs | 6.9x | 15.9x |
| 43 operations | 2.6x | 6.1x |

Arithmetic and loops over numbers are near native. Against C1, what is far is calls: lambdas and method handles 18x, a
list's iterator 12x, `HashMap.get` 10x, virtual and interface calls 6x (static ones 2x). JSON, serialization and
javac, 9 to 11x, are full of small calls.

C2 itself is not to be ported. The browser's own compiler already does its low-level half on our wasm, and the
rest relies on leaving optimised code for the interpreter in the middle of a method. Point 2 takes its most useful
idea without that.

## 1. Make a call between compiled methods cheaper

**Measure first.** [jit.md](jit.md) ("All of it together", what is left) says that the frame's setup is likely the larger
part, and that nobody measured it. Split the cost of a call: the frame's setup, finding the target, the checks after
it, references spilled around it. Do it for static, virtual, interface and lambda calls, and report it before you
choose what to change.

Ideas, not decisions:
- a callee that cannot park, throw, call or let a GC run needs no full interpreter frame;
- more callees compiled in place, those with loops or exception handlers included.

Already in the engine: compiled code builds its own frame. Tried and left out: a function of the VM's building
it. That made java.base's wasm 9 MB smaller, but the engine's way takes 13 to 43% less time on programs (jit.md, "Calls
between compiled methods").

## 2. Compile in place the usual target of a virtual or interface call

Record the class of the receiver at each such call. Where one class dominates, compile its method in place, behind a
check of the class. When the check fails, the same compiled code makes the ordinary call, so nothing has to
go back to the interpreter.

To settle, each with a test:
- what recording costs the interpreter and the first run, which must not get slower;
- a limit on the size of the code, and on how deep methods are compiled in place;
- a call site that changes its habits after it was compiled;
- classes loaded later, unloaded, or redefined;
- stack traces, exceptions and monitors, in code compiled in place;
- a thread parked there for a snapshot, and going on in another process. The recorded classes and the code must
  survive a restore, merged modules included.

Watch lambdas, the iterator and `HashMap.get`, then JSON, serialization and javac.

**Not asked for:** doing without the allocation of short-lived objects (escape analysis). It would come after point 2,
if the user wants it.

## On top of the first brief's rules

- `jit/test/fuzz` makes the new cases (receivers of several classes at one call, a class that turns up late) before
  you believe a gain.
- Report with each step, next to the warm times: the first run, java.base's wasm size (143.0 MB for 62,506 methods today),
  and how deep recursion goes. On the phone, recursion that starts interpreted went from 1,250 calls to 1,000 with
  the last engine: not lower.
- Each point has its own `-Djit.<name>=false`, and its own branch, `jit/<topic>`.
- If point 1's measure says that calls are not where the time goes, tell the user, with the figures.

## What the laptop session does

It rebuilds the Android snapshots on your engine, replays the recorded sessions, opens every state and measures on
the phone. Give it a commit when a point is ready. motu's public lagoons run `0135e58` since 2026-12-23: on a laptop a
steady frame takes about 3 ms and a recomposition 7 ms, so a gain there will be small. Phones, heavier apps and the
first use of a screen are what this work is for.

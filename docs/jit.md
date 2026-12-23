# A JIT tier for WjASM: Java bytecode to wasm, at run time

Status (2026-12-21): the default tier. motu's lagoons run on it with AOT off (published on `snap-gl21`;
`snap-gl22` adds the fix for pointers above 2 GB, below). Against CheerpJ, frames take 56–67% less time
and a first visit's first frame comes 2.0 to 7.6 times sooner, measured on 2026-12-23
(README, "Against CheerpJ"). The sections below are dated: the later ones change what the earlier say.
- **Coverage**: every bytecode but `jsr`/`ret`; every method but native and abstract ones. References live in the interpreter frame (bytecode_jit.hpp), so a GC needs no spill code.
  What touches the VM goes through `jit_op`; arrays, arithmetic, floats and branches are inline.
- **Checks**: `jit/test/check.sh <jars>` translates every method of Compose runtime, Compose UI and
  the Kotlin stdlib (29,103), and V8 compiles them all. `jit/test/jvm.sh`: JitProbe (593 answers) and
  JitProbeObjects (82: objects, all field types, virtual/interface/indy calls, arrays, exceptions,
  monitors, floats, a GC with live references) give the host JVM's answers. With AOT off, the JIT
  compiles all 13,764 methods of a run, the JDK's startup included, and the answers are the same.
- **Snapshots**: `jit/test/snap.sh` parks threads with compiled frames on their stacks (up to 40
  calls deep), snapshots, and goes on in a new process with the same answers.
- **Policy** (default): a method is compiled after 4,000 entries plus back-edges
  (`-Djit.threshold`; it was 1,000 until "AOT off with the JIT on", below); `-Djit.eager=true` compiles at link time (the tests). A running
  loop moves to compiled code too ("Running loops", below).
- **Numbers** (android-hello, Node, 2026-12-19): the snapshot's warm tour (boot plus 155 answers) takes 109 s on
  the JIT against 242 s on `snap-r` (boot 79 s against 148 s). Replaying the 445-answer lagoon session
  from each snapshot takes 44.6 s against 47.3 s. `snap-r`'s AOT list was profiled on that same
  session, so the JIT matches a per-app AOT build without one, and beats it slightly. `sumTo`: 30x.
- **Browser** (Chrome, a quiet machine, dragging the expense list, 2026-12-19): the JIT lagoon and the
  `snap-r` one were alike: 14 ms against 12 ms per answer, 7 ms of drawing. On a phone drawing
  weighed more, and the lagoon now draws on the GPU (docs/gl.md).
- **Pointers above 2 GB** (2026-12-21): memory grows to 4 GB, and a pointer reaches JavaScript as a
  signed int. `jitInstance` read a module placed above 2 GB from the wrong end of memory ("expected
  magic word"), in long sessions. jit_install.js and snap.js now read every pointer unsigned.
- **Snapshot details**: a method with exception handlers writes its locals to the frame where it
  throws, so the handler lookup may park too. Each call that may park costs about 15 bytes (its site
  index; the spill code is shared, and jit_resume reads the site's bci and top of stack from the
  method's table). After a restore, only the threads that parked inside compiled code instantiate
  the modules before they rewind; the others do so when they next enter compiled code.

## Known not to work

- **A deep recursion that is still interpreted** can end the process with `RangeError: Maximum call stack size
  exceeded` where Java has a StackOverflowError. The VM checks its Zero stack and its C++ stack in memory; neither tells
  how much of the wasm engine's own stack is used, and the interpreter uses a lot of it per Java call. It is so without
  the JIT too: `jit/test/known/ColdOverflow.java` (recursion through a method handle) ended so in each of 3 runs, with
  `-Djit=false` and with a threshold of 4,000, in Node with its 4 MB of stack for a Worker. Where it happens
  changes from one run to the next.
- Once compiled, the 23 kinds of recursion of `jit/test/JitProbeOverflow.java` all give their StackOverflowError with
  4 MB, on the main thread and on a new one, at thresholds of 20 and 4,000. At 20 they do with 3 MB, and not with 2; the build
  before calls between compiled methods did not with 3. With 1 MB both builds ended at the first overflow. Chrome 159 on a Galaxy
  S21 ends at the browser's stack too: recursion that starts interpreted reaches 1,000 calls (1,250 with the build before 2026-12-22),
  compiled 2,500 (1,750 before). Other browsers were not tested.

## Fields inline (2026-12-20)

An instance field's `getfield` / `putfield` whose entry is resolved (and not volatile) when the method
is compiled is a load or store at its offset, after a null check; a reference store still goes through
the helper for its card mark. `-Djit.fields=false` turns it off. Checked: jit/test/check.sh validates
58,495 Compose methods plus the app's 1,489 in V8 (0 rejected); jit/test/jvm.sh gives the host JVM's
answers; the lagoon's 155 answers replay. A loop of field reads and writes in compiled methods goes from
~950 to ~265 ms (3.6x). The lagoon's frames do not change on the laptop (4.2 ms of Java per frame either
way: a frame waits on drawing, and its Java is mostly calls).

What the cold start is, measured on the laptop (Chromium, android-hello's lagoon):
- The app's first `launch` is 4-5.5 s of Java on the JVM's main thread: Robolectric's launch and the
  first composition, mostly calls (method handles, the AOT'd JDK, `jit_op` invokes). Class loading is
  ~250 ms of it, invokedynamic bootstraps ~250 ms. Likely most of the 10-15 s a phone takes to the first
  drawing (not profiled there).
- Compiling more during the snapshot's tour does not help: with `-Djit.threshold=2` the launch takes as
  long, and the page is ready 5 s later (every thread instantiates the extra modules at restore, and the
  snapshot is 46 MB bigger).
- At restore, each of the 5-6 threads that enter compiled code instantiates every module itself (one
  per method): 0.3-0.8 s of CPU per thread on the laptop. All modules have the same imports and one
  function, and their code is position-independent: they can be merged into one module per thread
  (tried in Node: 2,000 modules, 84 ms one by one, 6 ms merged).

## Calls between compiled methods (2026-12-22)

Compiled code calls compiled code itself, through the thread's function table (`bytecode_jit.hpp`, CALLS;
`translate_calls.inc`; `jit_direct.inline.hpp`). A callee that is not compiled is called the same way, through a function
of the VM's (`jit_stub`), so a caller never has to be compiled again when its callee is.

- **The frame**: the callee makes it, on the arguments its caller left on its stack. It is an ordinary interpreter frame and two words;
  what a snapshot needs lies over fields that are the interpreter's only. How a call ended (an exception, no room, no
  receiver) is in the word after the Asyncify state, so a caller loads both at once.
- **Interface calls**: a table of 4,096 (class, call) to method, emptied when classes are unloaded, in place of the
  search through the class's interfaces.
- **`invokedynamic`, `invokehandle`, `invokeBasic`, `linkTo*`**: to their adapter or target directly.
- **Synchronized methods** are compiled; their lock is taken once the frame is there, and let go on every way out. A method that
  returns with a monitor of a `monitorenter` still locked throws IllegalMonitorStateException.
- **One base**: locals, monitors, expression stack and header are of one piece, so compiled code reaches all of its frame from
  the lowest address and a constant. With an address for each part, these stayed live across the method's loops: an empty loop took twice
  the time, and java.base 7 MB more.
- **No bcp and no stack pointer** in a new frame: each call and each helper sets them before anything looks at the frame.

| java.base, 61,977 methods | wasm |
|---|---|
| before | 111.8 MB |
| calls direct, an address for each part of the frame | 142.3 MB |
| calls direct, one base | 135.0 MB |
| the same, the frame built by a function of the VM's | 125.8 MB |

The last was tried and left out (commit d05db85 has both): on programs, once warm, code that builds its frame itself took 13% (collections) to 43% (regex) less
time. Finding a virtual or interface method through a function of the VM's saved 1.9 MB, and was left out too.

Against main's build (`bench/run.js --vs`, five rounds, every answer HotSpot's), geometric means:

| | once warm | first run |
|---|---|---|
| 16 programs | 34% less time (n-queens 63%, garbage 51%, regex and streams 48%; threads and gzip the same) | 5% less, within the noise of each |
| 43 operations (the machine's speed was not steady: three tries) | 28 to 30% less (calls 45 to 76%) | -5 to +7%: noise |
| 16 programs, `-Djit.direct=false` (not steady: three tries) | 3 to 6% **more** (garbage 9 to 16%) | 0 to 4% more |

So the switch gives the old way of calling and its answers, not quite its speed; the cause was not looked for. An empty loop is
slower with the calls on: 2.9 ns a round against 2.4 (medians of eight processes).

A compiled method's frame is two words longer, and has room for each `monitorenter` of its method: a method that calls itself goes
7,814 deep where it went 8,596 (with many locals 3,183, was 3,305). HotSpot's C1 gets to 23,610 and 4,216 with its default stack.

Switches: `-Djit.direct=false` (all of it), `-Djit.interfaces=false`, `-Djit.handles=false`, `-Djit.sync=false`.
Tests: JitProbeCalls, JitProbeFirst (the interface table answers), JitProbeUnresolved (a collection and a stack trace under a
call not resolved yet), JitProbeOverflow, and JitSnapCalls in jit/test/snap.sh.

Tried and left out: two thirds of a thread's stack for the Zero stack, not half. Interpreted recursion then ended the process
(above).

## Why

The AOT tier compiles a fixed list of about 2,000 methods into `java.wasm`. Everything else runs in
Zero's interpreter, 10 to 50 times slower. An app's own methods are compiled only if its session was
profiled into the list (`aot/app-site.sh`). A JIT compiles whatever turns out to be hot, in every app,
with no profiling step and no rebuild.

## Decisions

**Bytecode straight to wasm.** Nothing goes through an intermediate machine code. HotSpot's C1 and C2
emit x86 or arm64, so using them would mean a second translator from that code to wasm. That machine
code has also lost what wasm needs: the types, the structured control flow, and which values are
object references.

**The compiler is C++ inside HotSpot** (`cpu/zero/jit_*`). It is AOT-compiled into `java.wasm`, so it
runs at compiled speed. It reads the method as Zero has it: its bytecodes, constant-pool cache and
oop maps. The ASM-based `aot/compiler/AotCompiler.java` stays the AOT tier. The JIT follows the same
contract (`aot_zero.hpp`): the same frame, the same calls into the runtime, the same safepoints, and
deoptimisation by bailing out to the interpreter.

**The code is a new wasm module per batch of methods.** The module imports the shared memory, the
function table and the runtime helpers, which are exported, non-inline versions of the `aot_*`
helpers. Each method is a function of Zero's entry type `(Method*, intptr_t, JavaThread*) -> int`, so
the interpreter calls it through a `ZeroEntry` like AOT code. Installing it means putting the function
in the table and setting the method's `_from_interpreted_entry`, as `Method::link` does for AOT
(`Aot::entry_for`).

## The cache is the snapshot

No per-app build. The JIT runs while the lagoon's snapshot is taken (its tour, `robo/warm-lagoon.nrp`),
so what the tour runs gets compiled. The compiled modules and the list of installed methods are kept in
linear memory, so the snapshot holds them. A restored page re-instantiates them before resuming: the
published lagoon starts with what was run already compiled, and compiles what was not when it gets
hot. This replaces `aot/app-site.sh` (AOT per app: a profile, then a `java.wasm` rebuilt for one app).

For that, a snapshot must be possible with JIT'd frames on a stack: see part 2 below.

## The hard parts

1. **Function tables are per thread.** Under pthreads, each worker instantiates `java.wasm` on its
   own: memory is shared, tables are not. A table index may be published (made a method's entry)
   only once every thread has the function at that index. The approach Emscripten takes for `dlopen`
   with pthreads:
   - the module bytes are kept in linear memory, in an append-only list of installed batches;
   - every thread catches up to that list before it calls JIT'd code: at its next safepoint poll, and
     in the trampoline that the entry points at until that thread has caught up;
   - a slot is reserved (`Table.grow`) at the same index in every thread.
2. **Snapshots.** A snapshot holds memory, not modules or tables. Since the batch list is in memory,
   a restored page rebuilds the modules from it before it resumes.

   Parking threads for a snapshot unwinds their stacks with Asyncify, and JIT'd code is not
   instrumented. So JIT'd code must not be on a stack being unwound. Two ways, to be chosen at
   milestone 3:
   - the JIT emits the unwind itself: at each call out, if an unwind is in progress, it saves its
     locals to the frame and returns, and on rewind reloads them and goes back to the call;
   - the methods are deoptimised before parking: their entries go back to the interpreter, and each
     thread waits to leave its JIT'd frames. A thread blocked under a JIT'd frame never leaves it,
     which is what limits this one.

   The browser only restores and never parks, so it is not affected.
3. **Garbage collection.** At each call and safepoint the compiled code spills the frame's object
   references to the interpreter frame, as the AOT code does (`saveRefs` / `loadRefs`). The GC then
   sees an ordinary interpreter frame. Values held in wasm locals across a GC point are reloaded
   after it.
4. **Compiling at all.** Synchronous `new WebAssembly.Module` is allowed in workers of any size, and
   Java threads are workers (`PROXY_TO_PTHREAD`). Compiling is done by a dedicated compiler thread,
   as in HotSpot, from a queue fed by invocation and back-edge counters (Zero has `MethodCounters`).

## Milestones

1. **Emitter** (`jit/`, outside HotSpot, testable alone). A wasm binary writer and a translation of a
   subset of bytecode for leaf methods: constants, locals, int and long arithmetic, compares and
   branches, return. It is checked against the interpreter's results on `aot/probe` methods, with
   the module validated and run by Node.
2. **Installation in one thread.** `AotProbe` fib and loop run JIT'd in a single-threaded program:
   - `java.wasm` relinked with `-sALLOW_TABLE_GROWTH` (its table is fixed today), the `aot_*` helpers
     exported;
   - `cpu/zero/jit_zero.cpp` compiles a linked method's bytecodes with `jit/bytecode_jit` (copied in,
     like `aot/install-gen.sh` copies generated code);
   - the module gets a second function per method, of Zero's entry type, that reads the arguments
     from the interpreter frame, calls the pure one and returns through `aot_return_*`;
   - a JS library function, run on the calling thread, instantiates the module against that thread's
     memory and table (`wasmTable.grow`, `set`) and answers the index;
   - leaf int and long methods hold no references, so a back-edge poll needs no spill: it calls
     `aot_poll` with the interpreter frame as it is.
3. **Every thread.** The batch list, the catch-up and the trampoline.
4. **Coverage.** Calls, fields, arrays, allocation, exceptions, monitors and `invokedynamic` through
   the helpers, to the AOT tier's coverage. It is checked by running the AOT benches with the AOT
   tier off and the JIT on.
5. **Policy.** Thresholds, the compiler thread, and a code cache bound. It is measured on the lagoon
   session against `snap-r` and against an `app-site` site.

Milestones 2 to 5 change HotSpot (`deps/jdksrc`), which other builds share. Edit it only when no build
runs there (see `aot/app-site.sh`'s check).

## Modules merged at restore, direct calls (2026-12-20)

- **Merged modules** (`wjit_merge_modules`, `jit_catch_up_slow`). A thread at least 64 modules behind (a
  new one, or any of a restored snapshot) takes them as one module, made once by the first thread that
  needs it and kept in memory. The module fills the thread's table through its own element segments.
  Checked: `jit/test/merge.cpp` and `merge.mjs` merge the 58,495 modules of jit/test/check.sh, every
  function at its index.
- **Direct calls** (`jit_call`). A callee the JIT compiled is run from the caller's helper, its frame built
  from the sizes in its entry, not through `invoke_method`, its ZeroEntry and the generic frame build.

Against the build before both (laptop, a quiet machine, alternating runs; medians):

| | before | after |
|---|---|---|
| Page load to ready (3 runs) | 3.10 s | 2.86 s |
| The app's first launch (3 runs) | 3.49 s | 2.89 s |
| jit/test/bench/CallBench, a round | 278 ms | 200 ms |
| Field loop, a round | 260 ms | 212 ms |
| Pictures per second, a 30 s drag (6 runs) | 46.6 | 47.4 |

The first drag's first picture did not change (0.75-0.94 s). Both builds pause once for 145-250 ms in some
30 s drags (2 runs of 6 before, 5 of 6 after); the cause is not known. No gap over 350 ms in either.

## Resolved bytecodes in place (2026-12-20)

`jit_op` looked everything up again at each run: the bytecode's operand, the resolved entry, the class.
When a method is compiled, the VM has mostly resolved those already, so `jit_resolved` hands them to the
translator (`WjitInline`, jit_module.h), which compiles the common case in place and keeps the helper for
the rest. `-Djit.inline=false` turns it off.

- **Calls** (static, special, virtual): `jit_invoke_k`, given the `Method*` or the vtable entry's offset.
  A call to a getter is the field's load (behind a check of the vtable entry when it is virtual), and
  `Object.<init>` is skipped for a class without a finalizer. Interface calls keep `jit_op`.
- **Method handles**: `invokeBasic`, `linkToStatic`, `linkToSpecial` and `linkToVirtual` go to their
  target, not through Zero's entry for them.
- **Casts, `instanceof`**: two loads decide for a class; for an interface they only find a hit, in
  `_secondary_super_cache`, which this JDK's C++ never writes: `jit_op` does.
- **Static fields, string and class constants** (through their oop handles, which do not move),
  **reference stores** with Serial's card mark, **`new`** in the thread's buffer up to 128 bytes,
  `getClass`, `floatToRawIntBits` and the like.

Checked: 13,082 Compose methods validated in V8, none rejected; jit/test/jvm.sh, now with JitProbeHot (20
cases of 400 rounds, compiled once resolved, with and without this, objects moving under collections);
jit/test/snap.sh; the lagoon's 155 answers replay.

In two drags of the lagoon, `jit_op` runs far fewer bytecodes: checkcast 957,000 to 26,000, getstatic
660,000 to 32,000, invokevirtual 2,051,000 to 331,000, new 91,000 to 400. Time in calls and helpers goes
from 1,685 to 1,327 ms (one profile each), and a first drag draws about 6% more pictures (161 against 151,
five runs each, alternating). The launch does not change (2.5 s).

Tried and left out: the JDK's method handle customisation and branch profiling turned off
(`MethodHandle.CUSTOMIZE_THRESHOLD=-1`, `PROFILE_GWT=false`): the launch is 0.2 s slower.

Profiling: `-Djit.names=true` names compiled methods in wasm profiles, `-Djit.stats=true` counts what
compiled code asks of the VM (`jit_stats_text`). Link with `SNAP_EXTRA_LDFLAGS=--profiling-funcs` for the
VM's own names.

## AOT off with the JIT on: the first launch (2026-12-20)

V8 compiles wasm twice: quickly (Liftoff), then each function that runs enough again, optimised
(TurboFan), on background threads. On a first visit that second pass falls on the app's launch, and takes
the processor from it. Laptop (6 cores, 12 threads), android-hello's lagoon, launch time:

| | Launch |
|---|---|
| first visit | 2.6 s |
| `--wasm-num-compilation-tasks=4`, `2`, `1` | 2.1, 1.7, 1.5 s |
| `--liftoff-only` | 1.3 s |
| return visit (Chrome keeps the optimised code of a streamed module) | 0.8 s |

A page cannot set those flags, but it decides how much there is to optimise. In a trace
(`--trace-wasm-compilation-times`), TurboFan spends 21.8 s of CPU on java.wasm in the first 10 s: 14.6 s on
430 AOT methods (up to 250 KB of wasm each) and 4.9 s on `main_loop`. The JIT compiles the same methods
much smaller, and they come in the snapshot. So a snapshot taken with **`-Daot.off=true`**, same java.wasm
(3 rounds, alternating):

| | AOT on | AOT off |
|---|---|---|
| first launch | 2.41 s | 1.37 s |
| pictures in the first drag | 157 | 185 |
| page ready | 2.64 s | 2.75 s |
| launch, return visit | 0.81 s | 0.89 s |

The property is read in the snapshot's run: give it when taking the snapshot. Also compiling after 200
entries instead of 1,000 (`-Djit.threshold=200`) makes the launch slower (1.81 s) and the snapshot bigger.

**A call's frame from its entry.** `JitEntry` now holds what the frame names (the constant pool cache, the
holder's mirror, the code's address) and its sizes, and `jit_enter` writes the frame in one pass. CallBench
goes from 185 to 166 ms a round (twelve rounds each, alternating); the lagoon's launch and drags do not
change (four runs each). Calls stay the first cost: `jit_invoke_k` is a quarter of the launch and a third of
a drag's Java time.

**One interpreter in `main_loop`.** HotSpot picks one of four `BytecodeInterpreter::run` variants at each
entry (JVMTI events or not, bytecodes rewritten or not) and only `<false, true>` runs here. `wasm-opt` merged
all four into `main_loop`, as functions with one caller (clang's `noinline` does not reach it). The other three
now go through a volatile pointer: `main_loop` is 52 KB of wasm instead of 338. Over the traced session,
TurboFan's time on `java.wasm` goes from 5.8 to 2.2 s of CPU. The lagoon on the laptop, first visit, five
alternating rounds, means: launch 1.51 to 1.34 s, pictures in the first drag 171 to 175 (within the noise).
The page was ready 0.16 s sooner too, but mostly for another reason: its snapshot's pages happened to be
aligned (below).

**Small callees in their caller's code.** 60-65 % of the calls between compiled methods (1.8 million in a
launch, 3.7 million in a drag) are to methods of at most 24 bytes: `ArrayList.get`, `checkIndex`,
`String.charAt`. A callee of at most 48 bytes that only reads and computes, with what it calls (5 deep, 160
bytes a call site), is compiled in its caller without a frame. What it cannot do there (null, bounds, a throw, another
class than expected, a bytecode not run yet) abandons it and makes the real call from the start: nothing was
written, so exceptions, stack traces and snapshots are the real call's. `-Djit.callees=false` turns it off.
Checked: `jit/test/check.sh`'s classes and java.base (74,497 methods, all accepted by V8), JitProbeHot's
`small`, `leaves`, `around` and `library` (compiled three ways). Laptop, first visit, nine alternating
rounds against the build before, both snapshots aligned (below), means:

| | Before | Small callees in place |
|---|---|---|
| compiled calls, launch / first drag | 1.84 / 3.73 million | 0.82 / 2.12 million |
| page ready | 2.53 s | 2.58 s |
| launch | 1.15 s | 1.11 s |
| pictures in the first drag | 190 | 194 |

Less than the calls suggest: ready and launch together are the same (3.68 and 3.69 s), and the pictures are
2 % more (197 against 190 in two earlier series).

**The snapshot's pages start on a multiple of 8 bytes.** V8 copies into shared memory by words only from an
aligned source, else byte by byte: 100 MB in 12 ms or in 34. The pages came right after the header, whose
length changes with every build, so a restore took 0.15 or 0.29 s to fill the memory, by luck. The writer
(`snap/jvm-node.js`) now pads the header with spaces. Found with the page's own marks (`__spike.marks`):
`memoryFilled` was the one step that differed.

**A call's rare paths out of line.** `jit_invoke_k` was 2,220 wasm instructions: loading new modules, method
handles, stack overflow and lock slots were inlined in it, and Asyncify checks its state around each call in
a function it instruments, reached or not (124 checks). They are functions of their own now: 4,440 bytes to
1,946. Laptop, first visit, nine rounds in rotating order, means; "published" is the build of the AOT-off
section above (its snapshot's pages not aligned):

| | Published | Small callees, aligned | And rare paths out of line |
|---|---|---|---|
| page ready | 2.70 s | 2.56 s | 2.56 s |
| launch | 1.34 s | 1.12 s | 1.09 s |
| pictures in the first drag | 186 | 196 | 197 |

The last build is better than the published one in all nine rounds, on each line; the last step alone is
small (launch better in seven rounds of nine). What is left of a call is the frame: a quarter of a launch's
busy time is still `jit_invoke_k` and `jit_entry`.

**The threshold: 4,000 calls.** It was 1,000. Same java.wasm, only the snapshot's `-Djit.threshold` differs.
Laptop, first visit, nine rounds in rotating order for the times (500 to 2,000 in one series, 2,000 to
8,000 in another: compare within a series), six for the renderer process's CPU time:

| | 500 | 1,000 | 2,000 | 2,000 | 4,000 | 8,000 |
|---|---|---|---|---|---|---|
| ready + launch | 3.74 s | 3.60 s | 3.56 s | 3.61 s | 3.50 s | 3.50 s |
| pictures in the first drag | 189 | 195 | 200 | 201 | 201 | 201 |
| CPU, load and launch | | 13.1 s | 12.7 s | | 12.3 s | 11.9 s |
| CPU, first drag | | 9.1 s | 8.7 s | | 8.6 s | 8.4 s |
| CPU, each of the next four | | 8.2 s | 7.8 s | | 7.8 s | 7.8 s |
| snapshot | 328 MB | 322 MB | 311 MB | | 306 MB | 302 MB |

Pictures stop at what the laptop can show (about 209 a drag), so the CPU time is what tells them apart.
Drags six to nine are too noisy to (6.0 to 6.8 s, deviation 0.8).

**One function kept a core busy for 24 s after every first load.** Those CPU times are far more than the Java
thread's 2 s a drag: a background thread of Chrome's was at 100 %, the app idle or not. In a trace that
waits for it to finish (`--trace-wasm-compilation-times`), one function takes 23.9 of TurboFan's 26.3 s:
`try_call`, 614 KB, the native-call bridge (`snap/gen_ffi.py`) with its 4,105 signatures. They were in
functions of their own, but `wasm-opt` merges functions with one caller (as it did `main_loop`'s), and
traces that stop before the function is done do not show it. Each signature is now a function reached
through a table. `snap/test-ffi.py` calls every one and checks its arguments and result.

Both together (nine rounds in rotating order, laptop, first visit; the middle column is the old bridge):

| | 1,000, old bridge | 4,000, old bridge | 4,000, new bridge |
|---|---|---|---|
| page ready | 2.48 s | 2.43 s | 2.30 s |
| launch | 1.06 s | 1.02 s | 0.90 s |
| pictures in the first drag | 197 | 198 | 203 |
| TurboFan, in all | 26.3 s | | 1.9 s |

Open: with the new bridge there are more short pauses in mid-drag (gaps of 42 ms or more in twelve drags:
9.5 a run against 4.5; two snapshots of each, two runs each, from 4 to 17 a run). Not explained, and few runs.

## Random programs (2026-12-22)

`jit/test/fuzz.sh <site> [count | seeds | from-to]` writes random Java programs, runs them on HotSpot and on
the site, and compares every answer: values, exceptions with their messages, traces and line numbers, the
order of side effects, the state of the heap after each round, and that no lock is left held. A seed always
gives the same program. Exit 0: the same; 1: different; 2: could not run.

- **What is in a program** (`jit/test/fuzz/FuzzGen.java`, tables of templates: add a line for what you
  compile): static, virtual, interface, private, synchronized, recursive and small methods calling each other;
  lambdas and method handles; `Unsafe`, `VarHandle`, `Atomic*`, Math, bits, `arraycopy`; nested locks; every
  kind of loop, switch and handler. Exceptions and nulls come at points chosen by the round
  (`Rt.SB.tick`, `nz`, `ix`), quiet rounds first, so compiled code meets what it was not compiled with.
  Young collections are frequent, and some objects are old before compiled code stores into them.
  Odd seeds also run in three threads that share a lock and counters.
- **Shapes of their own** (`FUZZ_ONLY="null leave loop"`: short programs of little else), which a review found missing:
  - `null`: methods and constructors of a few bytecodes that read, write and call through what a field, an assignment, an
    array, an argument or another of them gave, several deep; called on a ring of objects, from round 30 with a null in it.
  - `leave`: one to five calls with locks held (synchronized methods, blocks, recursion, two objects, the class), left by an
    exception from the bottom. With `snap` a thread is parked there; afterwards another thread must get each lock.
  - `loop`: a loop entered in the interpreter that holds locks and ends by an exception after some thousand rounds.
- **Program 0** (`F0.java`) is written by hand: stack overflows, contended locks, wait and notify, memory
  ordering, unbalanced monitors, tables of edge values, class initialisation, loops entered once.
- **Property sets** (`FuzzRun.CONFIGS`): compiled early, late, at link time, without `jit.inline`, without
  `jit.callees`, the JDK too, small thread buffers, G1; and `snap`, `snapjdk`: threads stopped inside compiled
  methods (waiting, or at a `monitorenter`), snapshotted, and gone on with in a new process.
  Switches of your own: `FUZZ_PROPS="-Djit.x=false"`. More of what you changed: `FUZZ_ONLY="lock alloc"`.
- **When it differs**, it names the seed, the method, the property sets and the first round that differs, and
  keeps the source; `FUZZ_REDUCE=300` makes the program small.
- **HotSpot runs three ways** (interpreter, C1, C2); an answer that they do not agree on is left out and said.
- **That it can fail** was checked by breaking the engine's code on its way to V8 (a patched `java.js`):
  `lushr` as `lshr`, a bounds check off by one, and no card marks are each reported within 8 programs. An engine
  that left out the null check of `this.next.val` in a small callee, and kept a lock when an exception left a method parked
  by a snapshot, was reported within 12 programs for each. Of 40 short programs with one node replaced, HotSpot alone tells 27.

It uses `-XX:+UseSerialGC`, as `bench/` and the page do. JDK 27 picks G1 by default, and with G1 the JIT puts
no reference store in place: `jvm.sh` and `snap.sh` had never run that code; they use Serial now too.

`jit/test/fuzz-merge.sh <site>` is the set for a merge: seven runs, 83 programs, each mixing what different parts of
the tier compile.

Known differences, reported only with `FUZZ_STRICT=1` (a small program for each in `jit/test/known/`):
- Zero's interpreter says "/ by long zero" where HotSpot says "/ by zero", and gives no message to an
  `ArrayStoreException` from `aastore`.
- Zero's interpreter gives no message to the `NullPointerException` of a field read from local 0 (`static int f(Q p) {
  return p.i; }`) once the bytecode is rewritten: it throws at the `aload_0` of the pair.

What a random program cannot see:
- A missing fence: x86 orders too much. Two threads compiling one method at once are met only by chance.
- A fault that only costs time. An interface call cache read at the wrong address
  answers every call rightly, by the lookup it should have saved; that needs a count (`JitProbeFirst`).

## Allocation, reference stores, monitors and fences (2026-12-22)

What C1 does without its slow path, for four bytecodes, and the fence under all of them. Each has a switch;
`jit/hotspot/jit_alloc.inline.hpp`, `jit_order.inline.hpp` and `jit/translate_alloc.inc`.

- **A reference's store** (`-Djit.stores=false`): the value's class is looked for where the array's element class
  says to look, `super_check_offset`, for any class and not only for the array's own. The same switch covers
  `checkcast` and `instanceof` of an interface or an array of one, that the display does not decide: the hashed
  secondary supers, as HotSpot's own search. What is found is written to the class's cache, which the compiled
  check reads first; HotSpot's C++ never writes it.
- **`newarray`, `anewarray`** (`-Djit.arrays=false`): in the thread's buffer.
- **`monitorenter`, `monitorexit`** (`-Djit.locks=false`): C1's `fast_lock` and `fast_unlock`, recursion included, with the
  frame's `BasicObjectLock` set as the interpreter sets it. An inflated monitor that is free, or the thread's own, takes
  HotSpot's `ObjectSynchronizer::quick_enter`; the rest is the interpreter's.
- **Fences** (`-Djit.order=false`): wasm's `atomic.fence` is `mfence` on x86, 19 ns here (a plain store 0.8, a locked exchange
  8), and it was in every `new`, every return to the interpreter and every change of thread state. x86 needs none
  for storestore, loadload, loadstore. The VM asks the machine (the sign of 0/0, which x86 sets and ARM does not) when
  it starts, and again in each thread of a restored snapshot before it resumes. In doubt, it fences.

New arrays, monitors and the interface search are one function, `jit_leaf`, called by the compiled code: it neither parks
nor throws, and Asyncify leaves it alone, so a call costs 3 to 4 ns. In each method instead, they added 1.8 MB to
java.base's 111.8 MB of modules for no program's gain. The other two stay in the code.

`WJASM_WEAK_MEMORY=1` in Node's environment makes the VM answer that the machine is weakly ordered (`jvm.sh` and `snap.sh`
do it). A Galaxy S21 has run it since, with every answer right (2026-12-22), but the reorderings only ARM makes never showed in
its tests: they do not prove the fences.

## Intrinsics, volatile fields, callees that write (2026-12-22)

A native method cost a frame, two changes of thread state and a libffi call, and every program makes them by the
hundred thousand: `Unsafe`, `System.arraycopy`, hashes. What HotSpot calls intrinsics (C1's list, and the string and
array loops C2 has stubs for) is compiled in place of the call. `jit/hotspot/jit_intrinsics.inline.hpp` says what a
method is, `jit/translate_intrinsics.inc` emits it.

- **Few instructions** are emitted: `Unsafe`'s accesses (volatile ones and exchanges as wasm atomics, a reference's
  with its card), `currentThread`, a hash already in the mark word, `Reference.get`, `checkIndex`, `Math`'s and the bit
  operations that wasm has.
- **The rest are leaves**: C functions that cannot park, throw or let a GC run, so nothing is spilled for them. A C
  function's address is its index in the program's table, the same in every thread and in a restored snapshot, so
  compiled code needs one import, the table, for all of them. A leaf that answers 0 did nothing, and the real call
  is made: `arraycopy` out of bounds or with elements to check, `clone` and `allocateInstance` with the thread's
  buffer full. `jit/jit_leaf.cpp` has the loops; `jit/test/leaf.sh` compares them with the Java code, natively.
- **Math** is HotSpot's C fdlibm, bit for bit the Java port that ran before (`JitProbeIntrinsics.fdlibm`).
- **Volatile fields** are atomics in place.
- **A small callee that writes** may be in its caller's code (`translate_calls.inc`), as long as nothing after its
  first write can need the real call, which would write again: `dirty_`, followed along each path.

A callee given up must leave nothing behind (`give_up`). Its unused wasm locals once stayed; V8's baseline compiler
keeps every local in the machine frame, so a deep recursion ended at V8's limit, a RangeError and no JVM, before Zero
could throw its StackOverflowError. `JitProbeIntrinsics.overflow` fails without it.

Switches: `-Djit.intrinsics=false`, and within it `-Djit.arraycopy=false`, `-Djit.loops=false`; `-Djit.volatile=false`;
`-Djit.writes=false`.

`bench/run.js`, 5 rounds, a shared 4-core cloud machine (Xeon at 2.1 GHz, Node 22), against the build before: the 16
programs take 19 to 22% less when warm (two runs), none slower; serialization 37 to 39% less, json 34%, xml-dom 23%, big-integers,
matrix-multiply, n-queens and gzip nothing. First runs: 13% less in one run, 1% in the other, so not settled. The 43 operations
take 56% less, on a noisy machine. What a program takes more without each part, and its bytes in `check.sh`'s java.base:

| off | warm, of the programs tried | bytes |
|---|---|---|
| `jit.intrinsics` | sha-256 +86%, serialization +49%, threads +47%, collections +44%, streams +37%, json +22% (within noise) | 511,655 |
| ... `jit.arraycopy` | text-format +20%; json, collections, streams, serialization +5 to 17%, about the noise | in it |
| ... `jit.loops` | xml-dom +6%; streams +15%, the others +2 to 5%, within the noise | in it |
| `jit.writes` | garbage +35% (constructors); streams, collections, xml-dom nothing beyond the noise | 826,650 |
| `jit.volatile` | nothing beyond the noise (threads +9%); the operation takes 83% less | 23,102 |

115,234,056 bytes in all, from 111,752,313. 36 bytes of each module, 2.2 MB of that, are the imported table and the types
of what is called through it; modules merged into a group share them.

Tried and dropped: callees with exception handlers in their caller's code (no program gained, xml-dom took 10% less
without); a faster way to the natives that are left (javac makes 91 thousand such calls where it made 1.76 million,
serialization 41 thousand, collections and threads none). C2's stubs for digests and BigInteger were written in C and
left out before any timing in the engine: C1 has none.

## Running loops, counting and what still interprets (2026-12-22)

**On-stack replacement** (`-Djit.osr=false`: off). At a back-edge the interpreter's count finds a method hot. It is
compiled with a second entry at that loop, and the activation goes on there, in the interpreter's own frame:
references are in it already, the prologue loads the live primitive locals and stack. `jit_async.state` = 3 asks for
that entry. With direct calls (above) a method builds its own frame, so the loop's code is a module apart, on the interpreter's
frame, whose own calls go through the VM; the method's next call is its normal code. A method whose code has no entry for the loop it is in gets another one
when that loop reaches the threshold (8 at most). Handlers, held monitors, bail-outs and snapshots
work as in any compiled frame; when the code is done, the interpreter leaves the method, and its monitors, as it
always does (a synchronized method's lock too).

**Counting.** The count is a word of the Method (the entry for compiled callers, which Zero has no use for),
where it was a hash lookup at each interpreted entry and back-edge. The policy is the same: 4,000.

**Safepoints.** Zero's interpreter never polled at a back-edge: a loop without a call hung `System.gc()`. One
back-edge in 64 polls now, on the count's slow path.

**Snapshots of a thread that never waits.** A thread parks where it waits, so one that spins kept `Snap.take` waiting
for ever, interpreted or compiled. `Snap.take` now arms every Java thread's poll, and a thread that answers a poll
parks there. (`snapRequest`, from the host with no Java thread, does not arm them.)

Having the interpreter itself build its frames in one pass, as `jit_enter` does for compiled code, was tried and left out:
no gain beyond noise.

**The policy stays.** In a first run of 16 programs, 9,250 methods are called and 765 compiled; what is interpreted is
nearly all methods below 4,000 calls, not methods that cannot be compiled (in a javac run, 27 % of all entries were of
methods not compiled, of which 0.4 % had passed the threshold; synchronized ones were 0.04 %). Variants, one run of
every program (4 rounds; time is the geometric mean against the first line):

| | methods | wasm | snapshot | time |
|---|---|---|---|---|
| 4,000 (as it is) | 765 | 1.27 MB | 47.3 MB | 1 |
| 2,000 | 1,298 | 2.08 MB | 50.1 MB | 0.89 |
| 4,000 x 200 / (200 + bytecodes) | 914 | 2.27 MB | 51.2 MB | 1.01 |
| a call from compiled code counts 3 more | 902 | 1.43 MB | 47.9 MB | 0.96 |

A program differs by 10 to 20 % from run to run, so only 2,000 may be real. An earlier comparison of real launches
("The threshold", above) had it no faster and the snapshot bigger, so it is not taken. Also tried: a compiled method's
callees given a head start of 200 calls (780 methods, no difference).

## All of it together (2026-12-22)

The four sections above it (calls, allocation, intrinsics, running loops) are one engine now. bench/README.md has its
times: 58% less than before on 16 programs once warm, 25% less in a first run. Against HotSpot's full JIT (C2) that leaves 16 times
its time once warm, and 4 times in a first run (2026-12-23).

**java.base, 62,506 methods** (529 synchronized ones are new): 143.0 MB of wasm, from 111.8 for 61,977, 28% more. A run
compiles some hundreds of methods.

**Where the parts meet**
- A method that builds its own frame cannot take over the interpreter's. So a loop the interpreter is running gets code apart
  (`jit_compile`'s `osr_only`), with the old parameters and on the interpreter's frame; its calls go through `jit_invoke_k`.
  The VM's helpers ask each frame which kind it is (`jit_built_frame`).
- Every module has the same imports and types, whichever kind it is, or `wjit_merge_modules` would refuse the batch.
- A synchronized method's own lock is tried by the leaf first (`WJIT_LEAF_LOCK_METHOD`): 249 ns to 31, C1's 20.

**What a review of the whole found**, that no test of the parts had:
- In a callee compiled in place, `this.next.val` left out the null check of `next`: `is_this` took what replaced `this` on
  the stack for it. It read, or wrote, low memory where HotSpot throws. `JitProbeNull`.
- An exception that left a synchronized method parked for a snapshot kept its lock after the restore. `JitSnapThrow`.
- By reading alone: no fence at the end of a constructor of final fields (C1 has one; it matters on ARM), and two codes for
  one method when two threads compile it at once. Both changed; neither can be shown by a test here.
- `jit/test/fuzz` makes both of the first two kinds of program now.

**Every switch off** (`jit.direct jit.intrinsics jit.volatile jit.writes jit.stores jit.arrays jit.locks jit.order jit.osr`, each
`=false`): the answers are the same, the time is the old one within the noise (+0.6% on a steady host, +7.3% on one that was not, where
the old build differed from itself by 4.1%), but for `garbage`, about 16% slower; not looked into. Without a switch: the count in
the Method, the poll at one back-edge in 64, recursive fast locking in the runtime, and the imports looked up once.

**Left, by what it may bring**
1. Virtual and interface calls, 6 times C1's; the frame's setup is likely the larger part (not measured). Callees with loops or handlers in place.
2. The first run, 6 times C1's: most of javac's is interpreted below 4,000 calls. A threshold of 2,000 may be worth 5%.
3. Fast calls inside a loop's code apart, until the method is entered again.
4. Method handles and lambdas, 18 times C1's.
5. The interpreter's use of the wasm stack ("Known not to work").

## The room for machine code (2026-12-23)

An Android lagoon stopped in Firefox after a few taps: `InternalError: out of memory` from `new WebAssembly.Module`. Not the
page's memory: Firefox keeps at most 2,044 MB of machine code in a process (js/src/jit/ProcessExecutableMemory.h), in pages of
64 KB. A module of one small method takes two (its two compilers), and each thread instantiates its own: 10,462 modules, 1,994 MB.
A module of nothing fails there at 16,349; 60,000 functions 16 to a module do not.

**What each thread took too often**
- **A worker's second thread.** The count of modules (`jit_seen`) is the Java thread's, the table is the worker's. A thread started in
  a worker that had run another took every module again. It now starts from what the worker has (`jit_instance_seen`). The largest part.
- **The modules a page compiled for its threads.** `snapDlsyncAsync` let them go unless the loader was patched, and looked for that in
  `loadWebAssemblyModule`; Emscripten 7 has it in `instantiateModule`. So a thread started after the restore compiled all groups itself.
- **One module at a time.** A thread that is behind takes the missing ones merged, in blocks of 2 to 64 aligned to their size
  (`jit_take_block`). Nothing waits for a block to fill: a method runs compiled as soon as before.

**When there is no room**
- `-Djit.code=<MB>`: past it no more methods are compiled, and those are interpreted. Default: 1,200 in Firefox, none elsewhere; 0: none. It
  is an estimate, counted per module (`jitCompile`), and leaves out java.wasm's code and the groups a page compiled.
- A module the engine refuses stops the JIT the same way. The thread it was refused to interprets what it lacks.
- Not covered: a thread restored with compiled frames on its stack whose modules are refused then.

**Checked**: `jit/test/jvm.sh` runs `JitProbeThreads`, and three probes with an engine that refuses each thread's modules after 0, 3 and 30
(`WJASM_JIT_REFUSE`, Node) and with 1 MB of code: the host JVM's answers.

40 threads in Firefox 162, against the build before: 400 methods, 957 MB of executable memory (before: the error, at 2,043 MB); 1,200
methods, the limit is reached, and the program ends at 1,243 MB with HotSpot's answer. An Android snapshot has not been taken on this build.

**Speed** (`bench/run.js`, 59 workloads, 3 rounds, Node on a shared cloud machine): operations +0.0%, programs 9.9% less time, first
runs 4 to 8% less; most single differences are within the noise. `threads` takes half the time (13.7 ms to 6.9).

## Cheaper calls (2026-12-23)

**Where a call's time went.** ns above an empty loop, callee of one addition, nothing in place (`-Djit.callees=false`), a cloud machine:

| | static | virtual | interface | lambda (2 calls) |
|---|---|---|---|---|
| the whole call | 4.9 | 10.4 | 11.8 | 23.4 |
| the frame's header, some 14 stores | 1.7 | 3.8 | 4.4 | 9.0 |
| the top frame marked, in and out | 0.7 | 1.0 | 0.9 | 2.8 |
| checks: room, null, after the call, is the target's code here | 0.8 | 1.8 | 1.7 | 2.5 |
| the rest: wasm's indirect call (1.6), arguments, lookup | 1.7 | 3.8 | 4.8 | 8.2 |

**A frame's header, only when somebody looks** (`-Djit.lazy=false`: off). Compiled code writes the link, the frame's type, and its JitEntry
with bit 0 set where the Method* goes; at a call, its bcp and its stack's end. Whatever can reach the VM (each helper, and the stub for a
callee that is not compiled) calls `jit_ready` first, which writes the rest for that frame and for its callers up to the first complete one:
the callers of a complete frame are complete. The lock helper needs the monitors only, and finds them without that. The Zero
stack's end is not set around a call any more: who moves it (an interpreted or native callee) puts it back, `jit_stack_again`.

**The usual callee in place** (`-Djit.receivers=false`: off). The interpreter notes, per virtual or interface call, the first class it met, how
often, and how many others (`jit_receivers.inline.hpp`: 4,096 places by bytecode address; one may push another out). A method being compiled
asks for the class of nine in ten, 16 met at least, and compiles its method in place behind a check of the class (or of the Method*, for a
virtual call). Any other receiver, null, or anything that throws goes to the ordinary call, from the start.
- A call that changes habits after that makes ordinary calls: compiled code notes nothing and is never compiled again.
- The class must live as long as the caller: the same loader's, or the boot loader's. Notes are forgotten when classes are unloaded, or
  the next class at that address would be taken for it (`JitProbeReceivers`: 23 of 24 generations of a class got the same address).

**Larger callees** (`-Djit.hot=false`: off). One that runs often may have 72 bytes of bytecode, not 48. A loop's next round, or a call next to
never made, is left to the real call. Fields' writes are held in locals over the checks behind them, so a list iterator's `next`, which
moves its cursor before it loads the element, fits. 100 and 160 bytes were tried: 6 to 15% more on the first run.

**Classes redefined.** Compiled code went on calling the old version, before this work too: it names methods for good. With a JVMTI
environment at start (`-javaagent`), every call is the VM's (`jit.inline` off), and slow. **Not covered:** an agent that arrives later
(`Launcher-Agent-Class` in a jar's manifest, a native library that asks for JVMTI): code compiled by then keeps the old version.

**Checked**: `JitProbeReceivers`, `JitProbeRedefine`, `JitProbeRefused` (`jvm.sh`), `JitSnapReceivers` (`snap.sh`), the fuzzer's `usual`. Broken on
purpose, each is caught: no check of the class (fuzzer, probe), notes kept after unloading (probe), a caller's frame left incomplete (probe).
java.base: 62,506 of 62,506 methods, 0 rejected, 137.0 MB of wasm (143.0 before; 134.7 with the first step only, no callee in place there).
Recursion goes as deep as before (Node).

**Left**: callees with exception handlers.

## Jumps, loops and references (2026-12-23)

`HashMap.get` was 9 times C1's and method handles 15 times. What `getNode` spent its time on was not particular to it.

**A jump forward is a `br`** (`-Djit.jumps=false`: off, with all below but the references). Every jump set `pc_`, went back to the loop around the
method and through its `br_table`: an indirect jump per branch taken. A block further on is where its wasm block ends, so the jump goes there.
Without a loop or a handler, a method has no dispatch at all.

**A loop is a wasm loop** (`-Djit.nests=false`: off) if nothing gets into it but at its start: no jump from before it, no handler, no entry from the
interpreter's frame, no loop in it that is none. V8 then sees the loops there are, not one around everything. A loop with a `try` in it still
goes round through the dispatch.

**References are read from wasm locals between safepoints** (`-Djit.refs=false`: off). Each is still written to the frame, always, so a GC, a snapshot
and the interpreter see what they did; but the next step loaded it back, and a load just after the store it depends on takes some 5 cycles at each
step of a chain of fields. `kept_` says which locals hold what the frame holds. A call that may get to a safepoint empties it; where paths meet,
what all of them kept stays; loops and handlers start with nothing.

**A LambdaForm's `invokeBasic`** is rewritten to `invokehandle` by HotSpot, and went the way of an adapter: into the VM at each call of a handle.
It is now a link site like the others (`-Djit.handles=false` turns all of them off).

java.base: 62,506 of 62,506 methods, 0 rejected, 131.6 MB (137.0 before). Recursion goes as deep as before (Node). Times: bench/README.md.

**Checked**: `JitProbeControl` (`jvm.sh`), each switch off, the fuzzer. References kept over a collection, on purpose: the probe shows it. By accident too:
`unreachable` is byte 0, and so is a table index. After `Math.sin` or `System.nanoTime` the path that had just collected counted as
dead where paths met, and an old reference was used. Every check passed; a review found it, and the probe now has it. Only opcodes and
block types may go through `u8`; an operand goes through `operand`.

**Tried and dropped**
- Switches as a `br_table` or a binary search: -17% on the op `switch`, nothing on any program.
- References loaded again at the end of a rarely taken arm (a cast's helper): -0.8%, within noise, for 0.2% more code.
- Escape analysis, measured on HotSpot before any code: C2's removes 0 to 14% of the bytes 15 of the 16 programs allocate, at most 0.5% of their
  time here. The exception is `proxies` (all of its bytes, some 10%).
- Casts compiled before their class was resolved stay slow (a helper, some 25 ns): about 2% of `xml-dom`, less elsewhere.

**One known difference**, older than this: Zero's interpreter merges `aload_0; getfield`, and throws without a message on null. The fuzzer allows for it but
for `(c ? p : p).f`, which HotSpot words without "because": seeds 301 and 432.

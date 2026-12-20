# A JIT tier for WjASM: Java bytecode to wasm, at run time

Status (2026-12-19): milestones 1 to 5 done. The lagoon runs on it (site `out/snap-jit`, snapshot
`out/aot/snaps/direct-snap-jit-walk.snap`).
- **Coverage**: every bytecode but `jsr`/`ret`; every method but native, abstract and synchronized
  ones. References live in the interpreter frame (bytecode_jit.hpp), so a GC needs no spill code.
  What touches the VM goes through `jit_op`; arrays, arithmetic, floats and branches are inline.
- **Checks**: `jit/test/check.sh <jars>` translates every method of Compose runtime, Compose UI and
  the Kotlin stdlib (29,103), and V8 compiles them all. `jit/test/jvm.sh`: JitProbe (593 answers) and
  JitProbeObjects (82: objects, all field types, virtual/interface/indy calls, arrays, exceptions,
  monitors, floats, a GC with live references) give the host JVM's answers. With AOT off, the JIT
  compiles all 13,764 methods of a run, the JDK's startup included, and the answers are the same.
- **Snapshots**: `jit/test/snap.sh` parks threads with compiled frames on their stacks (up to 40
  calls deep), snapshots, and goes on in a new process with the same answers.
- **Policy** (default): a method is compiled after 1,000 entries plus back-edges
  (`-Djit.threshold`); `-Djit.eager=true` compiles at link time (the tests). No OSR yet: a running
  activation stays interpreted.
- **Numbers** (android-hello, Node): the snapshot's warm tour (boot plus 155 answers) takes 109 s on
  the JIT against 242 s on `snap-r` (boot 79 s against 148 s). Replaying the 445-answer lagoon session
  from each snapshot takes 44.6 s against 47.3 s. `snap-r`'s AOT list was profiled on that same
  session, so the JIT matches a per-app AOT build without one, and beats it slightly. `sumTo`: 30x.
- **Browser** (Chrome, a quiet machine, dragging the expense list): the JIT lagoon and the `snap-r`
  one are alike: 14 ms against 12 ms per answer, 7 ms of drawing, frames as fast as the pointer
  moves (one every 47 against 44 ms). Drawing is 15% of a frame: GPU drawing is not worth it.
- **Snapshot details**: a method with exception handlers writes its locals to the frame where it
  throws, so the handler lookup may park too. Each call that may park costs about 15 bytes (its site
  index; the spill code is shared, and jit_resume reads the site's bci and top of stack from the
  method's table). After a restore, only the threads that parked inside compiled code instantiate
  the modules before they rewind; the others do so when they next enter compiled code.

## Next (not started)

- **On-stack replacement**: a method already running (a long loop entered once) stays interpreted.
- **Calls from compiled code without a helper**: a resolved call goes to `jit_invoke_k` (below), which
  builds the callee's frame; emitting that in the caller's own code would save the helper.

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

**The launch waits on V8's optimising compiler.** With `--liftoff-only` the same launch takes about 1.3 s
instead of 2.6 s, and the drags are as fast (two runs on a quiet machine). Letting V8 optimise only one
function, `main_loop` or `jit_invoke_k`, costs almost nothing, so it is the number of functions. Why, and
what a page can do about it, is open.

Profiling: `-Djit.names=true` names compiled methods in wasm profiles, `-Djit.stats=true` counts what
compiled code asks of the VM (`jit_stats_text`). Link with `SNAP_EXTRA_LDFLAGS=--profiling-funcs` for the
VM's own names.

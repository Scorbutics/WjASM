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
- **Limits**: a snapshot taken while a thread is inside the handler lookup (`jit_handler`) may
  restore locals wrongly when two handlers use one slot with different types. Each unwind check
  writes its own spill code, which doubles the code size. Every thread re-instantiates the modules
  on restore (`ready` 665 ms against 239 ms).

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

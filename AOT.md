# Ahead-of-time compiled methods for Zero in WebAssembly

Follows SPIKE.md, Phase 5. The user decided on 18 Dec 2026:

- a compiler, ahead of time first;
- the design taken from Shark, OpenJDK's former LLVM JIT for Zero (jdk8u
  `hotspot/src/share/vm/shark`, fetched into `deps/shark/`).

**Target.** The long-term targets, on the measures Phases 4 and 5 used:

- a state switch under 300 ms;
- 30 fps or more while animating;
- restore to first frame under 1 s.

Today, after a restore in Chrome: switch 0.64–0.83 s; 12–14 fps; first
frame of a new state 3.4–4.5 s. About 85% of a frame's main-thread time is
Zero interpreting.

## Design

### What is taken from Shark

| Shark | Here |
| :-- | :-- |
| One function per method, built block by block from a type-flow analysis (`ciTypeFlow`, `SharkTopLevelBlock`) | The same, from ASM's analyzer over the class file (types of locals and stack at every instruction) |
| Locals and stack as SSA values (`SharkState`) | Locals and stack as C locals: clang keeps them in wasm locals and registers |
| Decache before a call or safepoint, recache after (`SharkDecacher`/`SharkCacher`): the frame holds every live value while the VM can look, and oops are reloaded after a GC may have moved them | The same, at the same points |
| A `ZeroEntry` per compiled method: Zero calls `entry->invoke(method)` and does not know the code is compiled | The same `ZeroEntry`, set as the method's `from_interpreted_entry` when the method is linked |
| Slow paths through `SharkRuntime`: resolution, `new`, monitors, throws, uncommon traps | The same, through `aot_zero.hpp` helpers that call the interpreter's own runtime (`InterpreterRuntime`) |
| Calls through the callee's entry, arguments on the `ZeroStack` | The same, so compiled and interpreted methods call each other freely |

### What is not taken, and why

- **Shark's own frame (`SharkFrame`) with oop maps, debug info and
  deoptimization, registered as an nmethod in the code cache.**
  - A compiled method here builds a genuine interpreter frame
    (`InterpreterFrame::build`, as `normal_entry` does). At each decache
    point it writes the interpreter's state there: locals, the expression
    stack as the interpreter has it at that bytecode, and the bcp.
  - So GC, exception dispatch, stack traces and stack walking all see an
    ordinary interpreter frame. Their oop maps come from the interpreter's
    own bytecode analysis.
  - Bailing out needs no deoptimization: a compiled method that meets
    something it does not handle continues in `main_loop` from that bcp,
    in the same frame.
  - No code cache, no nmethods, nothing a snapshot cannot hold.
- **LLVM inside the VM.**
  - Shark built IR in process and ran LLVM's JIT. Here the compiler runs
    on the server, ahead of time, and emits C++ against HotSpot's headers
    (`aot_zero.hpp`).
  - The same emcc and flags as HotSpot build it, and it is linked into
    `java.wasm`. LLVM is still the back end, through clang.
  - Being linked in means three things:
    - Binaryen's Asyncify instruments it like the rest, so a thread can
      park inside a compiled method;
    - every worker has it at the same table index;
    - a snapshot needs nothing special.
- **Baked addresses.**
  - Compiled code resolves fields and calls through the method's
    constant-pool cache, as the interpreter does, and keeps what it
    resolved in a per-site static slot (an inline cache).
  - It embeds no `Method*`, `Klass*` or field offset from a particular
    run. So it is valid for any run of the same class files, and warm-up
    and snapshot work as before.
  - A class file that changed must not use stale code: each entry carries
    the class file's hash and is ignored on a mismatch.

### The compiled method's contract (`aot_zero.hpp`)

- **Entry.** `int f(Method* m, intptr_t, JavaThread* thread)`. The
  arguments are on the `ZeroStack` as the caller pushed them. The function
  builds the interpreter frame and pushes it, as `normal_entry` does.
- **Return.** The same teardown as `main_loop`: pop the frame, drop the
  locals, push the result narrowed to its type.
- **Call.**
  1. Write the live state to the frame, then the arguments on its
     expression stack, and the bcp.
  2. Set the `ZeroStack` pointer to the top of that stack.
  3. Call `Interpreter::invoke_method(callee, callee->from_interpreted_entry())`.
  4. Afterwards, the result is at the top. Recache.
- **Safepoints.** Poll at returns, as the interpreter does, and also at
  loop back-edges (Zero has none there). The fast path is a relaxed read of
  the thread's polling word. Only when it is armed is the state written
  back, the last Java frame set, and an empty `JRT_ENTRY` called; the
  interpreter's `RETURN_SAFEPOINT` does the same.
- **Exceptions.** After any call or helper, a pending exception is looked
  up in the method's exception table at that bci. If it is handled there,
  execution jumps to the handler. If not, the frame is torn down with no
  result, as `main_loop` does on `throwing_exception`.
- **Bail-out.** Write the state back, set the bcp, and run `main_loop` on
  the same frame. Its teardown then returns from the method.

## Gates, before the compiler

1. **Profile.** Count entries and back-edges per method in Zero
   (`-Dzero.profile=<file>`, dumped at exit).
   - Do this for the warm-up and for the after-restore benchmarks
     (`frames`, seed switch).
   - It answers how many methods cover 80% and 95% of the work, which
     sizes the AOT set and the snapshot's code.
2. **Plumbing, by hand.** Write the compiled code for a small test method
   by hand (`AotProbe.fib`: self-calls, a call to an interpreted method
   that may throw, a loop with a poll), install it through the registry,
   and check:
   - the results;
   - a GC from another thread while it runs;
   - an exception through compiled frames, with the right stack trace;
   - a snapshot taken while a thread is parked under a compiled frame;
   - the speed-up against Zero.

## Then

3. The compiler (`aot/`: Java, ASM). It emits C++ for a list of methods,
   bytecode by bytecode with decache points, and bails out on anything
   not covered.
4. The profile's hot set, compiled and linked. Measure the benchmarks.
5. Coverage: exceptions handled in method, monitors, `invokedynamic`
   (bail-out first), switches, `long`/`double`.
6. Chrome.

## Results

(Each gate and step adds its result here, failures included.)

Machine: Intel i7-9750H, Linux 7.0, Node 24.18, emsdk 7.0.1. Date:
2026-12-18. Base commit 3427bc2; nothing committed, the HotSpot changes
are in `deps/jdksrc` (originals in `aot/hotspot-orig/`, the whole change as `aot/hotspot-aot.patch`). Build:
`out/snap-aot`, the release java.wasm with the AOSP runtime, as
`out/snap-native`.

### What was added to HotSpot

- `cpu/zero/aot_zero.hpp`: the contract above, as inline helpers.
  - Frame: `aot_enter`, `aot_leave`, `aot_return_*`.
  - Slots: locals and stack.
  - Calls: `aot_resolve_method` through the constant-pool cache, then
    `aot_invoke`.
  - Safepoints: `aot_poll`.
- `cpu/zero/aot_zero.cpp`:
  - the registry (holder, name, signature → code, installed as a
    `ZeroEntry`);
  - a weak `aot_generated_methods[]` that the compiler's output will
    define;
  - the profiler;
  - `AotProbe.fib` and `AotProbe.loop`, written by hand.
- Three hooks, all under `ZERO`:
  - `Method::link_method` installs a compiled entry as
    `_from_interpreted_entry`;
  - the interpreter counts at `method_entry` and at backward branches
    (`DO_BACKEDGE_CHECKS`, empty in Zero until now);
  - `before_exit` writes the profile.
- `-Daot.off=true` installs nothing, to time the same build interpreted.

### Gate 1: the profile

`-Dzero.profile=<file>` counts, per method, its entries and its backward
branches taken ("events"). Two cold runs of the Robolectric renderer
(`NATIVE=1`):

- boot: `hello` and `mount` of PeopleList, the warm-up the snapshot holds;
- bench: the same, then the two 20-frame benchmarks (`draw`,
  `recompose`).

The frames' profile is bench minus boot, matched by method name.

| | methods run | events | 50% | 80% | 90% | 95% | 99% |
| :-- | --: | --: | --: | --: | --: | --: | --: |
| boot | 42,121 | 428.7 M | 13 | 90 (6 KB) | 272 (19 KB) | 547 (40 KB) | 1,650 (106 KB) |
| 40 frames | 12,421 | 16.8 M | 35 | 262 (17 KB) | 669 (41 KB) | 1,335 (74 KB) | 3,802 (213 KB) |

Each cell gives the number of methods that cover that share of the
events, with their bytecode size in parentheses.

- **Concentrated.** The 95% set of the frames is 1,335 methods and 74 KB
  of bytecode. That is a small amount of generated C++. The boot's 95% set
  is a different 547 methods: class loading, jimage, hashing.
- **Mostly tiny JDK leaf methods.** By package:
  - `java/lang` 59%, `jdk/internal` 24%, `java/util` 7%;
  - Compose 1.8%, Robolectric 0.9%.
  - The top of the list is `Byte.toUnsignedInt`,
    `Preconditions.checkIndex`, `Objects.requireNonNull`,
    `String.isLatin1/charAt/checkIndex`, `StringLatin1.charAt`,
    `Integer.rotateRight`, `ArraysSupport.unsignedHashCode`.
  - String hashing and jimage lookups are still in the frames: classes
    are still being loaded while the benchmark runs.
- **Caveats.**
  - Events count calls and loop turns, not time: a long method body
    weighs as one entry.
  - A `Method*` reused after its class was unloaded adds to the first
    name seen.
  - The first dump crashed: it read names through `Method*` pointers whose
    classes had been unloaded. Names are now taken when a method is first
    counted.
- **What it means for the compiler.** Most of the work is calls to
  methods of 5 to 25 bytecode bytes. Gate 2 shows that a call through a
  full interpreter frame barely gains, so the compiler must inline these
  leaves into their compiled callers: static, private, final, or in a
  final class (`String`, `StringLatin1`, `Byte`, `Integer`,
  `Preconditions`). Compiling them one by one would not be enough.

### Gate 2: the plumbing, by hand

`aot/probe/AotProbe.java`, run under Node in `out/snap-aot`.

**Checks** (all held, on every run):

- **Results:** `fib(25)=75025`, `loop(3e6)=4539665749152`. Both are
  identical with `-Daot.off=true` and on the native JDK.
- **GC from another thread** (`System.gc()` in a loop, allocating 1 MB
  each turn) during 4 × (`fib(22)` + `loop(5e5)`): the same sum as
  interpreted.
- **An exception through compiled frames:** `check` throws below
  compiled `fib` frames. The trace is `check:13 fib:8 fib:9 fib:9 fib:9`,
  as with the interpreter and the native JDK, and `fib(10)=55` afterwards.
  The compiled frames are interpreter frames with their bcp set, so the
  stack walk sees nothing different.
- **A snapshot with a thread parked under compiled code:**
  - `AotProbe snap`: a thread waits on a monitor in `check`, below 19
    compiled `fib` frames. Asyncify unwinds through the generated C
    functions like any other.
  - Snapshot: 16 threads parked in 5 ms, 13.4 MB stored.
  - Two restores: the thread is released and finishes `fib(20)=6765`,
    then `loop` gives the right sum.
  - Restore takes 0.58–0.64 s; the answer comes 0.26–0.33 s later.

**Speed-up** (Node 24.18, medians of 5 runs, third iteration of each run):

| | interpreted | compiled | gain |
| :-- | --: | --: | --: |
| `loop(3e6)`, default tiers | 326 ms | 9 ms | 36× |
| `loop(3e6)`, TurboFan only (`--no-liftoff`) | 155 ms | 8 ms | 19× |
| `fib(25)`, default tiers | 171 ms | 88 ms | 1.9× |
| `fib(25)`, TurboFan only | 110 ms | 69 ms | 1.6× |
| 4 × (`fib(22)` + `loop(5e5)`) under GC, TurboFan only | 4,233 ms | 1,808 ms | 2.3× |

- **Loops gain the most.** The loop runs in C locals, with one relaxed
  load and test of the polling word per turn.
  - The first version took 67 ms. It called
    `SafepointMechanism::should_process`, whose `get_polling_word()` is
    an acquire load, and wasm compiles that to a load plus `atomic.fence`
    (an `mfence` on x86) every turn.
  - The disassembly (`llvm-objdump -d aot_zero.o`) showed the fence.
    Polling the word relaxed first, then `should_process` once it is
    armed, gives 8 ms.
- **Calls gain little.** `fib` is all calls, and each still goes through
  `InterpreterFrame::build`, the `ZeroEntry`, a lookup
  in the constant-pool cache, and the stack-pointer protocol.
  - So the gain is only the dispatch of about 10 bytecodes per call.
  - With the profile above, this sets the compiler's priorities:
    1. inline small leaves;
    2. direct calls between compiled methods once resolved (an inline
       cache holding the code pointer);
    3. a lighter frame build (precomputed per method).

**Verdict:** the plumbing holds. Results, GC, exceptions, stack traces
and snapshots are unchanged by compiled methods. On to step 3, with
inlining of leaves in its first version.

### Step 3: the compiler, and what the frames gained

`aot/compiler/AotCompiler.java` (Java 27, ASM 9.9) reads the classes (the
JDK image's jrt, then the renderer's classpath in order) and writes one C++
function per method plus the registry's table (`aotgen_*.cpp`).

- **Covered:** every bytecode but `jsr`/`ret`. That includes exception
  handlers in the method, monitors, `invokedynamic` and `invokehandle`
  (their appendix pushed as the interpreter does), switches,
  `long`/`double` and `multianewarray` (bail-out).
- **Rejected, so left interpreted:** synchronized, native and abstract
  methods, and `Object.<init>` itself. Calls to `Object.<init>` are
  skipped unless the class has a finalizer.
- **Matching:** the registry matches methods by holder, name and
  signature, then checks a guard: code size, max_locals, the class file's
  max_stack, and a hash of the bytecode over its stable operands.
  - Hidden classes (`LambdaForm$MH+0x…`) match by the name before the `+`.
  - The profiler appends the hash to their names, and the compiler takes
    them from `-Djava.lang.invoke.MethodHandle.DUMP_*` dumps, matched by
    descriptor and hash. Dumped LambdaForm methods carry debug names
    (`invoke070_LLI_L`).
- **Correctness test:** `aot/probe/AotTest.java`, 21 printed tests plus a
  bench. Compiled output equals interpreted output in every build here.
  The only differences from the native JDK are Zero's own messages
  ("/ by long zero", an empty ArrayStoreException message).

**More coverage made frames slower.** All runs in Node, medians of 5,
alternating runs, cold boot, draw / recompose `javaMs`:

| Build | Methods | Liftoff only | default tiers |
| :-- | --: | --: | --: |
| the frames' 99% set | 3,331 | 23.1 / 32.4 ms | 19.7 / 32.2 ms |
| the same + hidden LambdaForm classes + the rest of a new 99% | 7,429 | 24.8 / 35.8 ms | 25.2 / 37.0 ms |

- The extra methods are mostly tiny: every one still pays a full frame
  build.
- The code section grew from 42 to 71 MB, and V8 compiles it lazily
  inside the measured frames.
- Bail-outs were not the cause: there were none in the frames.
- So coverage past the hot core is the wrong lever. The per-call cost is
  the right one.

**Leaf inlining.**
- **What is inlined:** a callee of at most 35 bytes, with no call
  (except `Object.<init>`), no allocation, no loop, no monitor and no
  throw.
- **Why no frame is needed:** such a body reaches no GC point and no
  safepoint, so no stack walk can see that its frame is missing.
- **The guard:** the callee's entry must be that leaf's compiled code.
  - That proves the bytecode is the one inlined.
  - A virtual call that lands on an override fails the guard and takes
    the real call.
- **Failure before any store:** every way the body could fail (an
  unresolved field, a null, an index, a zero divisor, a finalizer) jumps
  to the real call. It is taken only before the body has written
  anything, so the call reruns the callee from its start.
- **The switch:** `-Daot.inline=false` turns inlining off in the same
  binary, for comparisons.
- **Results:**
  - AotTest's bench: 2,932 ms interpreted, 2,320 ms compiled, 1,685 ms
    compiled and inlined.
  - The renderer's frames: no measurable change (±5%, under a load of
    4–11).

**The Java was not the same as CheerpJ's.** motu's CheerpJ page runs
`packages/android-browser`'s patches.
- **What they change:** MotuPrefix rewrites every android.* delegator
  with a direct-call prologue (MotuDirect). Most framework calls then skip
  Robolectric's invokedynamic chain of MethodHandles.
- **What ran here before:** plain Robolectric, so every framework call
  went through that chain. Those were the hot interpreted LambdaForm
  classes.
- **What the spike now runs:** `robo/run-node.sh` with `DIRECT=1` runs
  the same Java as CheerpJ's page:
  - the prefixed framework jar from motu's build cache;
  - the engine-neutral loader patches first on the classpath
    (`build/robo-direct.jar`: SandboxClassLoader, MotuClassFix,
    MotuDirect, MotuBootClasses, MotuNativeCount);
  - not RoboCallSite, which only works around a CheerpJ bug.
- **A side effect:** MotuClassFix's CheerpJ workaround (anonymous classes
  reflect as top-level) makes Robolectric's teardown fail after the last
  answer. The frames are unaffected. CheerpJ's page never tears down.

**Against CheerpJ, same day, same machine, Chrome 158.**
- **Conditions:** pinned to cores 6–11, warm (second) pass, 30 frames per
  case, medians of 5 fresh pages.
- **CheerpJ:** `aot/cheerpj-bench.mjs`, on the page staged on 16 Dec.
- **Ours:** `aot/chrome-bench.js`, restoring a snapshot.

| Java time per frame | draw | recompose |
| :-- | --: | --: |
| CheerpJ (old figure, commit c9db9fc) | 9.6 ms | 17.3 ms |
| CheerpJ, remeasured | 10.9 ms | 20.8 ms |
| wasm JVM, hot95 + inlining, plain Robolectric (Node) | 20.5–24.1 ms | 30.6–34.1 ms |
| wasm JVM, the same build, direct calls | 13.7 ms | 20.0 ms |

- **Recompose matches CheerpJ.** Draw is about 25% behind.
- **What remains in draw** (profile of 60 warm draw frames, direct calls):
  - compiled code 35%;
  - the interpreter 27%;
  - frame builds 10%;
  - Skia's raster 8%;
  - runtime-dispatched GC barriers 3%.
- **Why the interpreter's share is still large:** the hot set was
  profiled without direct calls. A warm profile with them gives a
  different 95%: 2,179 methods.

**V8's dynamic tiering decides which hot set wins.** The direct-calls hot
set (`snap-d`, 3,127 methods, 45.6 MB) against the earlier one
(`snap-inl`, 1,259 methods, 30.9 MB), both with direct calls, Node,
1,200-frame runs, draw `javaMs` per 60-frame pass:

| Flags | `snap-d` | `snap-inl` |
| :-- | :-- | :-- |
| `--liftoff-only` | 11.8 ms | 12.6 ms |
| everything TurboFan (`--no-liftoff`) | **≈10 ms** | ≈11.8 ms |
| default (dynamic tiering), first passes | 15–22 ms | 11–14 ms |
| default, after ~1,000 frames | 11.1–11.8 ms | ≈10.6 ms |

- With all code optimized, the larger hot set is the faster one.
- Under dynamic tiering it starts slow and converges slowly. Thousands
  of hot functions wait for tier-up, and a few are huge:
  - `SnapshotStateObserver$ObservedScopeMap.recordInvalidation`: 3,001
    bytes of bytecode, 142 KB of wasm;
  - Liftoff code that collects tier-up feedback is slower than
    Liftoff-only code.
- V8 flags only shift this a little:
  - a lower tiering budget converges faster;
  - no inlining sits at 12–13 ms.
- A page cannot pass V8 flags anyway, so the generated code has to suit
  the default tiering:
  - fewer and smaller functions;
  - no giant methods (`--max-bytes`);
  - slow paths out of line (`AOT_COLD`).
- `aot_enter_k` builds a compiled method's frame with its sizes as
  constants and the mirror read raw. Under Liftoff it takes draw from
  14.1 to 11.8 ms. `-Daot.fastentry=false` switches it off.

**Chrome, alternating, warm.** CheerpJ and the wasm JVM (`snap-inl`,
direct calls), at a load of about 4, 3 rounds. The steady state is the
median of the last 5 draw passes of 60 frames:

| Round | CheerpJ draw, 2nd pass / steady | wasm JVM draw, 2nd pass / steady | CheerpJ recompose | wasm JVM recompose |
| --: | :-- | :-- | --: | --: |
| 1 | 11.4 / 10.4 ms | 13.6 / 12.0 ms | 22.0 ms | 20.3 ms |
| 2 | 10.9 / 10.3 ms | 14.2 / 12.9 ms | 41.5 ms | 20.5 ms |
| 3 | 10.6 / 9.0 ms | 22.4 / 21.4 ms (disturbed) | 20.2 ms | 24.1 ms |

Recompose is level with CheerpJ. Draw is about 2 ms behind, 15–25%. At
low load, single runs gave CheerpJ 9.1 / 18.3 ms and the wasm JVM 10.3
/ 15.1 ms.

**How many methods to compile.** `-Daot.max=N` installs only the first
N entries of the list, which is ordered hottest first. So one binary
(`snap-e`: 3,092 methods, `--max-bytes 500`, `AOT_COLD`) can compare
hot-set sizes. Node with default tiering, direct calls, six draw
passes of 60 frames, load 5–11:

| First N methods | Round 1, pass 1 → 6 | Round 2, pass 1 → 6 |
| --: | :-- | :-- |
| 200 | 25.8 → 14.5 ms | 13.0 → 12.8 ms |
| 500 | 14.4 → 12.3 ms | 13.3 → 11.1 ms |
| 800 | 13.5 → 12.3 ms | 12.0 → 11.0 ms |
| 1,100 | 13.7 → 12.3 ms | 12.9 → 11.1 ms |
| 1,700 | 16.7 → 11.5 ms | 16.7 → 13.1 ms |
| 2,300 | 14.9 → 12.4 ms | 16.0 → 13.9 ms |
| all 3,092 | 15.2 → 13.0 ms | 16.8 → 12.7 ms |

The best is about 800–1,100 methods: past that, each extra method
costs more in tier-up time than it saves.

### Step 4: the call, the hot set, and where the frame time goes (2026-12-19)

All Node numbers are from the snapshot bench with direct framework calls
(`DIRECT=1`). Each is a draw pass of 60 frames, rounds alternating, pinned
to cores 6–11, with the load noted.

**Direct calls between compiled methods (`snap-f`).**
- When the compiler knows a call's likely target (the method a static,
  special or virtual call resolves to, if compiled), it emits
  `aot_invoke_k`:
  - a direct wasm call when the callee's entry is that function;
  - otherwise the `ZeroEntry`, as before.
- 4,850 call sites use it.
- Gain: about 0.5 ms with the first 1,100 methods, within the noise at
  loads of 4–14. Never worse, so kept.

**Ranking by the right profile did not help.**
- After direct framework calls, a fully interpreted profile ranks
  methods differently: 28 methods make half the events, 1,334 make 95%.
- Lists built from it, with the hot LambdaForm shapes, lost to the old
  list's first 1,100 methods in every round, by 0.3–1 ms:
  - `snap-g`: that profile's 97%, 1,786 methods;
  - `snap-j`: the old first 1,100 plus the 374 methods still hot in the
    interpreter.
- In Chrome, with every function compiled by TurboFan up front
  (`--js-flags=--no-liftoff`), all 3,092 methods draw at 10.0 ms: no
  better than 1,100 methods at default tiers.
- So at steady state, a compiled small method costs about as much as
  interpreting it. The frame protocol dominates: about 100k calls per
  frame, so about 100 ns per call, body included.

**More inlining did not show either (`snap-k`).**
- Guarded leaves: a leaf may now hold an allocation, throw, call, cast
  or monitor, on a path that ends in `athrow`, before any store. The
  inlined body jumps to the real call there. This covers
  `Objects.requireNonNull` and `Preconditions.checkIndex`.
- The leaf closure compiles every leaf callee of the listed methods
  (162 added), so its entry check holds.
- Leaves went from 205 to 359, inlined call sites from 313 to 633. Draw:
  unchanged within 0.3 ms.
- AotTest gained guarded-leaf cases; compiled == interpreted == the
  native JDK, but for Zero's "/ by long zero".

**`Object.<init>` hand-written entry (`snap-h`).** With no finalizer it
returns without building a frame; with one it runs the interpreter's
normal entry. The finalizer check passes (200 of 200 finalized). The
AotTest bench improved, 1,800 → 1,381 ms. Frames: unchanged.

**Chrome 158, alternating, load about 2, 5 rounds each (medians).**

| | Draw, 2nd pass | Draw, steady (last 5 passes) | Recompose |
| :-- | --: | --: | --: |
| CheerpJ | 9.0 ms | 8.2 ms (still falling: 8.5 → 7.6) | 17.3 ms |
| wasm JVM, `snap-f`, first 1,100 methods | 10.3 ms | 10.0 ms (flat) | 15.3 ms |

- Recompose: 12% faster than CheerpJ.
- Draw: 1.3 ms behind on the second pass, 1.8 ms at steady state.
- CheerpJ's JIT keeps improving; our code is at its steady state by the
  second pass.

**Where a steady draw frame goes (named build, first 1,100 methods).**
- Compiled methods 36%, interpreter 29% (`main_loop` 24%), Skia 9%,
  HotSpot runtime 5%, frame build 4%, barriers 2%.
- Skia's top function is the scalar `portable::blit_row_s32a_opaque`
  (7.8%). Both stacks build Skia without SIMD (`-O2`, no `-msimd128`).
- Every frame, Robolectric probes `updateDisplayListIfDirty()` up the
  view hierarchy. That costs 3 `NoSuchMethodException`s and 6
  `getDeclaredMethod` scans (about 4,800 `String.equals`) per frame.
  It is the same Java code in CheerpJ.

**Open problems.**
- Not a JVM problem: a snapshot that restored fine for an hour and a
  half, then failed, had lost data. The disk filled up at about 01:30
  (ENOSPC). Files written just before it, still waiting to be written,
  were silently left with runs of zeros:
  - that snapshot;
  - `snap-f`'s `jdk.bundle.gz`;
  - its staged image.
  The failure showed only once their pages left the page cache. Keep
  /mnt/dev below full.
- With `--classes-dir` and no hidden entries in the list, the compiler
  compiles every dumped class whole (9,138 methods instead of 1,106).

### Step 5: the fence in every call — CheerpJ matched (2026-12-19)

**The cause.**
- On wasm32, Zero's `orderAccess_linux_zero.hpp` matches none of its
  ARM, PPC or X86 branches. Every light barrier therefore falls back to
  `__sync_synchronize()`: a wasm `atomic.fence`, which V8 compiles to an
  `mfence` on x86.
- HotSpot's generic `load_acquire` is a plain load followed by that
  barrier.
- `ResolvedMethodEntry::is_resolved` (`bytecode1()`/`bytecode2()`),
  `ResolvedFieldEntry::get_code()`/`put_code()`, `method()` and the mark
  and klass loads are all `load_acquire`.
- So every call and every field access paid a full fence, in the
  interpreter and in compiled code alike. That is why a compiled call
  cost as much as an interpreted one, and why compiling or inlining more
  changed nothing.

**The fix.** `os_cpu/linux_zero/atomicAccess_linux_zero.hpp`, for
`__wasm__` only, specializes `PlatformOrderedLoad<X_ACQUIRE>` and
`PlatformOrderedStore<RELEASE_X | RELEASE_X_FENCE>` with `__atomic_load`
and `__atomic_store`, as the aarch64 port does.
- WebAssembly's atomic accesses are sequentially consistent.
- An acquire load becomes a wasm `atomic.load`: a plain `mov` on x86,
  `ldar` on ARM. It is correct under wasm's memory model, not only on
  x86 hosts.
- A release store becomes an `atomic.store`.
- Standalone `OrderAccess` barriers are still fences, for example
  `storestore` on allocation. That is the next lever.

**Results.** Build `snap-q` = gen-f + the fix, `-Daot.max=1100`.
- AotTest bench: compiled 1,407 → 924 ms, interpreted 2,583 → 1,976 ms.
  Output unchanged, and compiled == interpreted.
- Boot to the snapshot point: about 100 → 73 s.
- Node, alternating with `snap-k`, 3 rounds, load about 2: draw passes
  9.7–10.2 → **6.8–7.5 ms**.

**Chrome 158, alternating with CheerpJ, 5 rounds, load 2–3
(medians).** The steady state is the median of the last 5 draw passes
of 60 frames.

| | Draw, 1st pass | Draw, 2nd pass | Draw, steady | Recompose |
| :-- | --: | --: | --: | --: |
| CheerpJ | 12.8 ms | 8.8 ms | 8.1 ms | 17.1 ms |
| wasm JVM, `snap-q` | 10.7 ms | **7.3 ms** | **7.2 ms** | **10.9 ms** |

The wasm JVM is faster than CheerpJ on every measure:
- draw: 17% on the second pass, 11% at steady state;
- recompose: 36%.

CheerpJ's last pass gets down to 7.5–7.7 ms; its trend is checked over
10 extra passes below.

**Longer runs.**
- In this harness, CheerpJ hangs whenever it gets more than 5 extra
  draw passes: 10 and 15 both hit the 20-minute timeout.
- Its steady state above is therefore its 5 last passes. Its last pass
  reached 7.5–7.7 ms.
- The wasm JVM over 17 passes, load 0.6: 8.9 ms first, then flat at
  6.8–7.4 ms.
- Frames are unchanged by the fix: every draw and recompose frame's PNG
  hash from `snap-q` equals `snap-k`'s (`9ab9cc2e…` draw, `87c5db90…`
  recompose).

**The remaining barriers (allocation and others) are not worth
loosening.**
- Standalone `OrderAccess` barriers (`storestore` on every allocation,
  `loadload`, `acquire()`, `release()`) are still `atomic.fence`, an
  `mfence` on x86.
- Experiment `snap-r`: those light barriers as compiler barriers only,
  which is HotSpot's x86 choice. Correct on x86 hosts, NOT on ARM hosts
  (Chrome on Apple silicon).
- Node, alternating with `snap-q`, 3 rounds, load about 3: last draw
  passes 6.8–7.2 against 6.9–7.3 ms, i.e. 0.1–0.3 ms (2–4%), about the
  noise.
- AotTest bench: equal (899/889, 991/988 ms).
- A safe version would need a host-architecture switch, and the page
  cannot reliably learn the CPU architecture. Reverted: wasm keeps
  fences for the standalone barriers. The acquire loads and release
  stores (step 5) were the barriers that cost.

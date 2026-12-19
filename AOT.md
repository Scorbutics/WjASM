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
2026-12-18. Base commit 3427bc2. The spike is committed on branch
`spike/wasm-jvm-snapshot` (f7f0c42, d20f2f0 and later); the HotSpot changes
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

**Open problems, since resolved (step 6).**
- Snapshots that failed after restoring fine for a while: not the JVM,
  and not only the disk filling up. See step 6, item 1.
- With `--classes-dir` and no hidden entries in the list, the compiler
  compiled every dumped class whole (9,138 methods instead of 1,106).
  Fixed in step 6, item 4.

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

### Step 6: the follow-ups (2026-12-19)

**1. The snapshot that stopped restoring: the machine's storage, now
checked on every restore.**
- **What failed:** restores of a snapshot that had worked, with
  different errors each time: `BootstrapMethodError`, "null function or
  function signature mismatch", out-of-bounds, a `java.wasm` that no
  longer compiled, or a bundle with a bad gzip checksum.
- **What it was:** files that read back with wrong bytes, with no I/O
  error and no mtime change:
  - `snap-k`'s `java.wasm` and `jdk.bundle.gz`;
  - the link output in `build/wasm`;
  - a snapshot fsynced a minute earlier.
  One of them (`build/wasm`'s `java.wasm`) later read back correct
  again, unchanged. A snapshot read correctly in one run failed its
  checksum in the next.
- **Where:** /mnt/dev is an ext4 image in a file on an exFAT partition,
  mounted through a loop device without direct I/O, so every block is
  cached twice. The machine was under heavy memory pressure (14 GB of
  RAM, its 16 GB swap file full). Files written and read back cold in
  tests (300 MB, one write or 64 KB writes from a SharedArrayBuffer)
  stayed intact, and no live file shares blocks with a damaged one. The
  damage came while another session's Swift build wrote on the same
  filesystem.
- **Caught in the act:** a 293 MB canary file, written once and never
  touched again, was checked cold every 2 minutes. At 07:13 the first
  3,584 bytes of one of its 4 KB blocks (7 of its 8 sectors of 512
  bytes) read as zeros, with no I/O error and no mtime change. ext4
  writes whole 4 KB blocks, so the damage is below it: the exFAT file,
  the loop device or the disk.
- **Not fixable from here.** That needs root: direct I/O on the loop
  device, or a native partition.
- **What the spike now does (`snap/integrity.js`):**
  - `package.sh` writes `<site>/SHA256SUMS` and reads the files back
    from disk, not the page cache, before it succeeds.
  - A snapshot is written beside and renamed into place, fsynced. It
    ends with a SHA-256 trailer of everything before it, and its header
    names the site it was taken on.
  - It records the size and mtime of every host file it holds open: a
    jar the JVM has open is mapped in its memory, so replacing it under
    a snapshot also breaks a restore.
  - `jvm-node.js` checks all of this before running, and `serve.js`
    checks before serving. A damaged or mismatched file is refused,
    with a message naming it. Each was tested: a flipped byte, a
    snapshot on another site, a replaced jar, a device file.
  - Cost per restore in Node: about 0.2 s for the site and 0.85 s for a
    430 MB snapshot (`SNAP_CHECK=0` skips both). The server checks once
    per file version.

**2. A second screen, same hot list: still ahead of CheerpJ.**
- **The list is already shared:** the 1,100-method set holds no app
  code. It is 952 JDK methods, 109 Android framework and Compose, and
  the rest Robolectric, Kotlin and libraries.
- **The second screen:** `ExpenseForm`, the app's "ready to save"
  evidence scenario (text fields, chips, checkboxes). The list was never
  profiled on it.
- **Method:** `aot/screens-bench.sh 5 r1`. Chrome 158 on an i7-9750H,
  pinned to cores 6–11, on 2026-12-19 at commit d20f2f0 plus this step.
  Each run is a fresh page, alternating CheerpJ and ours for each
  screen. Draw and recompose come from the second pass of 30 frames;
  "steady" is the median of 5 more draw passes of 60. Medians of 5 runs.
- **Load warning:** another session's Swift builds kept the load average
  at 4–17 (normally 2–3). Two of our expense runs jumped between 10 and
  22 ms from one pass to the next. Absolute numbers are about 25% above
  step 5's, but the order held in every run.

| Median of 5 (ms) | draw, 1st pass | draw | recompose | steady draw |
| :-- | --: | --: | --: | --: |
| People list, CheerpJ | 17.4 | 10.7 | 21.9 | 10.1 |
| People list, ours | 13.2 | 9.2 | 13.9 | 9.0 |
| Expense form, CheerpJ | 15.8 | 10.6 | 19.0 | 9.7 |
| Expense form, ours | 15.4 | 11.0 | 16.9 | 8.9 |

- **Reading:** on the new screen we are ahead in steady draw (8.9 vs
  9.7 ms) and recompose (16.9 vs 19.0 ms). The second-pass draw is
  even, because two runs were disturbed. A shared JDK, framework and
  Compose list carries over to a screen it was not profiled on.
- **Next:** rerun on a quiet machine.

**3. Download size and time to the first frame.**
- **Compression** (`aot/compress-site.js`): brotli at quality 9 with a
  16 MB window, zstd at level 15. `serve.js` serves the precompressed
  copy when the browser accepts it.

| What a first visit downloads | raw | brotli | zstd | gzip -9 |
| :-- | --: | --: | --: | --: |
| java.wasm | 38.6 MB | 6.6 MB | 6.8 MB | 9.4 MB |
| jdk.bundle.gz (already gzip) | 23.3 MB | 23.1 MB | 23.2 MB | 23.2 MB |
| snapshot (non-zero pages) | 430.5 MB | 77.8 MB | 83.4 MB | 104.3 MB |
| files pack (people) | 2.7 MB | 2.1 MB | 2.1 MB | 2.1 MB |
| **total** | **495 MB** | **110 MB** | **116 MB** | **139 MB** |

Decoding the snapshot in Node takes 2.2 s for brotli, 0.8 s for zstd
and 1.2 s for gzip.

- **First visit:** `aot/startup-bench.js`, Chrome 158, a fresh context
  with the cache off, the network throttled through CDP (Mbps /
  latency), medians of 3. "First frame" is the page's first answer: one
  drawn frame of the restored people list. CheerpJ's figure is from
  `cheerpj-bench.mjs` with `NET`: boot, mount and one frame. Its staged
  page downloads 93.5 MB.

| Time to the first frame | localhost | 100 Mbps / 20 ms | 25 Mbps / 40 ms |
| :-- | --: | --: | --: |
| ours, brotli (110 MB) | 6.7 s | 15.9 s | 46.4 s |
| ours, uncompressed (495 MB) | 8.0 s | 50.2 s | — |
| CheerpJ (93.5 MB) | 30.8 s | 37.2 s | 76.7 s (63–101) |

- **Where our time goes, localhost:** downloading and decoding take
  2.4 s and the restore 0.55 s. Then 3.6 s pass before the first frame:
  the restored JVM's first work, with wasm still in its baseline tier.
  On a network, the download dominates.
- **Verdict:** compressed, we reach the first frame well ahead of
  CheerpJ on every connection measured: 2.3 times sooner at 100 Mbps
  and 1.65 times at 25 Mbps. Uncompressed, the 430 MB snapshot would
  lose at 100 Mbps.
- **Still to gain:**
  - About 160 MB of the snapshot is likely the young generation's dead
    objects. A young GC and zeroing the free heap before the snapshot
    should bring it back to the ~272 MB seen when a snapshot fell right
    after a collection. This needs a native hook to run the GC.
  - Fetch the snapshot's pages lazily.
  - Cache for repeat visits: `serve.js` sends no-cache.

**5. The snapshot, shrunk from 430 to 250 MB.**
- **Why it was big:** a snapshot stores every non-zero 64 KB page, and
  dead objects keep their bytes. A heap that shrinks gives pages back
  without clearing them either.
- **The fix, in two parts:**
  - `MotuSnapGc` (`robo/direct-patches`), asked by `jvm-node.js`
    (`SNAP_GC=1`) through a file in the JVM's `/tmp` before the threads
    park. It runs a full GC, allocates arrays over the old and young
    generations' free space (Java zero-fills them), drops them and
    collects again. It takes about 0.7 s.
  - `-Xms512m` in DIRECT runs (`XMS`): in wasm the heap's reservation is
    linear memory anyway, so committing all of it costs nothing. The heap
    then never gives pages back, and the zeroing reaches every free
    page.
- **Without `-Xms`**, the result varied with the heap's history: 231 to
  389 MB.
- **Result:** 250.3–250.7 MB stored, over three takes. Brotli brings it
  to 59.9 MB (from 77.8), so a first visit downloads about 92 MB, less
  than CheerpJ's 93.5 MB. Frames are pixel-identical and runs end with
  `OK`.
- **What remains:** about 60 MB of live heap, 64 MB of metaspace,
  native memory (Skia, fonts, AOSP), and the survivor spaces (2 × 17 MB,
  which Java cannot fill).

**Measured again on the 250 MB snapshot (2026-12-19, 09:00–10:00).**
Chrome 158, `aot/screens-bench.sh 5 final` and `aot/startup-bench.js`.
The load average was 3–16 (other sessions' builds), so differences under
about 1 ms are noise.

| Median of 5 (ms) | draw, 2nd pass | recompose | steady draw |
| :-- | --: | --: | --: |
| People list, CheerpJ | 9.7 | 19.4 | 8.7 |
| People list, ours | 9.4 | 13.8 | 8.4 |
| Expense form, CheerpJ | 11.4 | 21.8 | 8.7 |
| Expense form, ours | 8.5 | 14.4 | 9.1 |

| First visit, first frame (median of 3) | localhost | 100 Mbps / 20 ms | 25 Mbps / 40 ms |
| :-- | --: | --: | --: |
| ours, 250 MB snapshot (91.9 MB brotli) | 5.4 s | 13.3 s | 39.0 s |
| ours, 430 MB snapshot (110 MB brotli) | 6.7 s | 15.9 s | 46.4 s |
| CheerpJ (93.5 MB) | 30.8 s | 37.2 s | 76.7 s |

The committed heap did not slow frames down.

**Kept in the spike now:** the list in use (`aot/lists/hot-1100.list`)
and the helpers (`aot/tools/`: `frames.py`, `hotset.py`, `pnghash.py`,
`wasmnames.py`, `evict.py`).

**4. The two smaller items.**
- **The teardown error with direct calls** ("did not recognize
  serviceFetcher class name android.app.SystemServiceRegistry$44"):
  - MotuClassFix's CheerpJ workaround drops an anonymous class's
    InnerClasses self-entry and its EnclosingMethod. Robolectric's reset
    walks up to the first class with a canonical name, and finds `$44`
    itself.
  - The workaround runs twice: at run time, and ahead of time, when
    MotuPrefix stages the framework jar.
  - The spike keeps a copy (`robo/direct-patches`, `robo/direct-tools`)
    gated by `-Dmotu.classfix.inner=false`, and `robo/build-direct.sh`
    restages the jar with it. motu's packages are unchanged.
  - Result: the run ends with `OK (1 test)`, exit 0, and the frame is
    identical (PNG hash `d4d4af7e`).
- **The compiler:** dumped classes are compiled whole only without a
  list. A list with no hidden entries now gives 1,144 methods (1,009
  listed plus 135 leaf callees).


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

# Spike: Robolectric on OpenJDK in WebAssembly, with snapshots

Plan: https://claude.ai/artifact/UFQ4kxuNuCTvuDn9xV43sD

Base: [browser-jvm](https://github.com/uhvesta/browser-jvm) at f04b2d4 (OpenJDK
jdk27u 2db5acca, tag jdk-27.0.1.1-ga, + its 3 patches), cloned into
`browser-jvm/` (ignored). Built by hand with `./build.sh` (browser-jvm's
`port/build.sh` with the variables set), not Bazel: same emsdk (7.0.1) as the
pin, same sources and checksums, and no extra copies of a 900 MB tree.

Machine: Intel i7-9750H (6 cores, 12 threads), 14 GB RAM, Linux 7.0, Node
24.18, Google Chrome 158.0.8127.88 (headless, driven by Playwright 1.62.1),
emsdk 7.0.1. motu base commit 3427bc2; the spike's own code was not yet
committed when these numbers were taken. Times are medians of 5 runs unless
a row says otherwise.

## Phase 0: reproduce the base (done, 18 Dec 2026)

Built as browser-jvm builds it, then run under Node and in Chrome.

| | Result |
| :-- | :-- |
| Host JDK build (needed to build the wasm one) | 13 min 13 s wall, 1.45 GB peak RSS, 1.4 GB on disk (1 run) |
| wasm JDK: configure + make | 7 min 11 s wall, 1.34 GB peak RSS, 1.2 GB on disk (1 run) |
| `java.wasm` | 4.9 MB (1.7 MB gzip) |
| `jdk.bundle.gz` (browser-jvm's module list, jlinked) | 18 MB |
| browser-jvm `tests/smoke_test.js` (Node) | passes: "Hello, wasm JVM!" |
| `java -version`, Node, whole process | 0.92 s |
| `java -version`, Chrome, page load to exit | 0.80 s (0.39 s of it fetching the bundle and compiling) |
| `javac Hello.java`, Node | 5.78 s |
| `java Hello`, Node | 1.02 s |

Threads, with the default G1 collector: the VM starts 14 pthreads (GC
Thread#0 and #1, G1 Refine Control, G1 Refinement Workers#0, G1 Service,
VM Periodic Task Thread, VM Thread and 7 JavaThreads), plus `main` and
the launcher's own thread. Java sees 6: main, Finalizer, Common-Cleaner,
Notification Thread, Reference Handler, Signal Dispatcher.

- `-XX:+UseSerialGC` drops it to 9 started.
- Adding `-XX:+ReduceSignalUsage -XX:-UsePerfData -XX:+DisableAttachMechanism`
  drops it to 8 started, and 5 Java threads (no Signal Dispatcher).

In Chrome, a program that lists its threads takes 1.51 s from page load to
exit with G1, and 1.26 s with the spike's flags (below).

The spike's flags from here on: `-XX:+UseSerialGC -XX:+ReduceSignalUsage
-XX:-UsePerfData -XX:ReservedCodeCacheSize=16m
-XX:CompressedClassSpaceSize=64m -XX:MaxMetaspaceSize=128m -Xmx128m -Xms16m`.
The reservation sizes matter here and nowhere else. browser-jvm turns
HotSpot's address-space reservations into real allocations. With `-Xmx256m`
and the default reservations, linear memory grows to 3.8 GB, almost all of
it zero. With these flags it stays at 256 MB.

## Phase 1 approach: why Asyncify, not hand-written re-entry

Zero runs each Java call as a C++ recursion (`ZeroInterpreter::main_loop` →
`invoke_method` → `normal_entry` → `main_loop`). Its `main_loop(recurse)` can
rebuild that recursion for interpreter frames (it exists for deopt), but a
parked thread's wasm stack also holds HotSpot's own C++ frames: the launcher
and JNI for `main`, `JavaCalls::call_helper` and the entry frame, then the
native frames of the wait (`JVM_MonitorWait` → `ObjectMonitor::wait` →
`PlatformEvent::park` → `pthread_cond_wait`), with live C++ objects
(`ObjectWaiter`, `ThreadBlockInVM`) between them. A resume routine per
thread kind would have to rebuild all of that by hand.

So approach 2 (park every thread, start fresh workers that re-enter it) is
kept, with approach 3's mechanism to capture each stack:

- Every blocking wait in the program ends in `emscripten_futex_wait`; it is
  wrapped (`-Wl,--wrap`). A snapshot request wakes every waiter, and each one
  unwinds its own wasm stack with Asyncify into a buffer in linear memory.
- Then linear memory alone is the snapshot: the registry of threads, their
  Asyncify buffers, shadow stacks, TLS blocks and the heap are all in it.
- A restored instance fills its memory before instantiation, skips the
  constructors, starts a worker per parked thread for the same `pthread_t`,
  sets its TLS base and stack pointer, and rewinds it. The wait returns 0: a
  spurious wake-up, which every caller of a futex wait already handles.

Code: `snap/snap.h`, `snap/snap.c`, `snap/snap.js` (overrides Emscripten's
`invokeEntryPoint`), `snap/snap-node.js` (run / snapshot / restore).

## Phase 1a: the mechanism on a C program (done, 18 Dec 2026)

`snap/proto.c`: three workers recurse 300, 350 and 400 levels, keeping state
in wasm locals, shadow-stack arrays and TLS, then wait on a condition
variable at the bottom; `main` (itself a pthread, `PROXY_TO_PTHREAD`) takes
the snapshot. Node 24.18, emsdk 7.0.1, `-O2`.

| | Result |
| :-- | :-- |
| Plain run | checksum `3e6eac378166179a` |
| Snapshot (4 threads parked) | 64 MB raw, written in 200–270 ms |
| Restore in a fresh process, ×3 | 4 threads resumed in 225–325 ms from process start; checksum `3e6eac378166179a` each time |
| Mutation: TLS base not restored | checksum `3e6eac378160e833`: the test catches it |

What this does not yet cover, and the JVM will need:

- Emscripten's JS-side state: the in-memory file system and open file
  descriptors live in JS objects, not linear memory.
- Monotonic time: `performance.now()` restarts near 0 in a new process, so
  `System.nanoTime` would go backwards.
- A snapshot without exiting: the original process ends once it is written.

All three are handled in Phase 1 below.

## Phase 1: the gate, a plain JVM saved and restored (passed, 18 Dec 2026)

**Result: a warmed JVM can be saved and restored, threads included, in a
fresh Node process and in a different Chrome tab.** Two restores of one
snapshot print the same output.

### What is snapshotted

`probes/SnapProbe.java snap` builds state before the snapshot and checks it
after:

- a 2,000-entry map;
- a class loaded only after the restore (`Loaded`, its static initializer
  stamps a value);
- a thread parked deep in `Object.wait`;
- a 4-thread executor pool, warmed before the snapshot and used after it;
- `System.gc()` after the restore, then allocation.

`Snap.take()` (a JNI native) parks every thread and hands memory to the host.
`Steps.java` runs more work after the take, and `Taker.java` takes the
snapshot from a thread other than `main`.

Both builds print the same output as a run without a snapshot:

```
Snap.take() = 1, generation 1, nanoTime moved forward
state sum 2664667000 (expect 2664667000)
class stamp 4890700225552620805 = 4890700225552620805
waiter saw 2000, pool warmed 2584 then 6765
string hash -1080774832
threads now 5
```

### Results

| | Node (`snap/jvm-node.js`) | Chrome (`snap/web/`) |
| :-- | :-- | :-- |
| Snapshot: linear memory → stored | 256 MB → 11.1 MB (2.9 MB gzip) | same |
| Snapshot: page scan + write | 87 ms | 299 ms (scan + IndexedDB put) |
| Restore: 12 threads resumed, from process or page start | 425 ms | 590 ms (497 ms of it fetching the bundle and compiling `java.wasm`) |
| Restore: the program's own output starts | — | 987 ms |
| Restore: program done | 924 ms | 1,319 ms |
| Same program without a snapshot, start to done | 1.76–2.0 s | 1.21 s (plain build), 1.73 s (snapshot build) |
| Restores identical | 5 of 5 | 5 of 5 rounds, two restores in fresh tabs each |
| `System.gc()` after restore | works | works |

Chrome restores run in a different tab from the one that took the snapshot.
The snapshot travels through IndexedDB. Node restores run in a fresh process.

### What the JVM needed beyond the C prototype

- **libffi.** Its wasm32 `ffi_call` is JavaScript, and Asyncify cannot unwind
  through JS frames. Every JNI call goes through it, so a thread parked in
  `Object.wait` has it on its stack. `--wrap=ffi_call` replaces it with
  generated typed `call_indirect` trampolines (`snap/gen_ffi.py`). These
  cover every int/long signature up to 8 arguments and every
  int/long/float/double signature up to 4. Anything else falls back to the
  JS version. A snapshot taken while a thread sits in that fallback aborts
  with a message; it does not write a broken snapshot.
- **The start-up of a restored thread.** Emscripten's `establishStackSpace`
  starts a worker's stack pointer at the top of its stack and runs C code
  there. That clobbered the outermost frames of the thread being restored.
  It is overridden to start at the saved stack pointer.
- **Thread-locals reached through GOT globals.** This was the hardest one,
  and the reason restores crashed for a long time while in-place continues
  worked. Code built position-independent reaches some thread-locals
  (`Thread::_thr_current`, `__THREW__`, the libc locale…) through per-instance
  wasm globals (`GOT.data.internal.<name>`). These globals hold absolute
  addresses into the TLS block. A fresh worker's start-up allocates a new TLS
  block and points them there. Setting `__tls_base` back was not enough:
  `Thread::current()` read the new, zeroed block. HotSpot then failed in
  places that seemed unrelated: Zero's `native_entry`, `ObjectMonitor::wait`,
  `VMThread::execute`. The fix calls `__wasm_init_tls` on the saved block,
  which also re-applies the relocations, and keeps the block's contents
  around the call (`snap_set_tls_base` in `snap/snap.c`). Lesson for later
  phases: anything a worker instance holds outside linear memory must be
  rebuilt on restore. A wasm instance's globals and table are per worker.
- **JS-side state.** Emscripten keeps the file system and open descriptors
  in JS. The snapshot keeps:
  - each open descriptor's path, flags and offset (here only fd 3,
    `/jdk/lib/modules`);
  - the files under `/work` and `/tmp`;
  - the working directory.

  The JDK itself is reloaded from its bundle.
- **Time.** With pthreads, `emscripten_get_now` is `timeOrigin +
  performance.now()`, an epoch-based value. `System.nanoTime` keeps moving
  forward across a restore, and the probe checks it.
- **Sparse memory.** Only non-zero 64 KB pages are stored. The page scan
  costs about 0.3 ms per MB of linear memory, so the flags that keep memory
  at 256 MB matter. At 3.8 GB the scan took 1.3 s even with `memcmp` (4–6 s
  with the first JS loop).

### Costs and open points

- **Asyncify doubles `java.wasm`**: 4.9 → 10.1 MB, or 1.7 → 2.8 MB gzipped.
  The same program runs about 43% longer in Chrome (1.21 → 1.73 s), start-up
  included. Not tried yet: limiting instrumentation to the functions that
  can be on a parked stack (`ASYNCIFY_ONLY` or a remove-list).
- **Node only**: after a restore, the process lingers about 13 s after the
  JVM exits while V8 optimizes the 10 MB module in the background. With
  `--liftoff-only` the whole restore process takes 0.80 s. Chrome does not
  show this (and caches compiled code); it does not affect the numbers above.
- **Not covered yet**:
  - a snapshot taken while a thread waits for the main thread to run a
    proxied system call;
  - JS-side state other than the file system (stdin attached by
    browser-jvm's host, timers).

  SnapProbe does not exercise these. Phase 2 will.
- **Debugging aids kept in the code**:
  - `SNAP_DEBUG=1` logs each thread as it parks and comes back;
  - `SNAP_VERIFY=1` diffs the file against live memory, and memory after
    restore start-up against the file;
  - `SNAP_WATCH=addr,…` reports when watched words change after a restore;
  - `SNAP_BARRIER=n` holds the restored threads until all have started.

### How to run it

```sh
SNAP=1 ./build.sh make static-jdk-image && ./package.sh snap   # or copy java.js / java.wasm into out/snap
cd probes/classes
F="-XX:+UseSerialGC -XX:+ReduceSignalUsage -XX:-UsePerfData -XX:ReservedCodeCacheSize=16m -XX:CompressedClassSpaceSize=64m -XX:MaxMetaspaceSize=128m -Xmx128m -Xms16m --enable-native-access=ALL-UNNAMED"
node ../../snap/jvm-node.js snapshot ../../out/snap . /tmp/p.snap $F SnapProbe snap
node ../../snap/jvm-node.js restore  ../../out/snap . /tmp/p.snap
# Chrome:
node ../../snap/web/serve.js 8870 &   # COOP/COEP static server
node ../../snap/web/drive.js 5        # run, snapshot, restore ×2 in new tabs; medians
```

## Phase 2: Robolectric on Zero, without native graphics (runs; Node, 18 Dec 2026)

**Result: motu's own Android renderer runs on the wasm JVM and returns
correct semantics for seeded states.** Warm, switching state by seed takes
0.27–0.59 s. Getting warm takes about 2.5 minutes on the interpreter, and
that is what the snapshot must remove (Phase 3). Chrome is not measured yet
for this phase.

### What runs

This is not a toy test. It is motu's renderer as the lagoon uses it: the
JUnit test `dev.motu.android.MotuRenderer` with android-hello's unit-test
classpath (`./gradlew :app:motuClasspath`, 198 entries, 285 MB).

- **Stack:** Robolectric 4.18.1, android-all-instrumented 15
  (`-i7`, pre-instrumented), and Compose from BOM 2026.08.00.
- **Transport:** NRP over stdin/stdout (`-Dmotu.transport=stdio`).
- **Target:** `PeopleList` mounted with the two seeds in android-hello's
  `people-list.evidence.ts`. Both are built by `robo/nrp-script.js` from the
  app's own `sample_group.json`.
- **Commands:** `robo/run-node.sh`, and `JVM_SCRIPT` in `snap/jvm-node.js`.

The semantics match a native JDK 27 run of the same renderer, node ids
included:

```
RadioButton "Ana" [click]
RadioButton "Ben This is me" [click] [selected]
RadioButton "Chloé" [click]
RadioButton "Dev" [click]
```

### What it needed

- **`java.desktop`: yes.** Robolectric's LEGACY graphics uses
  `java.awt.geom.Path2D` (the legacy Path shadow) and `BufferedImage` (legacy
  bitmaps). browser-jvm does not build `java.desktop`.
  - For the spike, the host build's `java.desktop` classes are packed as a
    `linux-wasm32` jmod with no native libraries
    (`build/desktop-jmod/`, `JMODS_EXTRA` in `package.sh`).
  - The pure-Java parts work. Anything that needs `libawt` fails: a mount
    that asks for a PNG frame fails on `BufferedImage`. So Phase 2 asks for
    `"frame": "none"` (semantics only).
  - Pixels in LEGACY mode would need `libawt` (and `libmlib_image`) compiled
    for Emscripten. Phase 4's native graphics would replace that path anyway.
- **`-Drobolectric.sqliteMode=LEGACY`.** SQLite defaults to NATIVE in 4.18.1,
  and that alone makes Robolectric load its native runtime, which has no
  wasm build (`AndroidTestEnvironment.shouldLoadNativeRuntime`).
- **`-Drobolectric.offline=true` and `robolectric.dependency.dir`** pointing at
  the android-all jar. Otherwise Robolectric tries to download it, because
  `HOME` inside the JVM is not the user's.
- **Standard input.** Two problems:
  - `FileInputStream.available()` asks `ioctl(FIONREAD)`, which Emscripten's
    tty does not answer; the JDK then tries `lseek` and fails with "Invalid
    seek". The driver answers FIONREAD, as browser-jvm's host does.
  - For a long-lived renderer, input must wait rather than end, so the driver
    uses browser-jvm's `stdin.c` shim, which waits on the reading thread.
- **Jars.** In Node, the host paths are mounted at the same paths. The
  browser needs them as slices of a cached bundle; not done yet.

### Timings (Node 24.18, `--liftoff-only`, `-Xmx512m`, 1 run each so far)

| | wasm JVM | Native JDK 27 (same renderer, same flags) |
| :-- | :-- | :-- |
| JVM up (`JUnit version` printed) | 2.5 s | — |
| Robolectric sandbox created | 46.8 s | — |
| Test body entered (app set up) | 135.5 s | — |
| Renderer ready (first `setContent` and settle) | 151 s | 0.5 s after the sandbox |
| First mount (Compose cold) | 16.9 s | — |
| Next mounts by seed | 0.59, 0.27, 0.28 s | — |
| Whole run | 175 s | 7.2 s |
| Peak RSS of the Node process | 794 MB | — |

`motu.trace` puts the time in three places:

- **Sandbox start, 44 s:** class loading and Robolectric's set-up in the
  interpreter.
- **Application set-up, 89 s:** the biggest share, before the test body.
- **The first composition:** 15 s for `setContent`, then 17 s for the first
  real mount.

All of it is one-off warm-up. The 1-second target for switching state by seed
is met once warm.

## Phase 3: snapshot a warm Robolectric (works in Node and Chrome, 18 Dec 2026)

**Result: a warm renderer is restored in a fresh process. The semantics of
a state the snapshot never saw come back 1.9 s after process start; switching
by seed then takes about 0.37 s. Five restores give identical semantics.**

### What is snapshotted

- **Warm-up** (`robo/warm.nrp`): `hello`, then PeopleList mounted with the
  "nobody picked" seed. This boots the sandbox, sets up the app, loads
  Compose and composes once. Then `!snapshot`.
- **Who takes it.** The host, not Java. `snapRequest()` asks every thread to
  park at its next wait. The host polls `snapCounts()` until all have (14
  threads, parked in 5–11 ms), then writes memory and JS-side state. The
  renderer needs no change.
- **After restore** (`robo/after.nrp`): the "Ben is me" seed (not seen before
  the snapshot), then "nobody picked" again, then `shutdown`.

### Results (Node 24.18 `--liftoff-only`, release build, medians of 5)

| | Result |
| :-- | :-- |
| Warm-up before the snapshot (cold path, for reference) | 172 s to `ready`, 199 s to the first mount |
| Snapshot: linear memory → stored | 857 MB → 219 MB (65.7 MB gzip -1, 54.9 MB zstd -3) |
| Snapshot: park + write | 11 ms + 332 ms |
| Restore: 14 threads resumed, from process start | 864 ms |
| A new state's semantics, from process start | 1,860 ms (995 ms after resume) |
| Switching back by seed | 374 ms |
| Restores identical | 5 of 5 (only the renderer's own `ms` timing field differs) |
| Peak RSS of the restoring process | 1.08–1.20 GB |

Against the go criteria (Chrome numbers still to come):

- **Switching by seed under 1 s on the interpreter: met** (0.37 s; the first
  mount of a never-seen state takes 1.0 s).
- **First semantics after restore: 1.9 s in Node.** The 3 s target is for
  a first live frame. Frames need Phase 4.
- **Identical restores: met** for semantics.

### What had to change

- **A thread waiting for a proxied call must not park.** The first warm
  snapshots restored with an `unreachable` trap in Zero's `native_entry`, and
  an in-place continue failed the same way. With the parking stacks logged
  (`SNAP_DEBUG`), one thread stood out: it was inside a `write` to stdout,
  which Emscripten proxies to the main runtime thread through JS
  (`_fd_write` → `proxyToMainThread`). Those JS frames sat between its wasm
  frames, and Asyncify cannot save them.
  - It happened because the host asks for the snapshot as soon as it reads
    the reply, while the renderer's write of that reply is still in
    progress.
  - Fix: `proxyToMainThread` is overridden in `snap/snap.js` to count
    proxied calls per thread. `__wrap_emscripten_futex_wait` does not park
    while the count is non-zero (libffi's JS fallback is counted the same
    way). The call completes, and the thread parks at its next wait.
  - Since then a request no longer has to wait until every thread is idle:
    any thread inside a system call finishes it first.
- **Standard input that waits instead of ending** (browser-jvm's `stdin.c`),
  so the renderer's reader thread parks like any other.

### Open points

- **Size.** 219 MB stored, 55–66 MB compressed. Most of it is the heap and
  metaspace of a full Robolectric + Compose sandbox.
  - Not tried yet: a GC just before the snapshot, a smaller `-Xmx`, and
    dropping pages that are free in malloc.
  - Splitting a shared base (JVM, Robolectric, framework) from per-app layers
    is still the open question in the plan.
- **The class-path files.** Handled for Chrome below. In Node the host
  paths are mounted.

### In Chrome

The snapshot taken in Node is restored in a Chrome tab: the same `java.wasm`
and the same JDK bundle, served by `snap/web/serve.js`. The page
(`snap/web/` with `&snap=`, `&files=`, `&script=`) does three things:

- fetches the gzipped snapshot and decompresses it as it streams in;
- creates the host files the restored JVM needs;
- feeds the after-restore script on standard input, one message per answer.

Driven by `robo/drive-chrome.js`, each run in a fresh browser context.

**The class-path files are the size of what a restore reads, not of the
class path.**

- After the restore (two mounts, then shutdown), the JVM reads 1.9 MB from
  14 of its files (`JVM_READS` in `snap/jvm-node.js`), 0.96 MB of it from
  the 197 MB android-all jar.
- `robo/pack-reads.js` packs those 4 KB pages, plus the size of every
  host file the snapshot holds open (195 files). The page creates each one
  at its real size, backed only by those pages (a node like Emscripten's
  `createLazyFile`); a read anywhere else fails with EIO instead of reading
  zeros.
- The pages must come from a run of the same snapshot and requests. Other
  seeds may load classes this run did not. A real version would fetch
  missing ranges on demand, which needs a worker host, since synchronous
  fetches are not allowed on a page's main thread.
- A bug found on the way: the packer first included `/dev/random` and
  `/dev/urandom`, which the JVM keeps open and the host also has. Written
  as files, they replaced Emscripten's devices with empty files, which would
  have broken randomness after a restore. Only paths under the mounted host
  directories are packed now.

| (Chrome 158, medians of 5, fresh context each) | Result |
| :-- | :-- |
| Downloaded | 64.6 MB: snapshot 62.6 MB gzip + files 2 MB (+ the JDK bundle, 23 MB, and `java.wasm`, 10 MB, cached in a real deployment) |
| Fetched, decompressed, compiled | 1.58 s |
| 14 threads resumed | 1.88 s (the snapshot's own state is live from here) |
| A new state's semantics | 3.47 s (1.6 s after resume) |
| Switching back by seed | 0.44 s |
| Semantics identical across runs | 5 of 5 |
| Tab memory (`measureUserAgentSpecificMemory`) | 938 MB (857 MB of it linear memory) |

Notes on these numbers:

- **Memory.** It was 1,637 MB before two fixes: packed files created at full
  size (497 MB of zeros), and the decompressed snapshot kept after it was
  copied into memory.
- **The downloads.** Everything was served from localhost, so the download
  time here is decompression and copying, not network transfer.
- **Speed.** After resume, Chrome is slower than Node with `--liftoff-only`
  (1.6 s against 1.0 s for the first new state).

Against the go criteria in Chrome:

- **Switching by seed under 1 s: met** (0.44 s; the first new state takes
  1.6 s after resume).
- **Restore to the snapshot's own state live: 1.9 s.** A different seeded
  state takes 3.5 s.
- **The 3 s target for a first live frame** still depends on frames
  (Phase 4) and on what is cached between visits.
- **Identical restores: met** for semantics.

## Phase 4: native graphics (passes in Node and Chrome, 18 Dec 2026)

**Result: a seeded state's pixel frame appears on a page's canvas after a
restore, identical on every restore. It is also byte-identical to the frame
the same renderer draws on a native JDK with Robolectric's own prebuilt
native runtime.**

The frame of a state the snapshot never saw is on the canvas:

- in Chrome, 4.5 s after the page starts;
- in Node, 2.2 s after the process starts.

Switching back by seed takes 0.83 s in Chrome and 0.60 s in Node.

### What was built

- **Robolectric's native runtime, compiled for java.wasm.** This is AOSP's
  host `libandroid_runtime` with hwui (Skia CPU), minikin, HarfBuzz,
  FreeType, ICU, libpng/jpeg/webp and androidfw.
  - Built from motu's CheerpJ port (`packages/android-browser/aosp-wasm`),
    copied into `aosp/`. Only the flags changed:
    - `-pthread`, because java.wasm has threads and shared memory;
    - Emscripten's JS exceptions and longjmp instead of wasm exception
      handling, to match how java.wasm is built.
  - 1,795 compiles, 42 archives, 242 s on 12 threads.
  - Its own Skia was not needed: the AOSP Skia is the one hwui is written
    against.
- **Linked statically into java.wasm.**
  - `build.sh` with `AOSP_LIBS=build/aosp-native` links
    `libandroid_runtime.a` as a whole archive, the rest as a group, plus
    `-fexceptions`.
  - No undefined symbols. The link takes 160 s without these libraries and
    340 s with them.
- **Loaded as a built-in library.** A static JDK treats `System.loadLibrary(x)`
  as built in when `JNI_OnLoad_x` exists.
  - `snap/android_onload.c` defines `JNI_OnLoad_android_runtime`. It calls
    the library's own `JNI_OnLoad`, which registers 926 natives. The
    generated dlsym table picks it up like any shim.
- **The Java side.** A copy of motu's patched `DefaultNativeRuntimeLoader`
  (`robo/patches/`, built to `build/robo-patches.jar` and put first on the
  class path) gets a `-Dmotu.zero=true` branch.
  - It sets the same system properties as the CheerpJ branch, then calls
    `System.loadLibrary("android_runtime")`.
  - Fonts and ICU data are the files the CheerpJ stage already serves
    (`examples/android-hello/motu/android/build/web/native/`).
  - Run with `-Drobolectric.graphicsMode=NATIVE` (`NATIVE=1` in
    `robo/run-node.sh`). SQLite stays LEGACY.

| | Result |
| :-- | :-- |
| `java.wasm` with the graphics stack | 22.2 MB, 7.6 MB gzip -1 (Phase 3: 10.1 MB, 2.8 MB) |
| Cold run to `ready` (Node, `--liftoff-only`, 1 run) | 192 s; first mount with a frame 18.5 s; next mount 2.2 s |
| Warm snapshot (hello + one mount with a frame) | 15 threads parked in 5 ms; 857 MB → 267 MB stored, 81.8 MB gzip -1; written in 514 ms |
| Files a restore reads | 1.8 MB from 14 files; no font is read again, since fonts are already in memory |

### Results (release build, medians of 5)

After restore, the script mounts the "Ben is me" seed with a PNG frame
(never seen before the snapshot), then "nobody picked" again.

| | Node 24.18 (`--liftoff-only`) | Chrome 158 (fresh context each run) |
| :-- | :-- | :-- |
| Snapshot fetched, decompressed, compiled | — | 1.78 s |
| 15 threads resumed | 0.89 s | 2.21 s |
| A new state's frame (Node: reply; Chrome: on the canvas) | 2.17 s | 4.46 s |
| Switching back by seed, with its frame | 0.60 s | 0.83 s |
| The same two mounts with `frame: "none"` | 1.89 s, then 0.30 s | — |
| Frames identical across restores | 5 of 5 | 5 of 5 (PNG bytes and canvas pixels) |
| Memory | 1.2–1.4 GB peak RSS | 940 MB (`measureUserAgentSpecificMemory`) |
| Downloaded | — | 79.9 MB: snapshot 77.9 MB, read pages 1.9 MB (+ `java.wasm` and the JDK bundle, cacheable) |

The frames:

- The "Ben is me" state is PNG `62d34bd8…`; "nobody picked" is `f88aedcf…`.
- They are the same bytes as:
  - a cold wasm run (no snapshot);
  - every Node restore;
  - every Chrome restore;
  - the native JDK 27 running the same renderer with Robolectric's
    prebuilt Linux runtime (`nativeruntime-dist-compat` 1.0.20, 20.6 s for
    the whole run).
- `out/robo-native/frames/` holds them. `chrome-run1-last.png` is a
  screenshot of the page's canvas.

Against the go criteria:

- **Identical restores, frames included: met.** Across restores and across
  Node, Chrome and a native JVM.
- **Switching by seed under 1 s: met** (0.83 s in Chrome with the frame;
  0.30 s in Node without it).
- **First live frame under 3 s: not met in Chrome.**
  - A new seeded state takes 4.5 s: 2.2 s to resume, then 2.2 s for the
    mount and its frame.
  - The frame itself costs about 0.3 s in Node: the renderer encodes a PNG,
    hashes it and base64s it, all in interpreted Java. A raw-pixel path
    (`frame: "raw"`, pixels copied from the bitmap's memory) would skip
    that.
  - The snapshot's own state needs no new composition. Its frame could be
    kept with the snapshot, or redrawn by a mount after resume (~0.6–0.8 s),
    so ~3 s.
  - The fetch was from localhost, with no cache.

### What had to change

- **Natives whose wasm type differs from their Java declaration.**
  - Zero calls natives through libffi. Phase 3 replaced libffi's JS call
    with typed wasm calls, so that threads can park inside a native.
  - A typed call traps when the target has another type. A native ABI
    ignores that, and so does libffi's JS call.
  - The first one was `Hyphenator.nInit`, registered as a bare `init()`
    (ART's @CriticalNative shape: no `JNIEnv`, no `jclass`).
  - `snap/gen_ffi.py` now tests the target's type before calling it, with
    `ref.test` (`__builtin_wasm_test_function_pointer_signature`, the `gc`
    feature on those functions only). When the type differs, it retries
    without the first two arguments. Anything else still goes to libffi.
- **Free functions typed `void(jlong)`.**
  - `NativeAllocationRegistry_applyFreeFunction` calls every free function
    as `void(void*)`. `android::releaseFamily` takes a `jlong`, so the
    first GC that freed a font family trapped.
  - The spike copy of `HostRuntime.cpp` tests the type and calls that
    shape. It reports any other shape and leaks the object; none was
    reported.
- **hwui's render thread is a real thread again.**
  - The CheerpJ build has no threads, so its patches run the render thread
    inline on the caller. With real mutexes, that design deadlocks:
    `DrawFrameTask::postAndWait()` holds `mLock` while posting, and the
    inline task takes `mLock` again.
  - Under threads, `ThreadBase.h` and the host `RenderThread.cpp` are
    unpatched (`MOTU_SPIKE_THREADS`). The host render loop waits on a
    condition variable, so a snapshot parks it like any other thread (15
    threads instead of 14).
  - `CommonPool` stays inline: it takes no lock.
- **Chrome ran out of compiler memory** ("V8 process OOM (Zone)", tab
  crashed after the first frame).
  - The typed-call trampoline was one 645 KB function: a 4,105-case switch
    with every call site instrumented by Asyncify. Chrome's optimizing tier
    gave up on it.
  - With Liftoff only (`--js-flags=--liftoff-only`) it ran, which confirmed
    the cause. Users don't set that flag, so the fix belongs in the code:
    one function per (argument count, return type), 45 in all.
- **Debugging aids kept.**
  - `snapFfiLast` names the last native a thread called when it traps
    (`snap/jvm-node.js` reads java.wasm's name section).
  - `JVM_EXIT_AFTER` exits on a timer, so `node --cpu-prof` writes every
    thread's profile. That is how the deadlock was found.

### How to run it

```
SNAP=1 AOSP_LIBS=$PWD/build/aosp-native ./build.sh make static-jdk-image   # or build/phase4-chain.sh: link, package, snapshot, pack
JMODS_EXTRA=$PWD/build/desktop-jmod ./package.sh snap-native java.desktop
NATIVE=1 bash robo/run-node.sh snapshot out/snap-native out/robo-native/warm.nrp out/robo-native/warm.snap
NATIVE=1 bash robo/run-node.sh restore out/snap-native out/robo-native/after.nrp out/robo-native/warm.snap
ROBO=robo-native SITE=snap-native node robo/drive-chrome.js 5             # snap/web/serve.js on 8870
```

`aosp/build.py` regenerates `build/aosp-native/build.ninja` from motu's AOSP
checkout (`packages/android-browser/build/aosp`).

### Open points

- **The WebGL path** (plan step 4.3, "later") was not tried. motu's CheerpJ
  build already has a Ganesh-on-WebGL2 pipeline (`aosp-wasm/gl/`). In a
  JVM thread it would need an OffscreenCanvas in that worker, and its state
  could not be in a snapshot.
- **Size.** 77.9 MB to download for a snapshot (Phase 3: 62.6 MB); the
  graphics stack's own memory (fonts, ICU data, Skia caches) is in it.
- **Asyncify on the AOSP code.** All 22 MB is instrumented. Only paths
  that reach a wait need it: the render loop's condition wait and natives
  that call back into Java. An `ASYNCIFY_REMOVE` list for Skia, ICU and
  HarfBuzz would shrink it and speed it up.

## Phase 5: decision (18 Dec 2026)

**Decision: go.** OpenJDK in WebAssembly, restored from snapshots, becomes
the direction for motu's in-browser Android renderer, in place of CheerpJ.
The next step is a JIT. The user decided that; the measurements below agree.

Neither no-go condition happened:

- thread state is captured, with every thread parked and resumed;
- the interpreter switches states in under 1 s once restored.

Two targets are met on the interpreter, and one misses by about 1.5 s:

| Measure | Spike target | Measured (Chrome 158 unless noted) | |
| :-- | :-- | :-- | :-- |
| Restore to first live frame | under 3 s | 4.46 s for a state not in the snapshot; the snapshot's own state ~3 s (resume 2.21 s + one mount) | missed |
| Switch to another state by seed | under 1 s | 0.83 s with its frame | met |
| Same snapshot, two restores | identical | identical PNG bytes and canvas pixels, 5 of 5, and identical to Node and to a native JDK | met |
| Peak tab memory | under 1.5 GB | 940 MB | met (also the long-term 1 GB) |
| First-visit download | measured | 112 MB: snapshot 77.9 MB + read pages 1.9 MB + `java.wasm` 7.6 MB + JDK bundle 24.4 MB (gzip) | |
| Snapshot size, compressed | measured | 81.8 MB gzip -1 (Phase 3, no graphics: 65.7 MB gzip, 54.9 MB zstd) | |
| Frame rate while animating | measured | 12.4–14.4 fps (draw and recompose); native JDK 36–62 fps | far from 30 fps |
| Cold start without a snapshot | measured | Node: 151–192 s to `ready` | |

### Frame rate, and where the time goes

The renderer's own `frames` benchmark (motu's `FrameBench`, 20 frames, each
captured) was run after a restore. The numbers are the median per frame,
after the first two.

| | draw only | recompose |
| :-- | :-- | :-- |
| wasm JVM, Node `--liftoff-only` (3 runs) | 98–165 ms (6–10 fps) | 101–223 ms (4.5–10 fps) |
| native JDK 27 (C2 JIT available) | 16–21 ms | 20–28 ms |
| native JDK 27, `-Xint` (template interpreter) | 20 ms | 22 ms |
| CheerpJ in Chrome (motu's commits c9db9fc, 3b9b7df; not re-measured) | ~9 ms of Java, 30–42 fps live | ~19 ms of Java |

A CPU profile of the Java main thread during that benchmark (restored into
the same build with function names; Node):

| Share of busy time | What |
| :-- | :-- |
| 58% | `ZeroInterpreter::main_loop` |
| 9% | building interpreter frames |
| 6% | method entries |
| 3% | safepoint polls |
| 2.5% | resolved-call checks |
| 2.5% | GC barrier dispatch |
| 4% | Skia, PNG, minikin and the rest of the AOSP native code |
| 0.2% | GC |

The render thread is almost idle.

So about 85% of a frame is interpretation, and only about 4% is native
graphics:

- The capture's 60–130 ms is mostly interpreted Java as well (Compose's
  capture path and Robolectric's shadows), not Skia.
- A native interpreter does the same frames in 20 ms. Most of the 5–10× gap
  is Zero itself, then wasm, then Asyncify (Phase 1 measured Asyncify at
  +43%).
- If the interpreted share runs 10× faster, Amdahl puts a frame at about
  20 ms and a state switch at about 0.2 s. That meets the long-term
  targets of 30 fps and 300 ms.
- A baseline compiler, with no optimizing tier, should be enough to get
  there. CheerpJ is a JIT for this same renderer, and it shows the browser
  can do it: 30–42 fps.

### Against option A (unkernel with an arm64 JVM)

The option A numbers come from the 17 Dec unkernel spike on the same
renderer (android-hello, stdio transport):

- run in Node 24.18 with JSPI;
- LEGACY graphics, OpenJDK 21 in Debian 13 arm64;
- 1 run each.

After that spike, the user judged in-browser CPU emulation too slow and kept
the server renderer for apps with native libraries. It was not run again
here.

| | wasm JVM (this spike) | Option A: unkernel | CheerpJ (motu today) | Native JDK |
| :-- | :-- | :-- | :-- | :-- |
| Cold start to `ready` | 151–192 s (Node) | 130 s (Node) | ~40 s boot, every visit | 4.3–7 s |
| Snapshot | 857 MB → 267 MB stored, 82 MB gzip | 596 MiB raw, 75–92 MiB zstd | none | — |
| Restore to first reply | 0.89 s resume, 1.9 s to a new state (Node, no frames) | 2.3 s (Node) | — | — |
| Changing state (seed or tap) | 0.30 s Node without a frame; 0.83 s Chrome with one | 4 s for a tap | 105–165 ms warm requests | 0.12 s tap; 0.2 s mount |
| Frames | 4.5–10 fps (Node) | not measured | 30–42 fps | 36–62 fps |
| The app's own native `.so` | only if compiled to wasm | yes, the real arm64 binaries | no | yes (motu's loader) |
| Way to get faster | a JIT emitting wasm, compiled to machine code by V8 | a faster emulator only: the guest's JIT output is still emulated | it is already a JIT | — |
| Licence | GPLv2 + Classpath Exception (publish the HotSpot changes) | Linux and Debian in the image | commercial | — |

Why the wasm JVM:

- **Faster where it counts.** Once warm, it changes state 5–13× faster than
  option A, and its snapshot is half the size raw (about the same
  compressed).
- **The only path to the long-term targets.** Compiled Java becomes wasm,
  which V8 turns into machine code. Option A's guest JIT output is always
  emulated, so its ceiling stays where it is.
- **Where option A still wins:** it runs an app's real arm64 native
  libraries. Those apps stay on the server renderer, as decided on 17 Dec.

Why it replaces CheerpJ although CheerpJ is faster today:

- it restores a state in seconds, where CheerpJ boots in ~40 s on every
  visit;
- its licence lets motu stay MIT;
- its native code links as real JNI, instead of through a JavaScript bridge.

The JIT is what makes up CheerpJ's speed lead.

### What the JIT needs

Here the JIT means a bytecode-to-wasm compiler. These are the constraints
this architecture puts on it, as found in Phases 1–4.

1. **Where it lives: inside HotSpot,** as a compiler for Zero (the plan's
   open question 4).
   - It needs what only the VM has: method metadata, constant-pool
     resolution, invocation counters, GC barriers, safepoints and monitors.
   - Its source stays GPLv2 with the Classpath Exception and must be
     published, as for browser-jvm's patches.
2. **Frames stay in Zero's layout.** Compiled code keeps Java locals and the
   expression stack in the `ZeroStack`, in linear memory, not in wasm
   locals. Then:
   - the GC finds oops where it already looks;
   - a compiled frame is data in memory, so a snapshot captures it, and
     any compiled method can be resumed in the interpreter;
   - a baseline tier needs no deoptimization machinery: it makes no
     speculative assumptions (no inlining based on class hierarchy).
3. **Code installation across workers.** Every Java thread is a worker, and
   each worker has its own table and instances (Phase 1).
   - A compiled method is a `WebAssembly.Module` that every worker that
     calls it must instantiate, at the same table index.
   - Slot numbers are allocated in shared memory.
   - Each worker installs lazily: a method's entry checks a per-worker
     "installed" bit and calls into JS to instantiate on first use.
   - Compile in batches (V8 pays a fixed cost per module) and keep
     functions small: Phase 4's 645 KB trampoline crashed Chrome's
     optimizing compiler ("V8 process OOM (Zone)").
4. **Snapshots.** Compiled code is not in linear memory, so the emitted
   bytes must be.
   - The code cache holds each module's bytes in the heap's memory, so they
     are part of the snapshot.
   - A restored worker re-instantiates what it calls.
   - A snapshot taken after warm-up then restores with compiled code ready,
     which is what makes "restore to first frame under 1 s" (the long-term
     target) plausible.
5. **Parking (Asyncify).** A snapshot unwinds every thread's stack, and
   compiled frames will be on those stacks.
   - First version: the compiler emits Asyncify-compatible code, saving and
     restoring at each call that can reach a wait, as Binaryen does. It
     knows its own frames, so this is mechanical.
   - Better: with frames in the `ZeroStack` (point 2), a compiled method
     parks by returning to Zero with its bci recorded. That removes
     Asyncify from compiled code entirely, and later maybe from the
     interpreter too, which would recover the 43% Asyncify costs.
   - JSPI can suspend a stack but not save it, so it does not replace
     Asyncify for snapshots.
6. **Native calls.** Compiled code calls JNI natives directly. It must keep
   the type test from Phase 4 (`ref.test`), because AOSP registers natives
   whose wasm type differs from their Java declaration.
7. **Safepoints and threads.** Poll at loop back-edges and returns (polls
   are 3% of interpretation today). Monitors and volatiles use wasm
   atomics, since the memory is shared.

Suggested order, measured each time with the same two benchmarks (seed
switch, `frames`):

1. A baseline compiler for hot methods, with Zero-layout frames and
   Asyncify-compatible output.
2. Compiled code carried in the snapshot.
3. Parking without Asyncify.
4. Only then, an optimizing tier.

**Size.** This is the largest piece of the plan: a compiler covering every
bytecode, with exceptions, monitors, calls in both directions, GC polls, and
installation in every worker. It is several weeks for a first baseline tier
that runs the renderer, then more for snapshots and parking. Not estimated
more precisely here.

### Not JIT, and worth doing anyway

Measured or located in this spike. Together these bring restore to first
frame toward the 3 s target on the interpreter:

- **Raw frames instead of PNG.** About 0.3 s per state in Node goes to the
  PNG encode, hash and base64 in interpreted Java.
- **Pre-warming every declared state before the snapshot.** A state seen
  before the snapshot costs a "switch" (0.6–0.8 s) instead of a "new
  state" (1.2–2.2 s).
- **A smaller snapshot.** Try a GC just before it, a smaller heap, and an
  `ASYNCIFY_REMOVE` list for Skia, ICU and HarfBuzz (most of the 22 MB
  `java.wasm`).
- **Cache `java.wasm`, the JDK bundle and a shared snapshot base** between
  visits (the plan's open question 3).

### Open points

- **Fixed: the `frames` benchmark failed in Chrome** (3 of 3) and not in
  Node. It was neither a renderer race nor a JVM bug: the page's files.
  - In Chrome, class-path files are backed only by the pages a recorded
    Node restore read (`after.files`, recorded with the `after` script).
    The benchmark needs classes that script never loaded.
  - A read outside the pack failed with EIO. Some caller swallowed the I/O
    error and treated the class as absent. With no exception at all, the
    renderer misbehaved ("a Compose animation still running").
  - **Pages are now fetched on demand** (`snap/web/snap-web.js`). A page
    missing from the pack is fetched synchronously, 64 KB at a time, from
    the server's `/host/` route. That route serves byte ranges, and only
    below the mounted directories (`snap/web/serve.js`). File reads are
    proxied to the page's main thread, where a synchronous request is still
    allowed.
  - **Files and directories missing from the pack** (a `.class` in a class
    directory that was never opened before the snapshot): a directory
    below a mount is filled in from the host's listing (`/host-stat/`) the
    first time it is listed or a lookup in it fails.
  - A bug found on the way: after filling in a directory, the hook retried
    with MEMFS's own `lookup`, which always throws, because MEMFS finds
    nodes through the name table. Each `stat` then got one directory
    further than the last, and a class loader that probes once gave up. It
    retries through `FS.lookupNode` now.
  - Result, with the incomplete `after` pack: 3 of 3 pass. 368 pages are
    fetched on demand in 27 requests (88–342 ms in all), and 231 files and
    directories are created from listings.
  - The pack is still the prefetch, so the usual path is unchanged. Rerun
    on the same build, the Phase 4 restores still give identical frames,
    5 of 5. The new state's frame was on the canvas at 3.40 s (first run:
    4.46 s) and the switch back took 0.64 s (first run: 0.83 s). Nothing
    in this fix touches that path (the `after` script reads only packed
    pages), so the difference is run-to-run variance.
  - Chrome frame rate after restore: draw only 72–81 ms per frame (12.4–14
    fps); recompose 69–81 ms (12.4–14.4 fps), 3 runs. That is faster than
    Node with `--liftoff-only` (98–223 ms), because Chrome tiers up to
    TurboFan. Node with TurboFan gives 67–74 ms.
- **All numbers come from localhost**, without a disk cache.
- **The WebGL path** was not tried.

### Existing compilers, before writing one

Searched 18 Dec 2026. None fits as it is. The closest pieces are below.

| Candidate | What it is | Fits? |
| :-- | :-- | :-- |
| CheerpJ 5 | Java bytecode JIT to JavaScript/wasm, with its own runtime | Not open source (free for open-source and personal use, paid for businesses); its own VM, not HotSpot. It is what this replaces. |
| TeaVM, Bytecoder, JWebAssembly, J2CL/J2Wasm | Ahead-of-time, closed-world compilers from bytecode (or source) to JS/wasm, each with its own object model and runtime | No. Robolectric needs what they exclude: custom class loaders, classes defined at run time, instrumentation, and heavy reflection. Their objects are not HotSpot's, so their code cannot run against our heap. |
| GraalVM Web Image | Native Image with a wasm backend; experimental; Oracle GraalVM 25.1+ | No, for the same closed-world reason. Native Image's run-time class loading is early and keeps its restrictions. |
| Shark (OpenJDK, removed in JDK 9) | Zero's own JIT: bytecode to LLVM IR, then LLVM's JIT to machine code | The best fit in design: same VM, Zero's frames, GPLv2 + Classpath Exception. But it is unmaintained since JDK 8, and it needs LLVM at run time, which in a page means compiling LLVM to wasm (tens of MB). LLVM has a wasm backend. Worth reading before writing ours, and possibly reviving for the ahead-of-time path below. |
| OpenJDK Mobile (iOS) + Project Leyden | Zero on iOS, where no JIT is allowed; the plan is Zero plus AOT-compiled methods from Leyden | The same problem as ours, and upstream. Leyden's AOT code is machine code for a CPU (x86-64, AArch64), not wasm. Its iOS integration is announced, not shipped, as far as found. Worth following: an "AOT code for Zero" hook in HotSpot would be where wasm code plugs in. |

What this changes in the plan:

- **No JIT to adopt.** Every open wasm compiler for Java is closed-world
  with its own runtime. Robolectric's dynamic loading rules them out.
- **AOT before JIT, in the same compiler.** This architecture has an
  option a browser JIT doesn't need: compile hot methods ahead of time, on
  the server, when the snapshot is built.
  - The hot set is known: profile the warm-up and the declared states.
  - The code can be linked into `java.wasm`. Then Binaryen's Asyncify
    instruments it, and every worker has it at the same table index, which
    removes the two hardest problems of the "JIT needs" list (installation
    in every worker, and parking).
  - Code the snapshot never saw falls back to Zero.
  - The compiler is the same one. AOT is simply where to run it first;
    running it inside the page as a JIT comes second.
- **Reuse, where it exists:**
  - Shark's design (how Zero hands a method to compiled code, frames,
    deoptimization);
  - LLVM as the back end when compiling ahead of time on the server, which
    gets a wasm backend and optimizations for free;
  - Leyden's AOT-code plumbing in HotSpot, if it reaches Zero upstream.

Sources: [CheerpJ](https://labs.leaningtech.com/blog/cheerpj-4.0),
[TeaVM / Bytecoder / JWebAssembly overview](https://www.baeldung.com/java-wasm-web-assembly),
[GraalVM Web Image](https://www.graalvm.org/dev/reference-manual/web-image/),
[GraalVM 25.1 release notes](https://www.graalvm.org/release-notes/25.1/),
[Shark (Zero project)](https://openjdk.org/projects/zero),
[Java on iOS (InfoQ)](https://www.infoq.com/news/2025/11/java-on-ios),
[mobile-dev: hotspot Zero for iOS](https://mail.openjdk.org/pipermail/mobile-dev/2024-December/000921.html).

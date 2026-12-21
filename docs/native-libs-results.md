# Results: an Android app's arm64 `.so` inside WjASM — from source (A), in an emulated machine (B), or translated (C)

The brief is `docs/native-libs-spike.md`.

> **Since 2026-12-21, option C is a repository of its own: [sowasm](https://github.com/Scorbutics/sowasm)**, a submodule
> at `nativelib/sowasm`. What this file calls `nativelib/c/X` is sowasm's `X`; its build files, `build/nativelib/c/X`, are
> sowasm's `build/X`; `nativelib/unkernel/` is its `spikes/unkernel/`; `nativelib/c/test/jni.sh` is
> `nativelib/jvm/test-jni.sh` here. WjASM keeps `nativelib/jvm/`: its JVM, linked with sowasm's runtime. **Answer: A whenever there is source. C, the shipped arm64
`.so` translated ahead of time into wasm, for libraries without source: it works, inside `java.wasm`,
with the same results as the arm64 code. B is not worth keeping.**

- **C is correct.** Both libraries give the arm64 checksums: graphics-path, and PSDK's epsakdf (SHA-256,
  NEON). It loads in `java.wasm` through its own `JNI_OnLoad` and `RegisterNatives`, gives exactly A's
  Java checksums, and survives a snapshot and restore.
- **C is 1.5–4.7× slower than A for the library's own code, and 1.7× slower per call in Java.** It is
  2–4× faster than B, without B's kernel, crossings or second memory.
- **C costs 165 KB on `java.wasm` (45 KB gzipped) for graphics-path,** most of it the runtime shared
  by every translated library. Translating takes 0.4 s per library.

**Correction, 2026-12-19:** this spike compared only A and B, and so wrongly concluded that a library
without source must go to motu's server renderer. Proprietary libraries have to load in WjASM too. The
brief now has an Option C: translate the arm64 `.so` to wasm without a kernel, inside `java.wasm`'s
memory, with ABI thunks. C was then built and measured, the same day: see **Option C** below. B's
numbers do not count against C, because B's costs come from running a second machine:
- a kernel and its scheduler;
- a separate memory, so no shared pointers;
- kwemu's interpreter for floating point.

None of these is inherent to translating arm64 code.

- **Machine:** Intel i7-9750H, 14 GB RAM, Linux 7.0, Node 24.18.0 (`--experimental-wasm-jspi` for
  unkernel, which asks for Node 24.20 or later), emsdk 7.0.1, NDK 28.2.13676358.
- **Date and base:** 2026-12-19, commit 0adb53a, with the working tree's uncommitted changes.
- **Method:** pinned to cores 6–11, medians of 5 runs unless a row says otherwise.
- **Load:** the load average ran from 2.9 to 17.7 during the runs, because another session was taking
  WjASM snapshots and running motu. Read the timings to about ±20%; the ratios are far larger than that.
- **Browser:** none. All timings are under Node; Chrome was not run.
- **C's runs** came later the same day. A and the native `.so` were measured again in the same runs,
  interleaved, so compare C with those numbers (in the C section), not with the older ones above them.
  The other session rebuilt `build/wasm` meanwhile, so `java.wasm` for control, A and C was relinked
  from the same objects (11:15 build) before the Java comparison.

## What was measured

Two libraries got through:

- **androidx graphics-path 1.1.0** (`libandroidx.graphics.path.so`), with two workloads:
  - `conic`: `ConicConverter.internalConicToQuadratics`, float math with a 7-argument JNI signature;
  - `iter`: `PathIteratorPreApi34Impl` over a synthetic 256-verb path. That is many small JNI calls,
    three of them per segment.
- **PSDK's `libepsakdf.so`**, with `kdf`: `deriveV4Native` (HKDF-SHA-256 twice) over a 1 KB or 1 MB
  input. This is integer and hashing work.

The same workloads run in four kinds of host:

1. **The C harness** (`nativelib/harness/harness.c`). A minimal ELF loader and a fake `JNIEnv` load the
   real shipped `.so`, or link the library from source:
   - `x86_64 .so`: the shipped x86_64 binary, natively on this machine (the reference);
   - `x86_64 src`: the same source, compiled with the NDK;
   - `wasm src`: the same source compiled with emcc: A's code, without the JVM;
   - `arm64 .so in unkernel`: the shipped arm64 binary in unkernel's base system: B's engine.
2. **Java in WjASM** (`probes/nativelib`, `nativelib.GPathProbe`). The probe calls the natives from
   Java, in a `java.wasm` relinked with graphics-path built in (`nativelib/jvm/link.sh gpath`,
   site `out/nl-gpath`). This is A as WjASM would ship it.
3. **Java on a desktop JDK 27** (HotSpot x86_64), with the same source built natively. This gives the
   cost of the JVM's own JNI path.
4. **B inside the JVM** was not built. B's cost per call is computed from the guest's speed plus the
   cost of a crossing, both measured.

Correctness is checked with a float sum and an FNV-1a hash over the output bits. The C harness and the
Java probe use different FNV offsets, so compare hashes only within each group.

## The tables

### graphics-path, nanoseconds per call (median of 5)

| Host | `conic` | `iter` | Output |
| :-- | --: | --: | :-- |
| C, x86_64 `.so` (native reference) | 254 | 12.3 | reference |
| C, x86_64 from source | 238 | 13.0 | bit-identical |
| **C, wasm from source (A's code)** | **336** | **22.2** | bit-identical |
| **C, arm64 `.so` in unkernel, JIT on (B's engine)** | **8,893** | **315** | same counts, floats differ in the last bits (arm64 build uses FMA) |
| C, arm64 `.so` in unkernel, interpreter only (3 runs) | 47,366 | 1,333 | as above |
| Java, desktop JDK 27 (JIT) | 439 | 25.5 | reference for Java |
| Java, desktop JDK 27 `-Xint` (1 run) | 542 | 52.9 | bit-identical |
| **Java in WjASM, A static (`out/nl-gpath`, Liftoff)** | **6,846** | **538** | bit-identical to desktop Java |
| Java in WjASM, A static, TurboFan (`--no-liftoff`, 1 run) | ≈5,000 | 377 | bit-identical |
| Java in WjASM, B (computed) | ≥ 6,850 + 8,890 + crossings ≈ **16,000+** | ≥ 540 + 315 + 3 crossings ≈ **900+** | — |
| **C, arm64 `.so` translated, wasm** (later run: A's wasm gave 449 / 66) | **2,091** | **256** | the arm64 checksums, bit for bit |
| **Java in WjASM, C (`out/nl-c`)** (later run: A gave 7,522 / 555) | **12,689** | **930** | bit-identical to A in Java |

How the cost of one JNI call splits in WjASM (Java in WjASM, median of 5):

- **`peek`, a `(J)I` native that does almost nothing:** 430 ns per call, against 37 ns under HotSpot
  `-Xint`. This is the cost of a call through the Zero interpreter plus `ffi_call`.
- **`conic` (6.8 µs, or 5.9 µs with a 6-float array):** the native's own work is 0.34 µs (the wasm
  harness), so about 5.5 µs is the call itself. The signature `(env, this, ptr, int, ptr, float, float)`
  is 7 mixed arguments. `snap/gen_ffi.py` only keeps signatures of up to 8 int arguments, or up to 4 of
  any type, in wasm. Anything else goes through libffi's JavaScript `ffi_call`, which is slow and also
  cannot be parked by a snapshot.
- **The fix belongs to A, not to the library:** generate the signatures an app's natives actually use.

### epsakdf (PSDK), median of 5

| Host | 1 KB input: µs per call | 1 MB input: MB/s hashed | Output |
| :-- | --: | --: | :-- |
| C, x86_64 `.so` (native reference) | 16.4 | 193 | reference |
| **C, wasm from source (A's code)** | **20.4** | **149** | identical |
| **C, arm64 `.so` in unkernel (B's engine)** | **111** | **38** | identical |
| C, wasm side module (PIC, `MAIN_MODULE=2`, 1 run) | — | 160 | identical |
| **C, arm64 `.so` translated, wasm** (later run: A's wasm gave 23.4 / 128) | **40.0** | **88** | identical |

Integer and SHA-256 code does better under kwemu's JIT than float code: 4× slower than wasm instead of
26×. kwemu runs floating point and AdvSIMD floats through its interpreter, even inside compiled blocks
(its README says so).

### Fixed costs

| | A static (built into `java.wasm`) | B (unkernel 0.3.0) |
| :-- | :-- | :-- |
| *For C* | *see "Option C, fixed costs" below* | |
| **Download** | +8,273 bytes on `java.wasm` (40,490,480 → 40,498,753) for graphics-path. Both libraries as one side module: 8,067 bytes (4.2 KB gzipped). | `unkernel.wasm` 13.3 MB (5.0 MB gzipped), plus about 0.5 MB of JS gzipped, plus a bionic user space in the guest (the static test harness alone is 2.1 MB, 0.9 MB gzipped), plus the arm64 `.so` |
| **Startup** | `System.loadLibrary`: 28 ms on first call (class lookup plus `RegisterNatives` through the interpreter) | kernel boot 296 ms, copying the harness and library into the guest 48 ms, loading the library 0.6 ms |
| **Memory** | the library's own | a second wasm memory: 256 MiB worked; 64 MiB failed only because the test allocator maps 64 MiB at a time |
| **Snapshot** | nothing to add. A library loaded and a native path built before `Snap.take()` work after restore, with the same checksums (`SnapGPath`: a 17.7 MB snapshot; restore resumed 19 threads in 812 ms). | a separate snapshot of the guest: 20.4 MB encoded for a 256 MiB guest, taken in 35 ms, restored in 78 ms. A guest process on pipes (`exec`, `spawn` with `pty: false`) ends at a restore; only pty sessions survive, so a bridge process must be built around that. |
| **Rebuild** | relinking `java.wasm`: 307–385 s | none |
| **One crossing, Java ↔ library** | none: a direct wasm call (the JNI costs above) | shared-memory ping-pong 0.18 µs median, 0.48 µs p90. That needs a guest CPU spinning on its own core: kernel in a worker, 2 CPUs, and in a browser a cross-origin isolated page. `exec()` round trip: 1.8 ms. |

## Option C: the arm64 `.so` translated to wasm

### How it works

The shipped `.so` goes through a pipeline at build time; nothing runs at install or load time except a
small loader. Everything is in `nativelib/c/`.

1. **Rebase** (`rebase.py`): the `.so` is moved to a distinctive link address (graphics-path at
   `0x7e5700000000`, epsakdf at `0x7e5710000000`) and marked `ET_EXEC`, its entry set to `JNI_OnLoad`.
2. **Find the functions** (`funcs.py`): exported and local function symbols, code addresses in
   `RELATIVE` relocations (function pointers in data, such as the `RegisterNatives` table), `bl`
   targets, and `.eh_frame` entries. A stripped library still has the last three.
3. **Lift** with **elfconv** (Apache-2.0; remill, from Trail of Bits, underneath): each arm64 function
   becomes an LLVM function over a `State` struct (registers, flags, vectors). elfconv targets whole
   static Linux programs; a patch of about 180 lines over 12 files makes it lift a library, and fixes
   the remill bugs listed below (`elfconv.patch`).
4. **Rebias** (`tools/rebias.cpp`, an LLVM pass): every 64-bit constant inside the link range becomes
   `(c − link) + gpath_base`, so the image can load wherever `malloc` puts it. It renames the lifter's
   tables with a per-library prefix, embeds the rebased ELF, makes everything else internal, and folds
   remill's annotation calls into plain IR. graphics-path: 278 constants, 0 it could not handle.
5. **Compile** with emcc, like any C object. graphics-path's 9.9 KB of arm64 become a 76 KB wasm
   object; epsakdf's 8.5 KB become 73 KB.

At run time, `rt/ecv_rt.cpp` (74 KB of wasm, shared by every translated library):

- **Memory is shared:** a guest address is a host address. The library's image, its heap (`malloc` is
  the JVM's own) and its stack live in `java.wasm`'s memory, so native pointers pass both ways
  unchanged; only struct layouts differ (pointers are 8 bytes in the library, 4 in wasm32).
- **Imports** resolve to thunks: `call_host` unpacks the arm64 calling convention (X0–X7, V0–V7) into
  a C call. graphics-path imports 8 functions, epsakdf 7: `malloc`, `memcpy`, `__stack_chk_fail` and
  similar.
- **JNI:** the library sees a guest `JNIEnv` whose table holds thunks, each forwarding to the JVM's
  real function. `RegisterNatives` rewrites each `{name, signature, fnPtr}` to a host bridge generated
  for that signature (`rt/gen_bridges.py`), which the JVM calls like any native.
- **Calls into the library** (`ecv_call`) set up registers, run the lifted function, and save and
  restore `State`, so library → JNI → Java → library nesting works. Each thread has its own `State` and
  a 1 MB guest stack.

### Correctness

- **The harness:** every checksum equals the arm64 binary's, in the native build of the translation
  and in wasm: conic `888bf38e696cdcd8`, iter `6987d0bc52cfe0b6`, kdf `4af6586fc307302b` (1 KB) and
  `9cbc5491218a9dbe` (1 MB). All 5 runs of each.
- **Java in WjASM:** conic `ba0c3a7608e707ae` and iter `2a3c60ad90f0cd74`, exactly A's (and desktop
  Java's) results. The same values after a snapshot and restore.
- **How the bugs were found: a conformance test of every instruction** (`conform/`). Each distinct
  data-processing instruction word in the two libraries (743) becomes a small function, run on 4 kinds
  of input both as real arm64 code (unkernel, the oracle) and translated; every register and flag is
  compared. remill had these bugs, now fixed in the patch:
  - **fused multiply-add was not fused:** `fmadd`, `fmsub`, `fnmsub` and vector `fmla` rounded twice.
    Every float result after one of them could differ from arm64;
  - **shift-by-immediate decoding** (`shl`, `ushll`, `sshll`): the element size came from the wrong bit
    of `immh`, so `shl v.4s, #24` shifted 16-bit lanes. This broke SHA-256 in epsakdf;
  - **unaligned memory accesses** were typed as aligned, so `movaps`-style code faulted on x86 and
    could misbehave elsewhere; now every guest access is unaligned-safe;
  - **missing instructions:** `faddp` (scalar), `fcmeq #0.0`, 16-byte `ld4`, `fmov` (vector,
    immediate) and scalar `fmul` by element. remill's decoder stubbed most of them out silently;
  - **`fmul` by element** (vector) read `Vm[index]` with `Vd`'s width, so `fmul v.2s, …, v.s[2]` or
    `[3]` read the wrong lane. None of the test words uses index 2 or 3; fixed from the manual.
  - After the fixes, 1 of 743 tests still differs: `fsqrt` of a negative number gives the default NaN
    with the sign bit set (`0xffc00000`, x86 and wasm) instead of clear (`0x7fc00000`, arm64). Only a
    program that inspects a NaN's bits can tell. Canonicalising NaNs after every float operation would
    fix it, at a cost; not done.
- **A trap for the test harnesses themselves:** the arm64 NDK compiles `lo + (hi − lo) * x` into an
  `fmadd` by default (`-ffp-contract=on`), x86 clang does not. So the harnesses generated different
  input paths. Every harness used for comparing C is built with `-ffp-contract=off`; for the same
  reason `java.wasm`'s C shim is built with A's flags, so that A and C get the same input path.

### Speed (median of 5, interleaved, pinned to cores 6–11)

The C harness, nanoseconds per call (kdf: µs per call and MB/s):

| Host | `conic` | `iter` | `kdf` 1 KB | `kdf` 1 MB |
| :-- | --: | --: | --: | --: |
| x86_64 `.so` (native reference) | 315 | 27.9 | 19.0 µs | 169 MB/s |
| **A: wasm from source** | **449** | **66.1** | **23.4 µs** | **128 MB/s** |
| C: translated, native x86_64 | 1,629 | 112 | 30.8 µs | 108 MB/s |
| **C: translated, wasm** | **2,091** | **256** | **40.0 µs** | **88 MB/s** |
| B: arm64 in unkernel (earlier runs) | 8,893 | 315 | 111 µs | 38 MB/s |
| **C / A** | **4.7×** | **3.9×** | **1.7×** | **1.5×** |
| **B / C** | **4.3×** | **1.2×** | **2.8×** | **2.3×** |

Java in WjASM (Liftoff), relinked from the same JVM objects, 5 runs × 3:

| | `conic` | `conic`, 6-float array | `iter` | `peek` (a `(J)I` that does almost nothing) | `System.loadLibrary` |
| :-- | --: | --: | --: | --: | --: |
| A (`out/nl-gpath`) | 7,522 | 6,634 | 555 | 440 | 28 ms |
| **C (`out/nl-c`)** | **12,689** | **11,976** | **930** | **690** | **39 ms** |

- **The call itself costs 250 ns more in C** (`peek`): the generated bridge, saving and restoring
  `State`, and setting up the guest call.
- **Float code is where C loses most** (conic 4.7×). The translated code keeps arm64's registers in
  the `State` struct in memory, and LLVM cannot keep them in locals across the many small blocks and
  calls, so each instruction loads and stores. Integer and hashing code (kdf) loses only 1.5–1.7×.
- **Not tried yet:** promoting `State` fields to locals inside each lifted function, whole-library
  inlining, and `-O3` with LTO between the library and the runtime. These are the usual levers for
  remill-style code.

### Fixed costs

| | C |
| :-- | :-- |
| **Download** | +165,114 bytes on `java.wasm` (34,983,885 → 35,148,999; +45.5 KB gzipped) for graphics-path. A adds 8,273 bytes on the same build. The runtime is about 74 KB of that, paid once; each library is about 7–8× its arm64 size in wasm. |
| **Build** | translating: 0.4 s and 65 MB per library, byte-identical output each time; emcc: 0.6 s. Then the relink (6 min), as for A. Toolchain: elfconv's LLVM 16 environment, 1.7 GB, fetched once (`fetch-toolchain.sh`). |
| **Startup** | `System.loadLibrary`: 39 ms on first call, against A's 28 ms (the loader copies the image and applies relocations, then the translated `JNI_OnLoad` runs). |
| **Memory** | the library's image and data, plus a 1 MB guest stack per thread that calls it. |
| **Snapshot** | works: `SnapGPath` on `out/nl-c` stored 17.9 MB (A: 17.7 MB), restored 19 threads, same checksums before and after. |
| **Licences** | elfconv and remill: Apache-2.0. Nothing GPL. |

### Limits, and what a real app will need

- **The functions must all be found before translation.** An indirect jump to an address the pipeline
  did not find stops with an error naming it. Hand-written assembly with computed jumps, or code that
  `dlsym`s itself, could need more discovery rules. Two small libraries: no misses.
- **JIT-style code cannot work:** a library that writes code and runs it. Rare in Android apps
  outside game engines and JS engines.
- **Imports:** 430 names of libc, libm, libdl and liblog (phase 2, below) and 45 JNI functions.
  `dlopen` from translated code returns an error.
- **Struct layouts across the boundary:** anything the JVM or another library shares by pointer must
  use arm64's layout. That is automatic for JNI (handles are opaque, arrays are copied by JNI calls),
  but not for direct struct sharing such as graphics-path's `SkPath` (`PathRef30`, 64-bit pointers).
  Android's own graphics libraries (Skia, `AndroidBitmap`, `ANativeWindow`) would need a translation
  layer of their own: the same problem a whole Android framework port has, not one specific to C.
- **Atomics:** real wasm atomics since phase 2 (below), tested with four threads. Not covered: the
  128-bit exclusives (`ldxp`, `stxp`), which trap.
- **Default NaN sign:** see above.

### Phase 1: an APK in, translated libraries out (`translate_app.py`)

`nativelib/c/translate_app.py APP.apk OUT` takes an APK and produces what `java.wasm` links, with no
one picking files, symbols or signatures:

- every `lib/arm64-v8a/*.so` is checked against the runtime: its imports, and its `DT_NEEDED`
  libraries. A library that needs more is refused, with the reasons in `OUT/report.json`
  (`--allow-missing` links it anyway, a missing import aborting if called);
- the others are translated at their own link addresses (entry: `JNI_OnLoad`, else an exported
  function) and compiled;
- the app's DEX files (`dex.py`) give every `native` method. They produce:
  - `JNI_OnLoad_<library>` for each library, which a static JDK's `System.loadLibrary` finds. It
    loads the image and runs the library's own `JNI_OnLoad`. Dotted names (`androidx.graphics.path`)
    work, through an asm label;
  - a host function for each `Java_*` the library exports that matches a native method, under that
    name;
  - the `RegisterNatives` bridge pool, one bridge per native method;
- `nativelib/jvm/link.sh app OUT [objects]` relinks `java.wasm` with them.

On PSDK's release APK (49 native methods, 4 arm64 libraries), in 4–11 s (as of phase 1; phase 2 below
changes the last two):

| Library | Result |
| :-- | :-- |
| `libandroidx.graphics.path.so` | translated; natives registered through `RegisterNatives` |
| `libepsakdf.so` | translated; `deriveV4Native` bound by its `Java_*` export, no `JNI_OnLoad` |
| `libc++_shared.so` | refused: 147 imports the runtime lacks (`__errno`, `__sF`, `clock_gettime`, …) |
| `librgss_runtime.so` | refused: needs `libc++_shared.so` (shipped by the app), Android's `libEGL`, `libGLESv3`, `libz`, `libOpenSLES` and `libandroid`, and 711 more imports |

Results, all against the same `.so` run as real arm64 code:

- **epsakdf from Java** (`nativelib.KdfProbe`, against a stand-in `com.psdk.zip.EpsaKdfNative`):
  `4af6586fc307302b` (1 KB) and `9cbc5491218a9dbe` (1 MB), the arm64 checksums. Nothing written
  by hand: the export was found and bound by name.
- **The APK's graphics-path is not the 1.1.0 build tested above** (10,096 bytes against 9,952; a
  different compiler output). It uses two instructions the lifter did not support, `fmov v.4s, #1.0`
  and `fmul s, s, v.s[1]`, and gives different results from 1.1.0: conic sum −52,039.89, against
  24,929.60, on real arm64 as well. Both instructions were added (the conformance test now covers 949
  words over the four library builds, all equal but the `fsqrt` NaN sign). Then:
  - the translated C harness gives exactly the arm64 checksums for this build: conic
    `394351c0608774d4`, iter `81e54b76175b3101`;
  - from Java in `java.wasm` (`GPathProbe -Dgpath.lib=androidx.graphics.path`) it runs, and its
    conic sum equals arm64's (−52,039.892271);
  - the earlier libraries, translated again with the fixed lifter, keep their checksums.
- **The lesson:** a new build of a library can need instructions the last one didn't. The conformance
  test has to run on every library an app ships, at build time (item 5 below).

### Phase 2: bionic's ABI, and libraries that need each other

The first real target is the NDK's own `libc++_shared.so` (r28c, 1.3 MB of code and data mapped, about
3,300 functions), because almost every C++ library in an APK needs it. It is translated like any other
library, and a test library linked against it (`test/cxxtest.cpp`) is translated beside it. The same
source also runs as a static arm64 program under unkernel. **The two print the same 24 lines**, in wasm
and in an x86_64 build of the translation (there without the `long double` line: x86_64's is narrower).
They cover:

- strings, number conversions, `printf` and `scanf` in their variants, `errno`, streams, locales,
  containers, `stat`, clocks and math;
- four threads on 8- to 64-bit atomics, a compare-exchange loop, a mutex, a condition variable,
  `shared_ptr` counts and `thread_local` data.

What it took:

- **The ABI differences, measured** (`abi/layout.py`): the same probe compiled against bionic's arm64
  headers and Emscripten's wasm32 ones. 191 values are equal. Those that differ include every `errno`
  value, the `sysconf` names, several `open` flags, `long`, `size_t` and pointers (8 bytes against 4),
  and most structures holding one.
- **A bionic layer** (`rt/bionic_libc.inc`): functions whose parameters mean the same pass straight
  through; the others are converted. `printf` and `scanf` read arm64's registers, stack or 32-byte
  `va_list` one conversion at a time. pthread objects live in the guest's own storage.
- **Linking between translated libraries:** an import is looked up in the translated libraries loaded
  before, then in the runtime. Also TLS descriptors (`thread_local`) and stack arguments to host
  functions.
- **Faults found in the lifter**, all fixed in `elfconv.patch`:
  - **atomics were not atomic:** `ldxr`/`stxr`, `cas` and the LSE instructions were a plain load, then
    a plain store. Two threads could lose updates. `casb` and `cash` also compared too many bits;
  - **an instruction that decodes but has no semantics was dropped silently** (`ld2` in libc++). It now
    traps, and the build reports it, like one that does not decode;
  - **float to integer** was a C++ cast, undefined out of range; arm64 saturates, and turns NaN into 0;
  - `ushl` by 64 or more, and the zero register as a shifted operand, which stopped the lifter;
  - **PLT stubs padded to 24 bytes** (lld's layout with BTI) were split 8 bytes off, so a call to one was
    not recognised. PSDK's own `libc++_shared.so` then had a few functions that swallowed most of the
    library: over 10 minutes and 6 GB without finishing, against 8 seconds once fixed. A function with
    an indirect jump is now also bounded by the start of the next one;
  - about 280 instructions added: every LSE atomic, the halfword exclusives, `tbl`/`tbx`, `ld2`/`ld4`,
    `uaddlv`/`saddlv`, and the other float-to-integer roundings.

**On PSDK's release APK,** `translate_app.py` now translates three of the four libraries:

| Library | Result |
| :-- | :-- |
| `libandroidx.graphics.path.so` | translated |
| `libepsakdf.so` | translated |
| `libc++_shared.so` (the app's own build of it, not the NDK's) | translated; one instruction left out, `stg` (memory tagging), behind a CPU check that fails here |
| `librgss_runtime.so` (27 MB: the game engine, with Ruby inside) | refused: 256 of its 731 imports are missing, and five Android libraries |

- **The conformance test runs as part of it:** 18,502 distinct instructions, all equal to arm64 except
  one `fsqrt` (the NaN sign, above). Results are kept per instruction and per lifter: 9 minutes the
  first time, 12 seconds when nothing new has to run.
- **Dependencies:** a library's imports are also looked up in the shipped libraries it needs, which are
  translated and loaded before it. If one of those is refused, so is the library. Tested with an APK
  holding only the C++ test library and the app's `libc++_shared.so` (`test/run.sh app`): the generated
  code loads both, and the test's lines are again arm64's.
- **In `java.wasm`,** relinked with the three libraries: graphics-path and epsakdf give arm64's results
  from Java, as in phase 1 (conic sum −52,039.892271; `4af6586fc307302b` and `9cbc5491218a9dbe`).
- **What `librgss_runtime.so` still needed then** (all answered since, OpenSL ES aside): 59 functions of `libandroid` (looper, input, assets, window),
  69 for processes, users and signals, 31 for sockets and names, `dladdr`, and 96 others of libc; then EGL, GLES 3, OpenSL ES and zlib.

### Phase 3: C++ exceptions and `longjmp`

Both work, through one mechanism. The same test as phase 2's, extended (`test/ehtest.cpp`), prints the same
41 lines translated (wasm and x86_64) as on arm64. It covers:

- destructors run in order through up to 13 frames, with the registers' values intact;
- a recursive function where the innermost activation must catch, rethrowing, nested exceptions,
  `exception_ptr`, catching by base class, constructors that throw;
- exceptions thrown inside `libc++_shared.so` and caught in the app's library, and stream exceptions;
- `std::async`, four threads throwing at once, `call_once` with a function that throws;
- a throw through the host's `qsort`, from its comparison function;
- `setjmp`/`longjmp`: nested as an interpreter's protected calls are, over `alloca` frames, and out of a `catch` block.

**How it works.** The library's own unwinder (LLVM's, linked into it) is translated like any other code, and
it runs as it is: the guest stack holds the real frames and return addresses, and `dl_iterate_phdr` gives it
the tables. Only its last step needs help. It loads all the registers and jumps into the middle of a function
whose activation is further up the stack, and so does `longjmp`. For that:

- **`eh.py`** finds the places where this can land, before translation: the landing pads (from the unwind
  tables) and the instruction after each call to `setjmp`. A function with such places is *guarded*: 629 of
  the 2,900 in PSDK's `libc++_shared.so`. It also finds the unwinder's register-loading function, by its shape
  (it has no name in a stripped library).
- **The lifter** has a guarded function start with a branch on the address it is asked to continue at.
- **The runtime** (`ecv_guard`, `ecv_resume`) runs it inside a wasm `try`. Resuming finds the activation by its
  stack pointer, throws to it, which removes the host frames in between, and starts the function again at the
  address.
- The `try` uses wasm's own exceptions with a private tag, written in assembly. No C++ code catches them, so
  they work in a module linked with Emscripten's JavaScript exceptions and Asyncify, as `java.wasm` is.

| ns, in wasm | |
| :-- | --: |
| calling a guarded function, in all | 12 |
| `setjmp` | 79 |
| `setjmp` and `longjmp` | 1,450 |
| throw and catch, 1 frame | 65,000 |
| throw and catch, 10 frames | 298,000 |

(Medians of 3 runs; the machine was not idle.) A throw is slow because the translated unwinder interprets the
unwind tables, as the original does.

**In `java.wasm`,** from Java (`nativelib.CxxTest`): the report is the same 41 lines as arm64's, and 2,000
C++ exceptions thrown from four Java threads all arrive as the Java exceptions the native method makes of
them (`catch`, then `ThrowNew`). PSDK's three libraries, translated again and relinked, keep their results.

**Faults found on the way,** all fixed:

- **An address just past the image was not relocated** (`rebias`): ADRP's operand is the page plus the
  instruction's offset in its own page, which can lie beyond the library's last byte. A library whose last
  page is partly full could read and write wrong addresses.
- **Wrong function extents in the lifter:** 90 of the test library's 352 functions had size 0, and functions of
  the same name shared one size. A function with a jump table could then miss its cases.
- **The unwinder's register-loading function was missed in PSDK's own `libc++_shared.so`,** where nothing but a
  tail call leads to it: every throw returned to the thrower. `funcs.py` now follows those. The NDK's build
  of the same library did not show it, so test with an app's own.
- **Labels taken for functions** (`funcs.py`): pointers into the middle of a function, such as the ones
  interpreter loops use, no longer split it in two.
- `dl_iterate_phdr` reported the difference with the link address, which the unwinder rejects.

**Not covered:**

- An exception or `longjmp` that would cross a native method called by the JVM stops the program with a
  message. (JNI does not allow it either.)
- `pthread_once` whose function throws, and taking a snapshot while a guarded function is running.

### Phase 4: the rest of bionic, for the game engine

`librgss_runtime.so` imported 197 libc functions the runtime lacked. All have an answer now
(`rt/bionic_posix.inc`). The same C++ test, with `test/posixtest.cpp` added, prints the same 87 lines translated
(wasm, x86_64, and through `translate_app.py` as an APK) as on arm64 with bionic itself.

- **zlib needed no work, and neither EGL, GLES nor OpenSL ES block loading.** The engine lists these libraries as
  dependencies but imports no symbol from them: zlib is built into it, and it looks for graphics and audio at
  run time (`dlopen`). `translate_app.py` now judges symbols, not the names of libraries.
- **Signals:** nothing interrupts translated code. A signal a thread sends itself runs its handler at once.
  One sent to another thread ends that thread's `poll`, `select`, `sem_wait` or sleep with `EINTR`, after its
  handler, which is how an interpreter stops a blocked thread. A blocking `read` or `recv` is not ended.
- **Mappings** are blocks of the heap: anonymous ones and copies of files, unmapped in parts if asked, zeroed by
  `MADV_DONTNEED`. `mprotect` accepts and does nothing. Shared mappings of a file follow it (`rt/shared_files.inc`).
- **A thread's stack bounds** (`pthread_getattr_np`) are the guest stack's, which conservative garbage collectors scan,
  and the stack size a library asks for is given.
- **Users and names** are Android's (`u0_a123`), and the process describes itself as Linux on aarch64.
- **What cannot be done fails with an `errno`:** `fork` and `exec` (`ENOSYS`), terminals, changing user.
  `flock` and `fcntl` locks always succeed: there is one process.
- **Differences left in wasm:** `FD_CLOEXEC` reads back as 0; of time zones set with `TZ`, only UTC is followed.
- **Not tested:** `sendmsg`/`recvmsg` with control data, connected sockets, `gethostbyname`, `getifaddrs`.

**A translation fault found on the way:** OpenSSL keeps a 150 KB table of constants among its code, and 19 of
its words read as calls. They made `funcs.py` invent 19 functions inside real ones; one cut an OpenAL function with
exception handlers in two, which `eh.py` refused. `funcs.py` now ignores a call into a function's middle unless
it comes from known code; none of the engine's 154,000 real calls does that.

### How we know a library is translated correctly

No test proves it for every `.so`. The rule is: translated correctly, or refused with the reason, or stopped at
run time with the address; never silently wrong. What stands behind it:

1. **Every instruction has an answer.** The lifter translates most. What it has no translation for, a small
   interpreter in the runtime runs (`rt/ecv_interp.inc`), from the same registers. It is slower per instruction, and
   covers whole families: SIMD and floating-point arithmetic, structure loads and stores, SHA-3 and SHA-512, CRC32.
2. **The whole instruction set is compared with arm64, not only what our libraries use.** `conform/isa.py`
   disassembles all 4 million combinations of an instruction's operation bits for an armv8.2 phone CPU and keeps up
   to 3 encodings of each of the 7,868 forms. `conform/` then runs each as real arm64 code and translated,
   on 6 inputs, two of them made of NaNs, infinities, denormals and integer limits, and compares every register, the
   flags and the memory written. Real arm64 code runs in two separate emulators, unkernel and QEMU 10.2.1
   (`fetch-qemu.sh`), and the translation must match both. They agree on every result they share.
   Result: 15,711 encodings tested, none wrong. 26 differ only in which NaN they
   return. 91 are in neither emulator. 792 have no translation: half precision, `casp` and two kernel instructions, which plain armv8.0 code
   cannot contain or run.
3. **The lifter survives any input.** Data between functions is sometimes read as code. `test/fuzzdecode.py` makes
   random instruction words; 36,000 lift without stopping it.
4. **The build refuses** (`translate_app.py`): an armv8.0 instruction nobody translates, a missing import, a function
   whose exceptions cannot be followed, an instruction of this library whose result differs from arm64.
   Untranslated words that are data, or that belong to newer CPUs, do not count: the runtime reports a plain
   armv8.0 CPU, and reaching one stops the program.

**Faults this found in elfconv**, all fixed in `elfconv.patch`. Each gave a wrong result with no message:

- `stp` of two `q` registers with writeback stored half of each register;
- every cache instruction (`dc`, `ic`) ran as `dc zva`, which zeroes memory;
- `fmla` and `fmul` by element read `v0`-`v15` where the code said `v16`-`v31`;
- vector `ucvtf` stored integers, and scalar `scvtf` and `ucvtf` wrote every lane;
- `mov s0, v1.s[1]` wrote a general register instead of `s0`;
- `cnt` of 16 bytes left the upper half 0; `sshl` ignored large counts, and `sshr` by the whole element;
- `fmov h0, #imm` (half precision) wrote a single-precision number. unkernel lacks it; QEMU showed it;
- `dup` from a lane in the upper half; `fmax` lost a NaN; `frinta` and `fcvtas` rounded wrongly.

**One instruction was missed by the sweep, which leaves system instructions out:** `clrex`. Examining the instructions of a much
larger library (26.5 million, a web browser's engine) showed it. It is translated now, and `test/cxxtest.cpp` checks that an
exclusive store after it fails, as on arm64.

**Two more, in our own layer,** found by running a game engine (below), not by comparing instructions:

- a jump into the middle of a function that cannot be entered there began at its first instruction. It now stops;
- an assembly function without a symbol type was not in the function list.

The earlier test missed them because it took only instructions of the libraries at hand, skipped writeback and
register-offset addressing, and had no edge values.

**Compare with the same arm64 file, not with another build.** PSDK ships an older graphics-path than the 1.1.0 measured
above. On the harness's paths its arm64 build sums to -52039.892271 where its x86_64 build gives 24929.600460. That is
the library, not the translation: the same file run as real arm64 code gives the same sum and checksum.

**What is not covered:**

- The instruction tests compare single instructions. Control flow, and code around it, is covered by the C++ test, the
  harnesses, a game engine's test (below) and SQLCipher on both sides (next section). More libraries should follow.
- Both oracles are emulators. A fault they share would not show; a phone would settle it.
- 91 encodings could not be compared because both lack them (`ldar` and `stlr` with unusual bits, `at`, `tlbi`).
- Code made or decrypted at run time (JITs, packers) cannot be translated ahead of time.
- Memory ordering between threads is not tested.

**The engine (`librgss_runtime.so`, 8.5 MB of code) translates completely:** 35,786 functions, 5 min 23 s and 7.4 GB of memory.
Of its 20,361 instruction encodings tested, none is wrong in either emulator: 120 differ only in which NaN, and 21 have no
translation. SQLCipher and PSDK's other three libraries: 17,150 encodings, none wrong, 8 and 22. 3,863
places use the interpreter. The app step accepts it: all its imports are answered.

**It also runs, in wasm:** 46 checks against known answers, all right (`probes/apps/psdk/README.md`). One piece is too much for
the compiler (killed at 6 GB), so `tools/split.cpp` cuts a large library into parts: 12 here. The functions with jump tables
must stay together, in the first part, which takes 15 minutes and 3.2 GB; the others take about a minute and 1 GB each.

### Changes of stack (coroutines, fibers)

Any arm64 code may point SP at another stack: coroutine libraries and many language runtimes do. wasm hides its own call stack,
so the layer has to act when that happens.

**Which functions: a proof, not a pattern** (`stack.py`). For each function that moves SP otherwise than by a constant, it
follows SP and the return address along every path. The function is cleared only if it always ends on its caller's stack, or
always returns to its caller; in the second case its callers are examined in turn. All others run in a wrapper that compares SP
when they return, so one reported for nothing does no harm. What it knows is arm64, not any library.

- `test/stack.sh`: 13 ways to change stacks (SP from memory, from a register, through a helper, through `x29`, left by `br`,
  by `retaa`, stacks that are copied) are all reported, and what only looks like one is all cleared, at seven compiler settings:
  arrays of variable size, jump tables, computed gotos, `catch` and `setjmp` over them, a callback on another stack.
- In the libraries translated so far: 2 functions of 35,786 in the engine (its one real switch, and libffi's
  `ffi_call`, which is harmless), none in SQLCipher or `libc++_shared`.
- The pattern search it replaces had two faults. It took a minimal switch for an unwinder's register restore. And at `-Oz`
  compilers move SP in a helper that functions share, which would have been taken for a change of stack.

**How** (`rt/fibers.inc`, `rt/fibers.js`). Translated, the function already exchanges the registers and the guest's
stack. What is left is wasm's own stack, which JSPI can park: `WebAssembly.promising` runs a call on a stack of its own and
`WebAssembly.Suspending` sets it aside. Everything stays on one thread, so locks, `thread_local` variables and the WebGL
context keep working; one thread per stack would have broken the last two.

**Checked:** `test/fibertest.cpp` prints the same 10 lines as on arm64 (107 with the rest of the C++ test), with SP from memory
and from a register: 60 coroutines parked 100 calls deep, exceptions and `longjmp` inside, one started from another, 3,000
abandoned on one stack, four threads. In Chrome, a WebGL frame drawn inside a coroutine has the same pixels as one drawn
outside. A switch there and back takes 1.2 µs (Node).

**Limits:**

- **Stacks that are copied are found but not supported.** Some libraries (as far as we know `greenlet`, so Python's `gevent`;
  not tested with it) copy a stack away and another into its place. They start one by returning a second time from an old call,
  whose host frames are gone. The program stops with a message at the first such switch. Supporting it means running any
  function from any return address, by interpreting it there.
- **Needs JSPI:** Chrome since 137; Mozilla announced it for Firefox 153; Safari is unclear. Node 24 needs a flag. Without
  it everything else works and the first switch stops the program with a message.
- **Only on threads the library made** (`pthread_create`). On a Java thread that calls in, a switch stops the program with
  a message.
- **Memory:** each suspended stack holds 256 KB of ours besides the library's own.
- A helper that moves SP for its callers is followed inside one library only, and only through direct calls.
- **A snapshot** of a parked stack is not possible.

### A whole library on both sides: SQLCipher

`test/real.sh` runs one test over a shipped arm64 library (`test/real_arm64.cpp` loads it in a static program under
unkernel) and over its translation (wasm, under Node), and compares the output. The first is SQLCipher 4.6.1
(`libsqlcipher.so`, 5.8 MB, OpenSSL 3.0.14 and SQLite 3.46.1 inside), through its C functions.

**Result: the same 98 lines.**

- **OpenSSL:** 15 digests at 600 lengths each, HMAC, 21 ciphers at up to 27 lengths, encrypted in two pieces and decrypted;
  big numbers, 6 elliptic curves, Ed25519, Ed448, X25519, X448.
- **SQLite:** numbers to the bit, text, dates, JSON, 20,000 rows, joins, window functions, triggers, savepoints, full
  text, r-tree, bound values, error messages.
- **SQLCipher:** key, wrong key, rekey, `VACUUM`, WAL, a raw key, the formats of versions 1 to 4, four threads writing.
- **Each side read the encrypted database the other one made.**

The arm64 program prints the same 98 lines under QEMU, and the C++ test the same 87.

**What it found,** all in the runtime, none in the translated code:

- `mremap` was missing: the build refused the library for it.
- **A read-only shared mapping of a file was a copy, so later writes to the file did not show in it.** SQLite with
  `mmap_size` set could have read old data with no message.
- **SQLite's WAL mode failed** ("disk I/O error"): it needs a shared mapping it can write. Shared mappings are now
  kept the same as their file (`rt/shared_files.inc`). Not covered: stdio on a file while it is mapped.

Translating it took 29 minutes and 3.1 GB, two compilers at a time, on a machine busy with another build. Most of it
was one part of the module, the functions with jump tables (SQLite's interpreter loop).

**Not tested:** its 32 JNI natives (`net.zetetic.database`), which need `android.database` classes, and the library inside
`java.wasm`.

### Graphics: OpenGL ES over WebGL 2

**It works.** `rt/gles.inc` (built with `-DECV_GLES`) gives translated code EGL and OpenGL ES 2 over WebGL 2, in a worker
thread. `test/gl/run.sh` runs a small arm64 library that does what a 2D game library does: a context shared with a second
one, a window, textures, shaders, sprites from memory arrays, blending, scissor, drawing into a texture, reading back.

**Its frame matches this machine's own OpenGL ES driver.** Of 1,228,800 colour bytes, 25,103 differ, all by 1 (rounding).

Time per 640x480 frame, with the pixels read back (one run each, 200 frames):

| | 300 sprites | 2,000 sprites |
|---|---|---|
| Chrome's software renderer | 2.8 ms | 5.6 ms |
| Intel UHD 630 | 4.0 ms | 5.9 ms |

How it is built, and its limits:

- **Shared contexts are one WebGL context.** WebGL cannot share, so each guest context's settings are saved and put back.
  Settings outside the saved list (stencil and depth functions, pixel alignment) leak from one context to the other.
- **One thread draws.** A WebGL context belongs to the thread that made it. Another thread may make a context of the same
  group current, to free what it no longer uses (a garbage collector, a resource's destructor): its deletions wait and are
  made by the owning thread at its next `eglMakeCurrent` or `eglSwapBuffers`; it is answered `glGetError`, `glFlush`,
  `glFinish` and `glGetString`. Any other call there stops the program with a message naming it. A GL call with no context
  current is ignored, as on Android (since 2026-12-21; see below).
- **A window's frame is read back** and given to `ecv_window_post`, which puts it on the app's `Surface` (below).
- **Link options:** hwui's WebGL pipeline in `java.wasm` uses `-sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2`. This needs
  `-sFULL_ES2=1` as well: many libraries draw from memory arrays, which WebGL lacks. With that option
  the app's own Skia drawing gives the same final pixels and answer times (WjASM session, Chromium's software renderer;
  the drawing alone was not timed). `build.sh` takes it in `AOSP_GL_LDFLAGS`.
- **Not tested:** Firefox and Safari.

### Drawing on an app's `SurfaceView`

**It works, inside `java.wasm`, in motu's own renderer** (Robolectric with Android's native graphics). `test/surface.sh` mounts a
Compose screen with a `SurfaceView` between two texts. A small arm64 library, translated, draws on it from its own thread:
four coloured quadrants and a moving bar. `check.py` looks at the pixels of the app's live frames: colours, places, size, and
that the bar moves.

| | Node | Chrome |
|---|---|---|
| Pixels written with `ANativeWindow_lock` | right | right |
| OpenGL ES 2 (`eglSwapBuffers`) | no WebGL there | right |

- **Nothing in the app changes:** the library gets the `Surface` from Java as on a phone, and frames go through
  `dev.motu.android.Ndk` to motu's compositor.
- **Frames are black until the library has drawn:** one here, some seconds for an engine that starts a language runtime first.
- **A real engine draws this way too**, in Chrome, and all its frames are right with a fix to motu's `SurfaceLayers`:
  `probes/apps/psdk/README.md`.
- **A snapshot cannot hold a native thread's stack.** Take it with the library loaded and idle; show the surface after the
  restore.
- **Time per frame:** see the same file. Each OpenGL frame is still read back from the GPU (`glReadPixels`, about 3.4 ms at
  720x400 in Chrome's software renderer), then given to the window; `eglSwapBuffers` logs both every 1,800 frames.
- **A stall of about 2 s every 4.3 s, found and explained:** it is in Android's host code, for any library that posts frames.
  hwui's `ThreadBase::waitForWork` keeps its wait in an `int`. Work to do now is queued with the time 0, so the wait is
  `0 - now` in 32 bits of nanoseconds: positive for half of every 2^32 ns, and the render thread sleeps with work in its queue.
  With `nsecs_t` there instead, the probe's 600 frames had no stall, where there were ten. The engine's 16,200 had none either. The fix is in
  `aosp/patches/include/thread/ThreadBase.h`; a `java.wasm` has it once hwui is rebuilt.
- **A window whose view has gone** gives `EGL_BAD_NATIVE_WINDOW`, where the runtime used to stop the program.

### `libandroid` and JNI

`rt/android.inc` answers the NDK's `libandroid` as motu's `packages/android/ndk` does: through the static methods of
`dev.motu.android.Ndk`, so assets, the configuration, windows and sensors are the app's own. Frames drawn with OpenGL ES
go to the app's `Surface` through it as well (read back, then drawn by the framework: correct, not fast).

- **The looper** has no file descriptors, because Emscripten has no `epoll`. `ALooper_addFd` is missing, and the build
  refuses a library that imports it.
- **30 functions stop the program with a message:** input queues and their events, and the NativeActivity's own calls.
  Only an app built on `NativeActivity` is given such objects.

**JNI was incomplete, and is now whole** up to JNI 1.8's table. The runtime had bridged only what the first libraries used:
no `Call...Method` at all. Two functions were wrong: `GetJavaVM` gave the library a host pointer, and
`AttachCurrentThread` read its arguments with the wrong layout.

`test/ndk.sh` runs `ndktest.c`, translated, in this machine's JVM with stand-ins for Android's classes: 25 checks, all right.
The real `dev.motu.android.Ndk` is used by `test/surface.sh`, for windows only.

### A whole app, and its engine inside `java.wasm`

The sample app is PSDK: a game engine with a language runtime inside. `translate_app.py` refuses none of its 4 libraries, and
the engine runs inside `java.wasm`, started from Java as the app starts it. Scripts and figures: `probes/apps/psdk/`.

**Starting it found four faults, all in the runtime, none in the translated code:**

- `socketpair` does not exist in Emscripten (`rt/sockets.js` now).
- A blocking `read` of an empty pipe failed at once instead of waiting.
- **Android's log was written to stderr.** A library that redirects stderr into its own log got each line back to log
  again, without end. It goes to the console now, as do the runtime's own messages.
- At exit the runtime's tables were destroyed while the library's threads still used them.
- **A library that redirected stdout took the JVM's as well** (found on the app's screen): the two share descriptors 0 to 2
  here, while on Android Java's output goes to the log. A library now has its own from the moment it redirects one.
  `test/posixtest.cpp` checks `dup2`, `close`, `freopen` and stdio on them, as on arm64, and that the host's output survives.

**Java's `os.name` is `emscripten` in WjASM**, where a phone says `Linux` (and `os.arch` `aarch64`). Code that chooses its
library by them refuses to start. `test/surface/lib.sh` sets both; WjASM itself does not yet.

### Libraries loaded while the program runs

`java.wasm` no longer has to be linked again for each app. `translate_app.py APP.apk OUT --modules` makes each library a
WebAssembly module, `OUT/lib/lib<name>.so.wasm` beside the app's own `lib<name>.so`. One `java.wasm`, the same for every app
(`nativelib/jvm/link.sh loader`), loads them; no glue and no bridges are generated.

- **Loading** (`rt/jvm.inc`): `System.loadLibrary` finds `lib<name>.so` on `java.library.path`, as on any JVM, and calls `dlopen`.
  The launcher's `dlopen` is ours, so HotSpot is unchanged. It loads the module, after the libraries it needs (`DT_NEEDED`)
  that lie beside it.
- **The module** (`module.sh`, `rt/modules.inc`, `rt/modules.js`): position-independent, against `java.wasm`'s memory and function
  table. Emscripten's `dlopen` is not used. A module may import only what `rt/exports.txt` lists; the build checks it.
- **Threads:** memory is shared, function tables are not. Every call into a library passes one place, `dispatch`; a thread that has
  not met a module yet makes its own instance there, with the same indices. Threads that ran before the library was loaded work.
- **The function table:** `java.wasm` leaves its first 262,144 indices free for modules, so nothing that adds functions at the
  table's end (the Java JIT) can meet them.
- **Native methods:** a method's address is the arm64 function's own. All native calls go through `ffi_call`, which has the types
  of the arguments; ours knows such an address and passes them as AAPCS64 says. Arguments beyond the 8 integer and 8
  floating-point registers go on the stack, which the generated bridges could not do.
- **Asyncify** does not see a module's code. So a thread inside a library is not parked for a snapshot: the snapshot waits
  until it is out. A thread the library started itself is never out while it lives, so a snapshot cannot be taken then.

**Checked:**
- `test/run.sh modules`: libc++_shared and the C++ test as two modules, the same 112 lines as arm64 (exceptions, `longjmp`,
  threads, fibers, `thread_local`).
- `test/jni.sh`: in `java.wasm`, a library that needs another, with native methods of every type, 22 arguments,
  `RegisterNatives`, calls back into Java, a thread of its own, and six Java threads older than the library. The output is the
  same as that of the same C on the desktop JDK.

- A whole engine (`probes/apps/psdk/README.md`) from modules: no wrong frame in Chrome, from a snapshot taken with its libraries
  loaded, and about 15% less time per frame than linked in.

**Cost:** the link takes 5 minutes, once; the result is 37 MB. A module's bytes stay in memory.

**Known flaw:** HotSpot prints a warning about the stack guard at the first library: its check does not read 64-bit ELF files here.
It has no effect.

**A cache of translations:** every library is translated at the same link address, so its module depends only on its own
bytes. `translate_app.py` keeps each module in `build/nativelib/c/module-cache` (or `NATIVELIB_CACHE`). The key is the
library's content, its entry point and a hash of everything that translates it: the lifter, its semantics, `rebias`,
`split`, the scripts, `rt/exports.txt`, the interpreter, the conformance tests, `emcc`'s version and the optimisation level.
A library seen before, in this app or another, is copied, not translated. A module kept without the conformance test
counts only for builds that skip it too, and the next verified build replaces it.

**Which `.so` a module was made from:** `module.sh` (with `SO=`, as `translate_app.py` passes it) appends a section
`ecv.so` to the module: the library's size and a 64-bit hash of its bytes (`stamp.py`). The loader computes the same of
the `lib<name>.so` beside the module, and stops with a message if it is another one, or if the module has no such section.
This reads the library once at each load: 36 ms for the 27 MB engine (in wasm, under Node).

Checked: the sample engine's four libraries translated from its APK took 2,145 s (two compilers at once, `-O3`); the
same command again took 1 s, every module byte for byte the same. From those modules, all four at the same link address,
the engine draws in Chrome with no wrong frame (131 right, 19 black at start), from a snapshot taken with them loaded.
`test/jni.sh` passes with the check on, and a module beside a changed `.so` is refused:
`libjnitest.so.wasm: made from another …/libjnitest.so: translate it again`.

**How much of a library runs** (`ECV_COVERAGE=1` for `tools/rebias`: each lifted function counts its calls; the loader prints the
counts every 10 s; `tools/coverage.py` adds them up against the module's function sizes, `tools/wasm_funcs.py`). The sample
engine, from its start to its title screen and about 110 frames in Chrome:

| | functions | wasm code |
|---|---|---|
| in the module | 35,786 | 53.0 MB |
| ran at least once | 3,328 (9.3%) | 7.4 MB (14%) |
| 99% of all calls | 861 | 2.3 MB |

The largest functions that ran are 230 KB and 223 KB; one of 162 KB was called 47,852 times. Only one screen ran, with no
input (the harness has no touch yet), so a whole game reaches more. One frame of that run took 18 s; none did in the same
run without counters, so the counters are the likely cause; not looked into.

**Data in code:** assembly keeps tables among its code. The lifter took a point inside OpenSSL's P-256 table
(`ecp_nistz256_precomputed`, 151 KB) for a function, and made 2.5 MB of wasm of it, the module's largest function. `rebias`
now reads the library's symbols: a lifted function whose entry is inside a data object (`STT_OBJECT`) of an executable section
becomes a trap. The engine's module, with counters added, went from 91.1 to 89.7 MB.

**Not done:** unloading.

### What is WjASM's, and what is Android's (2026-12-20)

The layer is WjASM's and is linked to no app framework. It keeps what any arm64 library needs: the translation, bionic's
ABI (`rt/bionic_*.inc`, `rt/sockets.js`), EGL and OpenGL ES (`rt/gles.inc`), JNI and the loader. **No Android core code
stays here.** The NDK's Android APIs, APKs, DEX files and the tests in motu's renderer moved to motu, in
`packages/android-browser/native-libs/` (branch `feat/native-libs`):

- `ndk/android.inc`: `libandroid`, now an extension of the runtime;
- `apk/translate_apk.py`: an APK's `lib/arm64-v8a` through WjASM's `translate.py`;
- `test/`: `ndk.sh`, `surface.sh`, `site.sh`, and `psdk/`, the sample app.

Earlier sections name these files where they were then: `rt/android.inc`, `translate_app.py`, `dex.py`, `test/ndk.sh`,
`test/surface.sh` and `probes/apps/psdk/`. The AndroidX graphics-path spike (`nativelib/harness/`, `nativelib/gpath/`,
`link.sh gpath|c|control|app`, the bridges per JNI signature) is gone too; it is still in git history. A library's
natives now come only from its own `JNI_OnLoad` and `RegisterNatives`, or from its `Java_*` exports through the loader.

**The extension point,** for whatever lives outside WjASM:

- `ECV_EXTENSION(name, init, onload)` in an `.inc` file, compiled into `rt/ecv_rt.cpp` (`-DECV_EXTENSIONS="list.h"`).
  `init` runs once before the first library loads; it adds imports (`LIBC`, `add_thunk`) and names its libraries for
  `dlopen` (`own_libraries()`). `onload(JavaVM *)` runs with the first `JNI_OnLoad`.
- `nativelib/jvm/link.sh [obj...]`:
  - `EXTENSIONS="a.inc b.inc"`;
  - `EXTRA_LINK=FILE`, one entry a line: `*.o` and `*.a` are linked in, any other line is a link option;
  - `NAME=x` for `build/nativelib/jvm-x` and `out/nl-x`.
- `nativelib/c/translate.py OUT LIB.so|DIR... [--imports FILE] [--objects] [--extension FILE.inc]`:
  - `--imports`: the names an extension answers, so the build gate does not refuse a library for them;
  - `--extension`: the runtime that `--objects` builds includes these;
  - with no flag, it makes stamped, cached modules for the loader.

**Checked after the split:**

- `test/run.sh lib ref test x86 wasm modules translate`: x86_64, wasm, modules and `translate.py` give arm64's output, line for line.
- `link.sh` builds the plain loader, `out/nl-loader`, in 387 s; `test/jni.sh` gives the desktop JDK's answers.
- From motu, through the extension point:
  - `test/ndk.sh` passes its 25 checks;
  - `test/site.sh` links `out/nl-android` in 401 s;
  - PSDK's APK through `apk/translate_apk.py` translates all 4 libraries in 1209 s, again from nothing, because
    `tools/rebias` changed;
  - the engine in Chrome: 132 frames right, 18 black while Ruby starts, none wrong;
  - `test/surface.sh` is right in Node and Chrome.
- These frame checks need motu's fix for torn SurfaceView frames (8892bbd). With an app classpath built before it, each run
  had one frame that mixed two of the library's frames.

### Loading a library in pieces (2026-12-20)

**What the first measurement showed:** Chrome compiles the engine's 88.6 MB module in 105 ms (lazy compilation; 494 ms
eager), instantiates it in 18 ms and applies its data relocations in 10 ms; a second thread's instance takes 3 ms. Start-up
compilation is not the cost. The cost is the download: 34 MB gzipped, of which the module's data section is 32.8 MB, and
26.7 MB of that is the library's rebased ELF image, embedded so the module can stand alone.

**The ELF image left out.** The `.so` already lies beside its module, so the module only carries the bytes in which the
rebased image differs from it: a custom section `ecv.elf` (`stamp.py --image`), runs of (gap, length, bytes). The loader
(`ecv_module_load_with`) rebuilds the image from the `.so` it has read anyway to check the stamp. For libc++ the section is
93 KB instead of 9.2 MB.

**Hot and cold.** `tools/coverage.py --profile` turns a run's counters into a list of the functions that ran.
`translate.py --profile FILE` gives it to `tools/pieces`, which splits the lifted library:
- the main module holds the functions of the profile, everything their addresses are taken by, and the data;
- the cold module, `lib<name>.so.cold.wasm`, holds the rest. Its variables come from the main module (`GOT.mem` imports,
  resolved by `modules.js` against the main instance);
- a call that crosses goes through `__remill_function_call`. The main module's table holds null for a cold function;
- `dispatch`, finding null, loads the cold module once, under the module lock, and publishes its function pointers
  atomically. Other threads attach it when they next need modules;
- a section `ecv.main` (a hash of the main module) ties the cold module to its main module. A cold module made with
  another main module, or a file that is not one, stops the program with a message.

Without a profile, `translate.py` still leaves the image out (a module and no cold part). The cache key includes the profile.

**Checked:**
- `test/run.sh pieces`: libc++ with every other function hot (2,879 functions; 405,345 of 845,103 instructions cold; 5,843
  calls cross between the two) and the test library with its image left out: arm64's 112 lines. The main module is 3.07 MB
  and the cold one 1.82 MB, against 13.4 MB for the module with its image inside. With an empty file as the cold module, the
  first cold call stops with "not the cold module of a library": it is loaded on demand.
- The sample engine, translated with the profile of its title screen (3,328 functions): `librgss_runtime.so.wasm` is 42.9 MB
  and its cold part 36.9 MB, against 88.6 MB; libc++ (no profile) goes from 5.5 to 4.4 MB. In Chrome, from a snapshot:
  132 frames right, 18 black while Ruby starts, none wrong, as with whole modules. That run did not say whether the cold
  part was loaded; the loader now logs it ("a function outside the profile was called").
- It is (2026-12-21): 12 s after the page starts, before the engine's first frame, the 36.9 MB cold part loads. The first 60
  frames have one of about 0.6 s, in each run: likely that module compiling; not measured apart.
- Time per frame, as in the sample's README (`surface.sh speed`, 5,400 frames, three runs): 9.41, 9.49 and 9.38 ms, against
  9.4, 9.7 and 9.6 with whole modules: loading in pieces costs nothing once loaded.

**Not done:** a profile from more than one screen; fetching the cold part before it is needed.

### A spike of option 3: translating while the program runs (2026-12-20)

Option 3 is the in-browser path, for apps whose libraries were not translated at build time. A library loaded with no module
(an empty function table) is translated a function at a time, at its first call, straight from arm64 to wasm, with no LLVM
(`rt/jit.inc`, `-DECV_JIT`). It borrows nothing from `aot/` or `jit/`.

**How it works:**
- `dispatch` finds no function and calls `jit_function`. The function's blocks are found from its entry by following
  branches. A function start is a symbol or an FDE of `.eh_frame`, so stripped libraries have them too; code that runs into
  another start ends there.
- The function becomes a WebAssembly module of its own, with one function of the lifted functions' type, (arena, State *, pc,
  lib). It goes into the program through the module loader: its own table slot, an instance on every thread, kept in
  snapshots. Blocks are the cases of a loop around a `br_table`.
- Registers stay in `State`, as for the lifted code, the interpreter and the thunks, so any of them can call any other.
  `BL` and `BLR` go through `__remill_function_call`; a `B` to another function or an unknown `BR` is a tail call through
  it; `RET` returns, and sets PC.
- Integer instructions, loads and stores, exclusives (a monitor of address and value) and ordered accesses are translated
  in place. An instruction it has no translation for calls `ecv_jit_slow`, which runs it with the interpreter: floating
  point, SIMD, LSE atomics, CRC and the rest. This happens only if the instruction is ever reached.
- `eh.py` and `stack.py` are ported, and run when a library is first met:
  - landing pads from the FDEs' call-site tables, and calls to `setjmp` through the PLT: such a function runs under
    `ecv_guard`, which enters it again there;
  - libunwind's register restore ends in `ecv_resume`;
  - a function that sets SP otherwise than by a constant, and may return elsewhere than to its caller, runs under
    `ecv_same_stack`.
- An address inside a function translated already (a case of a jump table) translates that function again, with one more
  entry. The entry gets the bare body: the guard of the frame already running stays in charge.

**Checked:**
- `test/jit.sh`: a test library (arithmetic, bits, control flow, memory) gives arm64's 20 lines, the same as its lifted module.
- `test/run.sh jit`: libc++_shared and the C++ test, both translated only while they run, give arm64's 112 lines:
  exceptions, `longjmp`, coroutines on stacks of their own, threads, `thread_local` and the POSIX layer. A library that
  copies its stacks still stops with a message.
- `conform/jit.sh` (new): gen.py's conformance tests of the sample engine's four libraries, each part's `conform.so` run by
  the JIT, against arm64 under QEMU. 25,606 instruction words: 25,482 the same, **0 different**, 124 untranslated:
  - AES (`aese`, `aesd`, `aesmc`); our `getauxval` reports no crypto extension, so libraries that check it never reach them;
  - half-precision `fmsub`;
  - SVE words that are data among the code;
  - `bif` on 8 bytes, an interpreter bug, fixed since.
- What the JIT makes of whole libraries (`JIT_SCAN=1 test/jit` runner: every word of the code sections):

| library | words | translated | interpreter | unknown |
|---|---|---|---|---|
| libc++_shared | 153,998 | 99.48% | 0.51% | 0.014% |
| librgss_runtime | 2,213,175 | 96.67% | 2.00% | 1.33% |
| libepsakdf | 903 | 94.02% | 5.98% | 0% |
| libandroidx.graphics.path | 963 | 83.59% | 16.41% | 0% |

  Most of the engine's "unknown" is data among the code (OpenSSL's tables); the instructions in it are AES and SHA.

**Speed** (Node, one run each):
- The test library's benchmark (sieve, CRC, matrix): 1.38 ms a round, against 0.54–0.70 ms for its lifted module.
- The C++ test: 1.3 s against 0.78 s in all. It translates 933 functions, 47,200 instructions (306 through the
  interpreter), into 1.78 MB of wasm in 173 ms: 0.19 ms a function, compilation and instantiation included.
- A call of a function with landing pads: 59 ns against 12 (the guard). A throw caught one frame up: 128 µs against 64.
  `setjmp`, `longjmp` and a switch of coroutine cost about the same as lifted.

**What the spike found in shared code:** the interpreter now knows the Advanced SIMD copies (DUP, INS, UMOV, SMOV, EXT, TBL,
TBX), scalar floating point that only the lifter knew (FMOV immediate, conversions to and from integers, FCMP, FCCMP,
FCSEL), the LSE atomics (LDADD and the like, SWP, CAS, CASP) and the reductions across lanes. The lifted code gets them too:
`test/run.sh x86 wasm modules pieces` still gives arm64's output.

**Not in the spike:**
- floating point and SIMD in wasm: each such instruction goes through the interpreter;
- registers kept in locals, which is where most of the 2× is;
- an exclusive reservation across a call;
- keeping translations between runs (IndexedDB), and the JIT inside `java.wasm` (`link.sh` with `-DECV_JIT`) for a whole
  app.

### Option 3 as a mode of the runtime (2026-12-21)

The JIT is now a mode of sowasm's runtime, chosen when linking and when running:
- **Link:** `nativelib/jvm/link.sh` with `JIT=1` (a library with no module is translated while it runs) or `JIT=all` (even
  one that has a module). Without `JIT`, nothing of it is linked.
- **Run:** the JVM property `sowasm.jit`, else `SOWASM_JIT`: `off`, `on`, `all`, and `trace` or `profile` after a comma.

**What changed since the spike:**
- Registers X0 to X30, SP and the flags live in wasm locals: loaded at the start and after each call out, stored before each
  call out and at return. A block that branches to its own start is a wasm `loop`.
- Entries known before the code runs: RELATIVE and RELR relocations that point into a function, and switch tables, found
  from their pattern (ADRP and ADD of the table, ADR of the base, a load, ADD lsl #2, BR; the bound from CMP and B.HI or
  B.HS). A function with more than 8 entries dispatches through a map from address to block. In the sample game this took
  the translations made again from 940 to 57, and its wasm from 105 MB to 19.8 MB.
- A function that both has landing pads and may change the stack runs under both wrappers.
- A JVM linked for dynamic linking (`java.wasm` a `MAIN_MODULE`, `libandroid_runtime.so` beside it): `link.sh` reads the
  dlfcn mode of `build/wasm` and wraps Emscripten's `dlopen` and `dlclose` (sowasm `-DECV_DLFCN_WRAP`, `rt/dlfcn-wrap.js`).
  Only arm64 ELF files are claimed; a wasm side module goes on to Emscripten.

**Checked:** `test/jit.sh`, `test/run.sh jit` and `test/jit-web.sh` (the same C++ tests in Chrome) give arm64's output;
`conform/jit.sh` on the four libraries: 25,606 words, 0 different.

**The sample engine** (motu's `native-libs/test/psdk/jit.sh`; the APK's libraries as they are, no module made):
- Node: 3,059 functions translated up to the first GL call, 2,809 instructions of them left to the interpreter, 19.8 MB of
  wasm, 3.1 s spent translating.
- Chrome: 814 frames right, 33 black while Ruby starts, none wrong. The window comes at about 27 s; then 17.3 ms a frame,
  with the engine's limit of 60 a second, as with modules.
- What had made it take minutes was the page, not the JIT: each line of output appended to its `<pre>` made the page's
  thread lay the text out again, 60 to 90 ms late on average, and every call proxied to that thread (each file read)
  waited as long. The page now keeps 500 lines.

### Toward a translation layer in WjASM

Where the spike stands: the risky part, translating correctly and running inside `java.wasm` (snapshot
included), is done. Everything around it is wired by hand for two libraries that import only plain C
functions and use no C++, threads or exceptions. Effort figures below are estimates.

**What exists:** the pipeline (`lift.sh`), the runtime (loader, relocations, calls both ways,
per-thread `State`, nesting), about 45 JNI and 20 libc functions, bridges per JNI signature, the
conformance test, and a static relink with a hand-written shim per library.

**What's missing, in order:**

1. **An automatic build step:** done (phase 1, above), with the conformance test as part of it.
2. **The bionic ABI layer and linking between libraries:** libc, libm and linking are done (phase 2,
   above), and the rest of what the engine imports from libc (phase 4). Of the NDK libraries, EGL, GLES and
   `libandroid` have a first version (above); OpenSL ES is not started; see below.
3. **C++ exceptions and `longjmp`:** done (phase 3, above).
4. **A loader of its own instead of the relink:** done (above).
5. **Instruction coverage as a build gate:** done (above), with unkernel and QEMU as oracles. Whole libraries:
   SQLCipher done (above). Still to add: more of them, and a run on a phone.
6. **Speed:** keeping `State` fields in locals (most of the 4.7× on float code), and the 250 ns
   per call.

**What exists elsewhere for step 2.**

- **motu's `packages/android/ndk`** (about 5,800 lines) answers x86_64 bionic on glibc, for motu's
  server renderer, through AOSP's bionic linker (libhybris):
  - a bionic libc shim: `abi.c`, `abi_posix.c`, `libc_pthread.c`, `libc_stdio.c`, `libc_math.c`,
    `libc_misc.c`, the `__*_chk` functions;
  - an ABI probe (`probe/abi_probe.c`) that compiles every type, offset and constant of bionic's
    headers on both sides and reports the differences;
  - the NDK libraries (liblog, assets, bitmaps, `ANativeWindow`, choreographer, looper, input,
    sensors, AAudio, OpenSL ES, EGL, media) over the renderer's own Android, through
    `dev.motu.android.Ndk`;
  - a coverage report (`motuNativeCoverage`).
- **It does not drop in.** It relies on bionic and glibc agreeing on x86_64 almost everywhere. Here the
  pair is arm64 bionic (64-bit pointers and `long`) against Emscripten's musl (wasm32), which adds:
  - every struct holding a pointer or `long` converted at the boundary (`iovec`, `msghdr`, `tm`,
    `timespec`, `stat`, `dirent`, `addrinfo`, `char **` arrays);
  - variadic functions (`printf`, `open`, `fcntl`, `ioctl`) reading arm64's 32-byte `va_list`;
  - callbacks into translated code (`qsort`, `pthread_create`, `atexit`, signal handlers) through an
    adapter that turns a guest address into a host function pointer;
  - raw `svc` system calls mapped to Emscripten's;
  - what the browser can't do at all: `fork`, `exec`, `epoll` (motu's looper uses it), signals.
- **What carries over:** the probe, retargeted to the NDK's arm64 and emcc's wasm32, gives the exact
  list of differences; the shims' behaviour; the NDK libraries' design (WjASM runs motu's renderer, so
  the same JNI C code can be compiled with emcc); the coverage report as a build check.
- **WjASM itself has no bionic and no NDK libraries** (confirmed with the WjASM session, 2026-12-19).
  Its AOSP natives (hwui/Skia, minikin, ICU, androidfw) are built against musl and export none of
  liblog's, `AAsset_*`, `AndroidBitmap_*`, `ANativeWindow_*`, choreographer or looper functions.
  Graphics is software Skia; there is no EGL or GLES. Usable: musl's layouts as the wasm32 side, and
  the AOSP code already linked (androidfw's assets, hwui's bitmaps) under the NDK wrappers.
- **Practical note:** a relinked `java.wasm` takes whatever AOT method set `deps/jdksrc`'s `cpu/zero`
  holds at link time. Check that no AOT rewrite (`aot/app-site.sh`) is running before relinking.

### Sound, touch, GL from other threads, faster frames (2026-12-21)

The sample engine, loaded in pieces, on a `java.wasm` linked with motu's libandroid and libOpenSLES extensions
(`android-browser/native-libs/test/site.sh`). Each check runs in Chrome from a snapshot; `surface.sh` names them.

- **Sound** (`ndk/opensles.inc` in motu: an engine, an output mix, buffer-queue players, each a stream of motu's `audio.c`).
  The engine's OpenAL opens it with `dlopen` and plays through it. `test/ndk.sh` checks it against stand-in classes, 35 checks.
  In a page the PCM goes to a ring in the program's memory, read by an AudioWorklet: nothing passes through the page's main
  thread but the setting up. `surface.sh played` plays a looping 440 Hz tone from Ruby for about 4 minutes: 48,000 frames a
  second, the peak at 0.218 as made, **no underrun**. The two steps to that:
  - Proxying each chunk to the page's main thread delivered about 7,000 frames a second of 48,000: about 600 chunks late.
  - With the worklet, still 8 to 10 underruns per run, one about 2 s after each of the JVM's young collections (7 to 117 ms).
    The stream's thread also wrote each chunk to the app's AudioTrack, through JNI, and that waits out the collection, longer
    than the 2 bursts of the device's buffer. Now, in a page, the chunk goes to the page only (`motu_audio_sink` returns 1;
    the AudioTrack is still made, played, paused and stopped), and the buffer there is 125 ms. The worklet keeps about 100 ms
    ahead and plays up to 0.5% faster or slower to hold it: `audio.c`'s clock and the sound device's drift apart.
- **Touch:** motu's `Touch` from the page to the app's SurfaceView, then to the engine's `on_touch_began/moved/ended` through
  JNI. `surface.sh played` sends a press at (100, 300), a move and a release: Ruby gets the three, at the right places.
- **GL from other threads** (`rt/gles.inc`): another thread may make a context of the same group current and free textures,
  buffers and the like; they are deleted by the drawing thread at its next swap. `test/gl/run.sh` does it from a second
  thread at frame 1: no error, the texture gone after the swap; the frames are the same as before (25,103 bytes differ, by at
  most 1, from the desktop driver's).
- **Frames:** each frame used to be flipped, then its red and blue swapped, then copied into a Java bitmap by `Ndk.post`
  (3.6 to 4.7 ms with the reading back). Now one pass flips and swaps, and motu's `SurfaceLayers.post` copies straight into
  the SurfaceView's spare buffer: 0.6 ms arranging, 0.4 in `Ndk.post`. Reading the frame back from the GPU is the rest, 3.5 ms.
  `surface.sh speed 5400`, from frame 600: **5.92 and 5.92 ms a frame** (169 frames a second), against 9.43 before; a third
  run while another Chrome loaded the machine, 10.6. `surface.sh chrome`: 132 frames right, 18 black while Ruby starts, none wrong.

**Not done:** reading frames back without waiting (a pixel buffer, a frame later; a frame drawn once and then left would
never show); a real game; the app's own screens; sound from more than one player at once in a page.

## Answers to the brief's questions

### 1. unkernel's engine

- **What it is:** kwemu, an aarch64 CPU in Zig, linked into a Linux 7.3 kernel compiled to wasm32.
  - Decoded ops run on an interpreter.
  - Hot blocks go to a JIT that emits a wasm module per block, installed into the kernel's table
    (`kw_host_jit_compile`).
  - Floating point stays on the interpreter.
- **No user mode:** there is no mode that runs one ELF with its syscalls handed to the host.
  - kwemu returns to the kernel at every syscall, and walks the kernel's page tables.
  - `unkernel.wasm` exports only `_start`, `kw_resume`, `ret_from_fork` and `kw_abi_version`.
  - Its memory is its own (`env.memory`, 32-bit), separate from `java.wasm`'s.
- **JSPI:** required (`WebAssembly.Suspending` for task switches). Node needs 24.20 or
  `--experimental-wasm-jspi`.
- **Licence:** "MIT AND GPL-2.0-only".
  - The kernel and kwemu are GPL (unkernel's own code is GPL-2.0-or-later; Linux and BusyBox are
    GPL-2.0).
  - The SDK and page are MIT.
  - The GPL part is the engine itself, so shipping B means shipping GPL code and its source offer.
- **Size:** 13.3 MB of wasm, 5.0 MB gzipped.
- **Bionic does not run on it as shipped.** bionic's allocator (scudo) tags heap pointers in the top
  byte (`0x02…`) and relies on arm64 Top-Byte-Ignore, which every arm64 Linux gives user space. kwemu
  does not implement it.
  - Even `int main(){return 7;}`, built static with the NDK, faults ("fault above TASK_SIZE") on its
    first `malloc`.
  - Debian worked on 2026-12-17 because glibc does not tag pointers.
  - The harness gets around it with its own untagged `malloc` (`nativelib/harness/untagged_malloc.c`).
    A real Android library has its `malloc` resolved by the bionic linker: the guest would need a
    patched bionic, or a fix in kwemu.

### 2. The boundary, for B

- **What crossing means:** B is not one library in the JVM's address space. It is a second machine, a
  Linux kernel with its own memory, CPUs and scheduler. Every JNI call crosses both ways:
  - Java → JS → the guest's shared memory → a guest thread;
  - and each `JNIEnv` callback goes back the same way: graphics-path's `conic` makes 5, `iter` makes 1
    per segment, the KDF 5.
- **What a crossing costs:** 0.18 µs at best, which spends a host core on a spinning guest thread
  permanently. Without spinning it is futex and JSPI round trips, in milliseconds (`exec()`: 1.8 ms).
- **Pointers can't cross: this blocks B for real libraries.**
  - graphics-path's iterator reads Skia's `SkPath` through `Path.mNativePath`, a 32-bit address in
    `java.wasm`'s memory. The arm64 code would read the guest's memory at that address, with 64-bit
    struct layouts.
  - The same holds for anything that touches another library's native objects:
    - `AndroidBitmap_lockPixels`;
    - `ANativeWindow`;
    - GL and EGL contexts;
    - `AAssetManager`;
    - and what PSDK's `librgss_runtime` does all day.
  - Only libraries that take and return plain arrays (graphics-path's `conic`, epsakdf, SQLCipher's
    byte buffers) could cross, by copying.
- **What the library needs in the guest:** bionic's `libc.so`, `libm.so`, `libdl.so` and `liblog.so`
  through a bionic linker. That means Android's user space, or motu's libhybris loader built for arm64
  in a glibc guest (a Debian image). The test harness covered graphics-path's 8 imports and epsakdf's 7
  with its own. SQLCipher has 192 imports and 23,000 relocations. librgss would also need EGL, GLES and
  OpenSL, which would have to reach the browser from inside the guest (unkernel has virgl for that).
- **The brief's stop rule applies.** B "only works by emulating much more than the library": a whole
  Linux kernel, a bionic user space and a cross-machine JNI bridge. Per the brief's rule, I stopped
  there and did not build a JNI bridge.

### 3. Build, for A

- **Static, done.** graphics-path compiles with emcc after two changes:
  - a stand-in `<android/api-level.h>` (`nativelib/compat`);
  - `-include stddef.h`, because bionic's headers pull in `size_t` and musl's don't.

  The library is linked into a relinked `java.wasm` as built-in library "gpath" (`nativelib/jvm/`).
  Two things a real integration must handle:
  - **The library's name:** `androidx.graphics.path` can't be a C identifier. A static JDK looks for
    `JNI_OnLoad_androidx.graphics.path`, so `gen_dlfcn.py` must declare such names with an asm label.
  - **The JNI version:** a built-in library's `JNI_OnLoad_<name>` must return JNI 1.8 or later.
    graphics-path returns 1.6, so the shim raises it, as `android_onload.c` does.
- **Dynamic: blocked by Emscripten, not measured on the JVM.** With emsdk 7.0.1, `MAIN_MODULE=2`,
  pthreads and Asyncify together fail (`build/nativelib/dyn/main2.c`):
  - a side module `dlopen`ed on one thread is called fine there;
  - a thread created afterwards traps with "table index is out of bounds";
  - without Asyncify the same program works.

  WjASM needs Asyncify for its snapshots, so a separately loaded library needs WjASM's own loader. The
  AOT design is the model for it: table slots allocated in shared memory, lazy per-worker
  instantiation, re-instantiation at the same slots on restore. `MAIN_MODULE` also needs every object
  in `java.wasm` rebuilt `-fPIC`, which I did not attempt. PIC itself costs nothing measurable: the side
  module ran `conic` at 308 ns against 336 static, and the KDF at 160 MB/s against 149.

### 4. The same calls under A and B

These are in the tables above.

- **Correctness:**
  - A matches the shipped x86_64 binary bit for bit, and Java in WjASM matches Java on HotSpot bit for
    bit.
  - The shipped arm64 binary differs in the last bits of floats, because it is built with
    `-ffp-contract=fast` and arm64 has FMA. It differs the same way on a real phone; it is not an
    emulation error.
- **Speed:** A's per-call costs are dominated by WjASM's JNI path, not by the library's code. B adds
  26× slower floats, 4–14× slower integer code, and the crossings, on top of that same JNI path.

### 5. Effort and licences

| | A | B |
| :-- | :-- | :-- |
| **Per library** | Build from source with emcc. Small libraries take minutes (graphics-path: two flags; epsakdf: none). SQLCipher: the SQLite amalgamation plus a crypto provider (OpenSSL 3 for wasm, or SQLCipher's other providers) plus sqlcipher-android's JNI glue: days. Not done here. | none for the binary itself; everything is in the bridge |
| **Per app** | Today a relink (5–6 min) and the dlsym table; later WjASM's own loader. Generate the `ffi_call` signatures the app's natives use. | Bionic in the guest (with Top-Byte-Ignore fixed), a JNI bridge across two memories that copies arrays and can never pass native pointers, and GL/audio forwarding for graphics libraries |
| **Must ship** | the library's wasm (KBs) | unkernel (5 MB gzipped, GPL), a bionic user space, the arm64 `.so`, and a second snapshot |
| **Licences** | the library's own (graphics-path: Apache-2.0; epsakdf: the user's own) | plus GPL-2.0 for the kernel and kwemu |

## What blocked me, and where I stopped

- **B: the JNI bridge across two memories was not built.** It would only fit array-in, array-out
  libraries, and the measured parts (guest speed, crossing cost, boot, snapshot) already decide B.
  Bionic needed a workaround to run at all (no Top-Byte-Ignore in kwemu 0.3.0).
- **A dynamic:** Emscripten's `dlopen` with pthreads and Asyncify is broken (above). A full `-fPIC`
  rebuild of the JDK and AOSP was not attempted, so the dynamic-linking cost for the whole JVM
  (`aot/screens-bench.sh`) was not measured.
- **A static:** adds no code to existing hot paths, only the library and dlsym table entries. Frame
  time was not re-measured.
- **SQLCipher:** not built for A or B (for C, see above). Its import list (192 libc and liblog imports, pthreads,
  sockets, `dlopen`, OpenSSL 3.0.14 inside) sizes the work above.
- **PSDK's `librgss_runtime.so`:** not attempted under A or B (for C, see phase 4). It needs EGL, GLESv3, OpenSLES and libandroid, which
  rules out B (native pointers everywhere).
- **C:** SQLCipher was not run inside `java.wasm`. C's speed was not optimised at all beyond folding remill's annotation calls.
- **Chrome:** not run. Every timing is under Node.

## Recommendation

1. **Default: A.** Build each native library from source into WjASM. For the code itself, A is within
   1.3× of native x86_64 for floats and integers.
2. **What to fix first in A is WjASM's JNI path, not the libraries:**
   - generate `snap_ffi` signatures for the natives an app registers, so a 7-argument float call stops
     going through libffi's JavaScript (5.5 µs → about 0.4 µs);
   - teach `gen_dlfcn.py` dotted library names;
   - raise the JNI version in the shim.
3. **Then replace relinking with WjASM's own module loader,** modelled on the AOT code installation,
   once a second app needs a library. Emscripten's `dlopen` won't do (broken with Asyncify) and needs a
   PIC JVM.
4. **For a library without source: C.** Translate the shipped arm64 `.so` at build time
   (`nativelib/c/`), and link it like A. It is correct on both libraries, and 1.5–4.7× slower than A
   for the library's own code. Next steps, in this order:
   - fix the per-call overhead (250 ns) and keep the hot `State` fields in locals: that is most of
     C's loss on float code;
   - run the conformance test on every library an app ships, as a build step, and fail the build on a
     difference;
   - grow the imports as apps need them, generically through `call_host`;
   - add translated libraries to WjASM's own module loader, with A's libraries, once there is one.
   - **Keep C apart from the Java compiler** (the user's decision, 2026-12-19): the AOT/JIT compiler
     compiles bytecode to wasm directly, with no arm64 step, so the translation layer shares no code
     with it. Its loader may borrow the design (table slots in shared memory, re-instantiation on
     restore), not the code.
5. **B: do not keep it as a fallback inside WjASM.**
   - It brings a GPL kernel and 5 MB of download.
   - Float code runs 26× slower than A's wasm.
   - Every call pays a crossing between two machines.
   - Native pointers (bitmaps, windows, GL, Skia objects) can't cross at all, and those are what
     graphics libraries pass around.
   - Bionic needs a fix in kwemu before Android binaries run at all.

6. **Check first whether the library loads at all on a host JVM.** androidx graphics-path loads its
   `.so` only when `java.vm.name` is "dalvik". On WjASM it takes a Kotlin path and needs no native
   library. Other AndroidX libraries may have the same fallback.

## Files

As of the split (above), before option C moved to sowasm (see the top). What moved to motu is in its `packages/android-browser/native-libs/`; the graphics-path spike is in
git history.

- **`nativelib/unkernel/`:**
  - `bench.mjs`: boot, run, the `exec` round trip, snapshot and restore;
  - `pingpong.c` and `pingpong.mjs`: the shared-memory crossing.
- **`nativelib/jvm/link.sh`:** relinks `java.wasm`, with the loader of translated libraries and any extensions, from
  `build/wasm`'s objects (or `INPUTS`) into `build/nativelib/jvm-NAME` and `out/nl-NAME`.
- **`nativelib/c/`, option C:**
  - `fetch-toolchain.sh`, `build-elfconv.sh`: elfconv at 8bfe808 with `elfconv.patch` applied, its LLVM
    16 environment (no Docker; `jammy.sh` runs commands in it with bubblewrap), and `tools/rebias`;
  - `fetch-qemu.sh`: QEMU's arm64 user mode, the second oracle, from Ubuntu's archive, without root;
  - `lift.sh in.so PREFIX LINK [ENTRY]`, with `rebase.py`, `funcs.py`, `eh.py` and `tools/rebias.cpp`: a `.so`
    to `PREFIX.lib.bc`; `eh.py` finds the places where an exception or `longjmp` can resume a function;
  - `translate.py`: libraries to stamped, cached modules (or to objects, `--objects`), behind the build gate;
  - `module.sh`, `stamp.py`: one translated library to a module, stamped with the `.so` it was made from, its ELF image
    as the bytes that differ from the `.so`, and a cold module tied to its main module;
  - `rt/`:
    - `ecv_rt.cpp`: the loader, linking, thunks, JNI, dispatch and the extension point;
    - `ecv.h`;
    - `bionic_libc.inc`, `bionic_posix.inc`: bionic's libc over Emscripten's;
    - `abi_arm64.h`, generated by `abi/layout.py header`;
    - `sockets.js` (link with `--js-library`): `socketpair`, which Emscripten lacks;
    - `gles.inc`: EGL and OpenGL ES 2 over WebGL 2;
    - `modules.inc`, `modules.js` (link with `--js-library`), `exports.txt`, `jvm.inc`: libraries loaded while the
      program runs, and coverage;
    - `ecv_interp.inc`: the interpreter for what the lifter does not translate; `interp_check.cpp` lists the words it
      does not know either;
    - `fibers.inc`, `fibers.js`: changes of stack (with `stack.py`); `shared_files.inc`;
    - `jit.inc`: option 3's spike, arm64 translated to wasm while the program runs (`-DECV_JIT`);
  - `tools/`:
    - `split.cpp`: a large translated library in parts, for the compiler;
    - `pieces.cpp`: the same, and hot and cold modules from a profile;
    - `coverage.py`, `wasm_funcs.py`: what ran, and how large a module's functions are;
  - `test/`:
    - `run.sh`: the C++ test as arm64, x86_64, wasm, modules, pieces, the JIT and through `translate.py`;
    - `jit.sh`, `jit/`: the JIT's test library and runner (`JIT_PROBE`, `JIT_SCAN`);
    - `real.sh`: a library on both sides (`real*.cpp`, `real.h`, `sqlciphertest.cpp`);
    - `jni.sh`, `jni/`: modules in the JVM;
    - `stack.sh`; `gl/run.sh`: `gles.inc` against the host's driver;
    - `fuzzdecode.py`: random instruction words for the lifter;
  - `conform/`: the instruction conformance test (`gen.py`, `run.c`, `build.sh`, `oracle.mjs`,
    `diff.py`), `jit.sh`, the same tests run by the JIT against QEMU, and `isa.py`, a library with every instruction form.
- **`probes/nativelib/src/nativelib/`:**
  - `LoadLibs.java`: loads the libraries it is given with `System.loadLibrary`;
  - `CxxTest.java`: runs the C++ and exception test;
  - `JniTest.java`: drives `test/jni.sh`.
- **`build/nativelib/results/`:** raw output of the early runs.

# Results: an Android app's arm64 `.so` inside WjASM — build from source (A) or translate at run time (B)

The brief is `docs/native-libs-spike.md`. **Answer: A, by default and almost always. B is not worth
keeping as a fallback for libraries inside WjASM.** A library with no source belongs on motu's server
renderer, as already decided for whole apps on 2026-12-17.

- **Machine:** Intel i7-9750H, 14 GB RAM, Linux 7.0, Node 24.18.0 (`--experimental-wasm-jspi` for
  unkernel, which asks for Node 24.20 or later), emsdk 7.0.1, NDK 28.2.13676358.
- **Date and base:** 2026-12-19, commit 0adb53a, with the working tree's uncommitted changes.
- **Method:** pinned to cores 6–11, medians of 5 runs unless a row says otherwise.
- **Load:** the load average ran from 2.9 to 17.7 during the runs, because another session was taking
  WjASM snapshots and running motu. Read the timings to about ±20%; the ratios are far larger than that.
- **Browser:** none. All timings are under Node; Chrome was not run.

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

Integer and SHA-256 code does better under kwemu's JIT than float code: 4× slower than wasm instead of
26×. kwemu runs floating point and AdvSIMD floats through its interpreter, even inside compiled blocks
(its README says so).

### Fixed costs

| | A static (built into `java.wasm`) | B (unkernel 0.3.0) |
| :-- | :-- | :-- |
| **Download** | +8,273 bytes on `java.wasm` (40,490,480 → 40,498,753) for graphics-path. Both libraries as one side module: 8,067 bytes (4.2 KB gzipped). | `unkernel.wasm` 13.3 MB (5.0 MB gzipped), plus about 0.5 MB of JS gzipped, plus a bionic user space in the guest (the static test harness alone is 2.1 MB, 0.9 MB gzipped), plus the arm64 `.so` |
| **Startup** | `System.loadLibrary`: 28 ms on first call (class lookup plus `RegisterNatives` through the interpreter) | kernel boot 296 ms, copying the harness and library into the guest 48 ms, loading the library 0.6 ms |
| **Memory** | the library's own | a second wasm memory: 256 MiB worked; 64 MiB failed only because the test allocator maps 64 MiB at a time |
| **Snapshot** | nothing to add. A library loaded and a native path built before `Snap.take()` work after restore, with the same checksums (`SnapGPath`: a 17.7 MB snapshot; restore resumed 19 threads in 812 ms). | a separate snapshot of the guest: 20.4 MB encoded for a 256 MiB guest, taken in 35 ms, restored in 78 ms. A guest process on pipes (`exec`, `spawn` with `pty: false`) ends at a restore; only pty sessions survive, so a bridge process must be built around that. |
| **Rebuild** | relinking `java.wasm`: 307–385 s | none |
| **One crossing, Java ↔ library** | none: a direct wasm call (the JNI costs above) | shared-memory ping-pong 0.18 µs median, 0.48 µs p90. That needs a guest CPU spinning on its own core: kernel in a worker, 2 CPUs, and in a browser a cross-origin isolated page. `exec()` round trip: 1.8 ms. |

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
- **SQLCipher:** not built for either path. Its import list (192 libc and liblog imports, pthreads,
  sockets, `dlopen`, OpenSSL 3.0.14 inside) sizes the work above.
- **PSDK's `librgss_runtime.so`:** not attempted. It needs EGL, GLESv3, OpenSLES and libandroid, which
  rules out B (native pointers everywhere).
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
4. **B: do not keep it as a fallback inside WjASM.**
   - It brings a GPL kernel and 5 MB of download.
   - Float code runs 26× slower than A's wasm.
   - Every call pays a crossing between two machines.
   - Native pointers (bitmaps, windows, GL, Skia objects) can't cross at all, and those are what
     graphics libraries pass around.
   - Bionic needs a fix in kwemu before Android binaries run at all.

   A library with no source should keep going to motu's server renderer, as for whole apps.
5. **Check first whether the library loads at all on a host JVM.** androidx graphics-path loads its
   `.so` only when `java.vm.name` is "dalvik". On WjASM it takes a Kotlin path and needs no native
   library. Other AndroidX libraries may have the same fallback.

## Files

- **`nativelib/gpath/fetch.sh`:** graphics-path's sources at 794e380 (Apache-2.0), into
  `build/nativelib/gpath-src`.
- **`nativelib/compat/android/api-level.h`:** a stand-in for bionic's header.
- **`nativelib/harness/`:**
  - `harness.c`: the loader, the fake `JNIEnv` and the workloads;
  - `untagged_malloc.c`: the allocator workaround for unkernel;
  - `build.sh`: builds all the variants.
- **`nativelib/unkernel/`:**
  - `bench.mjs`: boot, run, the `exec` round trip, snapshot and restore;
  - `pingpong.c` and `pingpong.mjs`: the shared-memory crossing.
- **`nativelib/jvm/`:**
  - `gpath_onload.c`: the built-in library shim and the synthetic path;
  - `link.sh`: relinks `java.wasm` from `build/wasm`'s objects into `build/nativelib/jvm-<variant>`
    and `out/nl-<variant>`.
- **`probes/nativelib/src/`:** `nativelib/GPathProbe.java` (the Java probe), `SnapGPath.java`, and
  stand-in classes for androidx and `android.graphics.Path`.
- **`build/nativelib/results/`:** raw output of every run.

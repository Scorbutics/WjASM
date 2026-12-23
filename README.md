# WjASM: run Java in WebAssembly, a real OpenJDK with a JIT

WjASM is OpenJDK in WebAssembly that starts from a snapshot: a warm JVM, saved and restored, threads and
all, in Node or the browser, with a JIT that compiles Java bytecode to wasm as it runs. It runs the full
JDK, not a subset: reflection, class loading, threads, `java.nio`, the class library as OpenJDK ships it.

**See it run:** [an Android app (Jetpack Compose, through Robolectric) in a browser
tab](https://motu.bulgarelli.dev/Scorbutics/motu/latest/wasm), restored from a snapshot and drawn
live. [motu](https://github.com/Scorbutics/motu) holds everything Android; WjASM is only the JVM.

What it does that the [related projects](#related-projects) do not, together:
- **HotSpot itself** (OpenJDK 27, its Zero interpreter), so Java behaves as on a desktop JVM;
- **snapshots**: a JVM that has started, loaded its classes and compiled its hot code is saved and
  restored in seconds, in another process or another browser;
- **a JIT to wasm**: hot methods become wasm modules at run time, with no per-app build step;
- **faster than CheerpJ** on the same Android screens, and first drawn up to 7 times sooner (below).

It is much slower than a native JVM: about 16 times the time of OpenJDK's full JIT once warm, 4 times in a
first run ([below](#how-fast-it-is)).

- **Base:** [browser-jvm](https://github.com/uhvesta/browser-jvm), which is OpenJDK 27's Zero
  interpreter built with Emscripten.
- **Snapshots:** Asyncify parks every thread, then linear memory and the JS-side state are saved.
- **JIT** ([docs/jit.md](docs/jit.md)): a method run 4,000 times is compiled to a wasm module and
  instantiated next to `java.wasm`, sharing its memory and table. The compiled code is part of the
  snapshot. It is the default tier, and needs no per-app list.
- **AOT compiler** ([AOT.md](AOT.md)): Java methods compiled to C++ ahead of time, after Shark's design.
  It came first; with the JIT on it is kept off (`-Daot.off=true`).
- **Extensions:** a platform's own natives are linked in from outside (`SHIMS`, `EXTRA_LINK`) or
  loaded as wasm modules of their own (`-sMAIN_MODULE`, `dlopen`), snapshots included, and what runs
  on it drives it through plugins of the Node runner and of the page (below).

## How fast it is

### Against native OpenJDK (2026-12-23)

The same plain Java on WjASM, JIT on, and on a stock OpenJDK 27 on the same machine: how many times longer
WjASM takes (geometric means; every answer is OpenJDK's).

| WjASM's time, against | OpenJDK, full JIT (C2) | its light compiler only (C1) | its interpreter (`-Xint`) |
| :-- | --: | --: | --: |
| 16 programs, warm | **15.9x** | 6.9x | 0.43x |
| 16 programs, first run | **4.2x** | 5.6x | 2.7x |
| 43 single operations, warm | 6.1x | 2.6x | 0.24x |
| 43 single operations, first run | 3.3x | 3.7x | 3.5x |

Warm, so once compiled, WjASM is over twice as fast as OpenJDK interpreting, and far from its best compiler.
Program by program, against the full JIT:

| Program | OpenJDK | WjASM | | Program | OpenJDK | WjASM | |
| :-- | --: | --: | --: | :-- | --: | --: | --: |
| gzip (its work is in C) | 1.33 ms | 2.18 ms | 1.6x | collections | 0.80 ms | 14.9 ms | 19x |
| garbage | 0.48 ms | 2.79 ms | 5.9x | JSON | 0.44 ms | 8.41 ms | 19x |
| n-queens | 4 µs | 30 µs | 7.5x | serialization | 0.92 ms | 17.5 ms | 19x |
| threads | 1.53 ms | 13.1 ms | 8.6x | text formatting | 0.20 ms | 5.01 ms | 25x |
| matrix multiplication | 0.16 ms | 1.46 ms | 9.4x | regex | 0.52 ms | 13.8 ms | 27x |
| streams | 0.33 ms | 4.05 ms | 12x | XML | 0.34 ms | 11.7 ms | 34x |
| big integers | 40 µs | 0.50 ms | 13x | SHA-256 | 44 µs | 3.68 ms | 85x |
| javac | 52 ms | 728 ms | 14x | proxies | 5 µs | 0.52 ms | 103x |

- **As fast as native:** arithmetic, volatile fields, loops over numbers (0.9 to 1.2x), and copying arrays,
  bit counting, atomic increments (1.4 to 2.9x).
- **Slowest:** what C2 removes altogether by compiling across calls (proxies, iterators, lambdas, a caught
  exception), and SHA-256, which it does with the processor's own instructions; wasm has none for it.
- **How:** `node bench/run.js <site> --host c2,c1 --rounds 3 --seconds 3` (medians), a cloud machine shared
  with others (4 threads of a Xeon at 2.1 GHz), Node 24.24; the interpreter from one round of 1 s. Noise is 2 to 23%
  a program, once warm. With 10 s instead of 3, OpenJDK gains 5% at most on 15 programs; javac takes it 28 ms, so
  its gap is wider than the table's. [bench/README.md](bench/README.md) has more.

### On a phone (2026-12-22)

On a Galaxy S21 (Snapdragon 888), in Chrome 159, the JIT of 2026-12-22 takes 53% less time than the one before it
on the 16 programs once warm (two runs: 52.8, 52.5), and 25% less in a first run; every answer is right.
Native OpenJDK was not run there.

### Against CheerpJ (2026-12-23)

Android screens, in Chrome on a laptop. WjASM was measured on 2026-12-23, CheerpJ on 2026-12-19.

| | WjASM | CheerpJ |
| :-- | --: | --: |
| Draw, second pass (people list) | 4.3 ms | 9.7 ms |
| Recompose (people list) | 7.0 ms | 19.4 ms |
| Steady draw (people list) | 3.2 ms | 8.7 ms |
| Draw, second pass (expense form) | 4.4 ms | 11.4 ms |
| Recompose (expense form) | 7.1 ms | 21.8 ms |
| Steady draw (expense form) | 3.1 ms | 8.7 ms |
| First frame, first visit, localhost | 4.1 s | 30.8 s |
| First frame, first visit, 100 Mbps / 20 ms | 12.8 s | 37.2 s |
| First frame, first visit, 25 Mbps / 40 ms | 38.4 s | 76.7 s |
| First-visit download (brotli) | 96.7 MB | 93.5 MB |

- **Ours:** WjASM at `0135e58` (the JIT of 2026-12-22, AOT off), Chrome 158 on an i7-9750H pinned to cores
  6–11, load 1–4. Frames are medians of 5 runs, a fresh browser each, people and expense alternating
  (motu's `wjasm/bench/chrome-bench.js`); first visits are medians of 3 (`startup-bench.js`), measured
  later that day, with Android's natives linked again (below); that changes no frame time.
- **CheerpJ:** the figures measured on 2026-12-19 on the same machine and Chrome, with the same scripts
  and screens ([AOT.md](AOT.md), step 6). They were not measured again.
- **Since 2026-12-21**, draws take 31 to 40% less time and recompositions 26 to 27% less. The JIT is not the
  only change: motu's renderer changed too, and Android's natives are now a wasm module of their own. On
  localhost the first frame comes later than it did, 4.1 s against 3.6; on the slower connections, 1.2 and
  2.0 s sooner. That module cost more at first (4.4 s): it exported all of its 14,443 names, which each of
  the snapshot's 15 threads resolved in JS. It exports 365 now (motu's `wjasm/link/side.sh`). What is left is likely
  the threads' workers: with a snapshot in one file, as here, they start once it is downloaded; with
  one in parts, as motu's lagoons have, they can start earlier.
- **The snapshot** holds the people list, mounted, and Android's natives: 281 MB, 66 MB with brotli.
- Frames are drawn on the CPU here, as on CheerpJ's page. motu's lagoon draws on the GPU when it can
  ([docs/gl.md](docs/gl.md)).

Earlier figures, from the AOT tier to the decision, are in [SPIKE.md](SPIKE.md) (phases 0–5) and
[AOT.md](AOT.md) (the compiler, the fence fix that matched CheerpJ, startup, the snapshot shrink).

## Related projects

Running the JVM, or Java, on the web has been done many ways; pick the one that fits.

| Project | What it is | Compared with WjASM |
| :-- | :-- | :-- |
| [browser-jvm](https://github.com/uhvesta/browser-jvm) | OpenJDK's Zero interpreter built with Emscripten | WjASM's base: WjASM adds the snapshots, the JIT, plugins, and the fixes it needed |
| [CheerpJ](https://cheerpj.com/) | A JVM for the browser by Leaning Technologies, with its own JIT | Commercial and closed source; WjASM is open and is HotSpot itself. Measured against it below |
| [TeaVM](https://teavm.org/) | Ahead-of-time compiler from bytecode to JavaScript and wasm | Compiles one application ahead of time, with a class library of its own; WjASM runs bytecode as it is, on OpenJDK's library |
| [GraalVM Web Image](https://www.graalvm.org/) | Native Image compiling a closed-world Java application to wasm | Same trade as TeaVM: small and fast, but closed-world; WjASM loads classes at run time |
| [JWebAssembly](https://github.com/i-net-software/JWebAssembly), [Bytecoder](https://github.com/mirkosertic/Bytecoder) | Ahead-of-time compilers from bytecode to wasm | As above |
| [DoppioJVM](https://github.com/plasma-umass/doppio) | A JVM interpreter written in TypeScript | Interprets in JavaScript; WjASM is HotSpot compiled to wasm |

Building on WjASM rather than starting over: a host drives it through a plugin of the Node runner or
of the page (below), with no fork; fixes that are not about snapshots or the JIT belong upstream in
browser-jvm.

## Layout

| Path | What |
| :-- | :-- |
| `build.sh`, `package.sh` | Build the JDK for wasm, and package a site: `java.js`, `java.wasm`, `jdk.bundle.gz`, `SHA256SUMS` |
| `snap/` | The snapshot runtime (C, JS); `jvm-node.js` (Node) and `web/` (the page and its server); `integrity.js` |
| `aot/` | The compiler (`compiler/AotCompiler.java`), the HotSpot patch (`hotspot-aot.patch`), `install-gen.sh`, `compress-site.js`, `tools/` |
| `jit/` | The JIT tier (`docs/jit.md`): bytecode to wasm at run time, its HotSpot side (`hotspot/`, put in by `install-hotspot.sh`, which `build.sh`'s link then needs), tests (`test/`) |
| `nativelib/` | arm64 `.so` libraries, translated to wasm by [sowasm](https://github.com/Scorbutics/sowasm) (`sowasm/`, a submodule: private for now, needed only here): `jvm/link.sh` links a JVM that loads them, `jvm/test-jni.sh` tests it (`docs/native-libs-results.md`) |
| `probes/` | Small Java programs used by the phases |

`deps/`, `build/`, `browser-jvm/` and `out/` are fetched or generated, and not committed.

## Setting up a machine

Copy `local.env.example` to `local.env` (not committed), and set `PLAYWRIGHT` if Playwright is not
installed here. `tools/env.js` reads it, for the Node scripts and the shell ones (`node tools/env.js <key>`).
The host directories mounted into the JVM are this repository, `~/.gradle` and `~/.m2`, unless
`JVM_MOUNTS` names others.

The JDK build trees (`build/host`, `build/wasm`) hold the absolute path they were configured in. After
moving a checkout, run `./build.sh host` and `./build.sh configure` again before the next HotSpot build.
Running needs neither: the sites in `out/` and the host JDK image are self-contained.

## Android, in motu

WjASM is only the JVM. Everything Android lives in motu
([`packages/android-browser`](https://github.com/Scorbutics/motu/tree/main/packages/android-browser)):
AOSP's graphics natives (`aosp-wasm/`, built with `--jvm` for this JVM) and, in `wjasm/`, Robolectric with
motu's renderer (`robo/`), the links that make those natives a module `java.wasm` loads (`link/`), the staging of a
lagoon's build (`stage-web.js`) and the app benches (`bench/`). Its README says how to take a lagoon's
snapshot and publish it.

They reach this JVM through two extension points of `build.sh`:

- `SHIMS="a.c b.c"`: C files built into the JVM as its own natives are (compiled, and scanned for JNI
  names: a `JNI_OnLoad_<name>` there makes `<name>` a library built into the program);
- `EXTRA_LINK=FILE`: one entry a line, in order: objects and archives (`*.o`, `*.a`) linked in, anything
  else a link option; `#` starts a comment.

With `-sMAIN_MODULE=2` among those options, `java.wasm` can `dlopen` a module built with
`-sSIDE_MODULE=1` (and, built on its own, `-sASYNCIFY=1 "-sASYNCIFY_IMPORTS=env.*"`, so it can park in
a snapshot). A snapshot keeps the modules loaded: a restore instantiates them again from memory, and the
page compiles them before the restored program starts. `snap/test-dylink/run.sh` is the smallest case.

And what runs on it drives it through two plugins:

- Node, `JVM_PLUGIN=<module>` (`snap/jvm-node.js`): `(api) => hooks`, with `api.push(text)` (standard
  input), `snapshot()`, `resume()`, `exit(code)`; hooks `stdin` (live standard input), `preRun(FS)`,
  `line(text)` (each line printed), `start()` (the program started, or the snapshot was restored).
- Page, `&plugin=<url>` (`snap/web/snap-web.js`): an ES module, `export default (api) => hooks`, with
  `api.push(text)`, `api.Module`, `line`, `status`, `mark`, `finish`; hooks `stdin`, `progress(step,
  info)`, `preRun(FS)` (its devices), `hide(text)`, `line(text)`, `restored()`, `fetched(bytes)`, `finish(code, error)`.
  `snap/web/serve.js` serves a plugin kept elsewhere: `SERVE_ALSO=/prefix=dir,…`.

## License

WjASM's own code is MIT. The parts from OpenJDK (GPL-2.0-only), AOSP and Robolectric (Apache-2.0)
keep their licenses, and a built `java.wasm` is GPL-2.0-only as a whole. See
[LICENSES.md](LICENSES.md), including why native libraries under other licenses are modules of their own.

# WjASM

OpenJDK in WebAssembly that starts from a snapshot: a warm JVM, saved and restored, threads and all, in
Node or the browser. It is built to run Android UI code (Robolectric, Jetpack Compose) in a page, as
the in-browser renderer of [motu](https://github.com/Scorbutics/motu).

- **Base:** [browser-jvm](https://github.com/uhvesta/browser-jvm), which is OpenJDK 27's Zero
  interpreter built with Emscripten.
- **Snapshots:** Asyncify parks every thread, then linear memory and the JS-side state are saved.
- **AOT compiler:** Java methods are compiled to C++ ahead of time, after Shark's design, with an
  app-independent hot list.
- **Native graphics:** AOSP's own natives are compiled to wasm.

## Where it stands (2026-12-19)

| | WjASM | CheerpJ |
| :-- | --: | --: |
| Draw, steady state (people list, Chrome 158) | 7.2 ms | 8.1 ms |
| Recompose (people list, Chrome 158) | 10.9 ms | 17.1 ms |
| First frame, first visit, localhost | 6.7 s | 30.8 s |
| First frame, first visit, 100 Mbps | 15.9 s | 37.2 s |
| First-visit download (brotli) | about 92 MB | 93.5 MB |

- Frame times are medians of 5 runs, and startup times medians of 3.
- The two startup rows were measured with the earlier 430 MB snapshot (110 MB to download). The
  snapshot is now 250 MB, 60 MB compressed.
- The hot list carries over to a screen it was never profiled on.
- Machine, method and every intermediate result are in the two documents below.

- [SPIKE.md](SPIKE.md): phases 0–5, from building the base to the decision.
- [AOT.md](AOT.md): the compiler, the fence fix that matched CheerpJ, and the follow-ups (step 6:
  restore integrity, a second screen, startup, the snapshot shrink).

## Layout

| Path | What |
| :-- | :-- |
| `build.sh`, `package.sh` | Build the JDK for wasm, and package a site: `java.js`, `java.wasm`, `jdk.bundle.gz`, `SHA256SUMS` |
| `snap/` | The snapshot runtime (C, JS); `jvm-node.js` (Node) and `web/` (the page and its server); `integrity.js` |
| `aot/` | The compiler (`compiler/AotCompiler.java`), the HotSpot patch (`hotspot-aot.patch`), `install-gen.sh`, the hot list (`lists/`), benches, `tools/` |
| `aosp/` | AOSP's graphics natives compiled to wasm |
| `robo/` | Running Robolectric with motu's renderer: `run-node.sh`, the scripts (`*.nrp`), the direct-call patches |
| `probes/` | Small Java programs used by the phases |

`deps/`, `build/`, `browser-jvm/` and `out/` are fetched or generated, and not committed.

## Still tied to motu

Kept from the spike, to be removed:
- the default app is motu's `examples/android-hello` (`APP=`);
- the host directories mounted into the JVM (`JVM_MOUNTS`);
- Playwright is loaded from motu's `node_modules`;
- `robo/direct-patches` copies motu's MIT-licensed Robolectric patches (`packages/android-browser`).

## License

Not chosen yet. The HotSpot changes derive from OpenJDK (GPL-2.0 with the Classpath Exception), and a
modified `java.wasm` is distributed with its source.

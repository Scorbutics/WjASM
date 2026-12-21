# WjASM

OpenJDK in WebAssembly that starts from a snapshot: a warm JVM, saved and restored, threads and all, in
Node or the browser. It was built to run Android UI code (Robolectric, Jetpack Compose) in a page, as
the in-browser renderer of [motu](https://github.com/Scorbutics/motu), which holds everything Android.

- **Base:** [browser-jvm](https://github.com/uhvesta/browser-jvm), which is OpenJDK 27's Zero
  interpreter built with Emscripten.
- **Snapshots:** Asyncify parks every thread, then linear memory and the JS-side state are saved.
- **AOT compiler:** Java methods are compiled to C++ ahead of time, after Shark's design, with an
  app-independent hot list.
- **Extensions:** a platform's own natives are linked in from outside (`SHIMS`, `EXTRA_LINK`): motu
  links AOSP's graphics this way.

## Where it stands (2026-12-19)

| | WjASM | CheerpJ |
| :-- | --: | --: |
| Draw, steady state (people list, Chrome 158, quiet machine) | 7.2 ms | 8.1 ms |
| Recompose (people list, Chrome 158, quiet machine) | 10.9 ms | 17.1 ms |
| First frame, first visit, localhost | 5.4 s | 30.8 s |
| First frame, first visit, 100 Mbps | 13.3 s | 37.2 s |
| First frame, first visit, 25 Mbps | 39.0 s | 76.7 s |
| First-visit download (brotli) | 91.9 MB | 93.5 MB |

- Frame times are medians of 5 runs, and startup times medians of 3.
- The snapshot is 250 MB, 60 MB compressed.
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
| `aot/` | The compiler (`compiler/AotCompiler.java`), the HotSpot patch (`hotspot-aot.patch`), `install-gen.sh`, `compress-site.js`, `tools/` |
| `jit/` | The JIT tier (`docs/jit.md`): bytecode to wasm at run time, its HotSpot side (`hotspot/`, put in by `install-hotspot.sh`, which `build.sh`'s link then needs), tests (`test/`) |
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
motu's renderer (`robo/`), the link that puts those natives into `java.wasm` (`link/`), the staging of a
lagoon's build (`stage-web.js`) and the app benches (`bench/`). Its README says how to take a lagoon's
snapshot and publish it.

They reach this JVM through two extension points of `build.sh`:

- `SHIMS="a.c b.c"`: C files built into the JVM as its own natives are (compiled, and scanned for JNI
  names: a `JNI_OnLoad_<name>` there makes `<name>` a library built into the program);
- `EXTRA_LINK=FILE`: one entry a line, in order: objects and archives (`*.o`, `*.a`) linked in, anything
  else a link option; `#` starts a comment.

And what runs on it drives it through two plugins:

- Node, `JVM_PLUGIN=<module>` (`snap/jvm-node.js`): `(api) => hooks`, with `api.push(text)` (standard
  input), `snapshot()`, `resume()`, `exit(code)`; hooks `stdin` (live standard input), `preRun(FS)`,
  `line(text)` (each line printed), `start()` (the program started, or the snapshot was restored).
- Page, `&plugin=<url>` (`snap/web/snap-web.js`): an ES module, `export default (api) => hooks`, with
  `api.push(text)`, `api.Module`, `line`, `status`, `mark`, `finish`; hooks `stdin`, `progress(step,
  info)`, `preRun(FS)` (its devices), `hide(text)`, `line(text)`, `restored()`, `finish(code, error)`.
  `snap/web/serve.js` serves a plugin kept elsewhere: `SERVE_ALSO=/prefix=dir,…`.

## License

WjASM's own code is MIT. The parts from OpenJDK (GPL-2.0-only), AOSP and Robolectric (Apache-2.0)
keep their licenses, and a built `java.wasm` is GPL-2.0-only as a whole. See
[LICENSES.md](LICENSES.md), including the open point about native graphics.

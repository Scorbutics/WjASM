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
| `aot/` | The compiler (`compiler/AotCompiler.java`), the HotSpot patch (`hotspot-aot.patch`), `install-gen.sh`, the hot list (`lists/`), benches, `tools/` |
| `jit/` | The JIT tier (`docs/jit.md`): bytecode to wasm at run time, its HotSpot side (`hotspot/`, put in by `install-hotspot.sh`, which `build.sh`'s link then needs), tests (`test/`) |
| `aosp/` | AOSP's graphics natives compiled to wasm |
| `robo/` | Running Robolectric with motu's renderer: `run-node.sh`, the scripts (`*.nrp`), the direct-call patches |
| `probes/` | Small Java programs used by the phases |

`deps/`, `build/`, `browser-jvm/` and `out/` are fetched or generated, and not committed.

## Setting up a machine

Copy `local.env.example` to `local.env` (not committed). Set:
- `APP`: an Android app with motu's unit-test classpath (`motu/android/build/classpath.txt`);
- `PLAYWRIGHT`, if Playwright is not installed here.

Everything else has a default:
- `tools/env.js` serves the Node scripts, and `env.sh` the shell scripts;
- the host directories mounted into the JVM are this repository, the app's repository, `~/.gradle`,
  `~/.m2`, and the directory of any classpath entry outside those.

`robo/direct-patches` holds copies of motu's Robolectric patches (`packages/android-browser`, MIT).

The JDK build trees (`build/host`, `build/wasm`) hold the absolute path they were configured in. After
moving a checkout, run `./build.sh host` and `./build.sh configure` again before the next HotSpot build.
Running needs neither: the sites in `out/` and the host JDK image are self-contained.

## In a motu lagoon

`snap/web/index.html?mode=restore&…&bridge` answers a lagoon the way motu's in-browser renderer does
(`@motujs/native-islands`, FrameSocket). Point the lagoon at it with `VITE_MOTU_NATIVE_URL` at build
time, or with `window.__MOTU_NATIVE_URL__`.

In Chrome the page isolates itself (`Document-Isolation-Policy`), so its threads get
SharedArrayBuffer inside a lagoon that is not cross-origin isolated. Other browsers need the lagoon
page itself to send COOP and COEP.

A lagoon wants a snapshot warmed on what the lagoon itself asks: its app screen sends
`launch fresh`, which a snapshot that only mounted one island answers cold (18 s in Chrome).
`robo/warm-lagoon.nrp` is android-hello's lagoon recorded (launch, then People, Balances and Add
expense, each with Back), ending in `!snapshot`. With it, launch takes 6.8 s and the first People tap
3.2 s, down from 17.9 s and 6.9 s, on a loaded machine. Every screen then renders as on a phone.

That recording never scrolls, and launches the app once. `robo/warm-gestures.js` adds what any page does
(drags up and down, a fling, a second fresh launch over the running app) to any recorded tour, so those
classes are loaded and their code compiled in the snapshot. On a laptop, the first drag's first picture
goes from about 780 to about 50 ms; the page is ready 0.2 s later.

```sh
# the tour with gestures; take the snapshot (about 2.5 min), compress it, then pack the host files a replay reads
node robo/warm-gestures.js robo/warm-lagoon.nrp > build/warm-lagoon-gestures.nrp
DIRECT=1 NATIVE=1 bash robo/run-node.sh snapshot out/snap-q build/warm-lagoon-gestures.nrp $PWD/out/aot/snaps/direct-snap-q-lagoon.snap
node aot/compress-site.js out/aot/snaps/direct-snap-q-lagoon.snap
grep -v '^!snapshot' robo/warm-lagoon.nrp > out/aot/lagoon-replay.nrp; echo '{"type":"shutdown","seq":156}' >> out/aot/lagoon-replay.nrp
JVM_READS=$PWD/out/aot/lagoon-reads.json DIRECT=1 NATIVE=1 bash robo/run-node.sh restore out/snap-q out/aot/lagoon-replay.nrp $PWD/out/aot/snaps/direct-snap-q-lagoon.snap
node robo/pack-reads.js out/aot/lagoon-reads.json out/aot/snaps/direct-snap-q-lagoon.snap out/aot/direct-snap-q-lagoon.files

# serve it, and build the lagoon against it (from the app's motu folder)
node snap/web/serve.js &
VITE_MOTU_NATIVE_URL='http://127.0.0.1:8870/snap/web/index.html?mode=restore&site=../../out/snap-q&snap=../../out/aot/snaps/direct-snap-q-lagoon.snap&files=../../out/aot/direct-snap-q-lagoon.files&bridge' \
  motu lagoon serve --port 8851 --no-renderer
```

The snapshot is 363 MB stored and 64 MB with brotli; the People-only snapshot is 250 MB and 60 MB.
To publish it with the lagoon, stage it as one directory and hand that to motu. This needs motu's
`native-web-tree/1` support (branch `feat/native-web-tree`).

```sh
node tools/stage-web.js out/web-lagoon out/aot/snaps/direct-snap-q-lagoon.snap out/aot/direct-snap-q-lagoon.files
motu lagoon publish --remote <host> --native-web /path/to/WjASM/out/web-lagoon   # from the app's motu folder
```

The staged directory holds:
- the page, the runtime, the snapshot and its pack, at the paths the page uses;
- `host.json`, which answers ahead what the page asked `/host-mounts` and `/host-stat/` for;
- `motu-web.json`, which tells motu which page is the renderer, which files go brotli-compressed, and
  which page needs its own isolation.

android-hello's lagoon sends 96 MB to the host this way. Published, it launches in 7 s and navigates
like the local one.

`host.json` and the snapshot name host paths of the machine that took it: the mounts and the
classpath directories.

Take the lagoon's snapshot with `PAGE=1` (with `DIRECT=1 NATIVE=1`; build `robo/build-page.sh` first).
It runs motu's page transport, as CheerpJ's page does: frames leave the JVM raw through
`/dev/motu-frames`, and the page encodes the PNGs with the browser's own encoder. The stdio transport
encodes, hashes and base64s every frame in Java and prints it on stdout: about 350 ms a frame. Page
transport: 40–80 ms (22 ms in the renderer).

The staged build links every host file the snapshot may read under `host/`. The page reads a 4 KB
page its pack lacks from there by byte range, for a tap on something the replay never touched.

A motu page that says so (`motuNrpBitmaps`, motu's FrameSocket once the page is ready) gets each
picture as an `ImageBitmap` moved to it beside the answer, not as a PNG: nothing to encode here and
decode there. A page that does not say so keeps getting PNGs.

On the GPU (docs/gl.md), a page that also says `motuNrpPictures` gets a tick's answer as soon as the
JVM has made the frame (`frame: "follows"`), and its picture after it, alone, once the render thread
has drawn it (`{ motuNrpPicture: { seq, width, height }, motuNrpBitmap }`, in order). The page sends
the next request meanwhile: the JVM's thread makes frame N+1 while the render thread draws frame N.

A release or state answer took 0.9 s, most of it motu's renderer reading the app's composition
through Compose's tooling tree (`asTree()`), which parses every group's source information on every
request. It now names the groups it needs and parses each call site once: 0.1 s, same answers
(`robo/lagoon-session.nrp` replayed in Node, motu branch `feat/native-web-tree`).

### A site compiled for one app (a stopgap)

Superseded by the JIT (`docs/jit.md`, site `out/snap-jit`): code compiled while the snapshot's tour
runs, kept in the snapshot, one `java.wasm` for every app. The lagoon runs on it. What follows is kept
for comparison:

The base hot list holds what every app runs: the JDK, Robolectric, Compose and motu's renderer. An
app's own methods run interpreted unless its session is profiled into the list.
`aot/app-site.sh` does that from the two recordings a lagoon has anyway: the tour its snapshot is
taken on, and a session recorded from its page.

```sh
aot/app-site.sh hello robo/warm-lagoon.nrp robo/lagoon-session.nrp   # -> out/snap-hello
```

It profiles both on the base site, keeps the methods covering 95% (`SHARE`) of the session's
interpreted work beyond the tour, appends them to the base list, compiles them and builds the site.
The build rewrites `deps/jdksrc`'s `cpu/zero`, which other builds share, so it refuses to start
while one runs.

## License

WjASM's own code is MIT. The parts from OpenJDK (GPL-2.0-only), AOSP and Robolectric (Apache-2.0)
keep their licenses, and a built `java.wasm` is GPL-2.0-only as a whole. See
[LICENSES.md](LICENSES.md), including the open point about native graphics.

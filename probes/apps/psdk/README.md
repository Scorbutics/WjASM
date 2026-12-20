# PSDK, as a sample app

The translation layer (`nativelib/`) knows no app and no language runtime. This folder holds what is about one app, PSDK: a
game engine (`librgss_runtime.so`, 27 MB) with Ruby 3.0.7, OpenSSL and zlib inside. It is a large, real test for the layer,
and never a reason for a special case in it.

- `engine-node.sh librgss_runtime.so`: the engine alone, translated, under Node (`enginetest.cpp`). The first run takes about
  half an hour and 9 GB; later ones only relink. `nativelib/c/test/run.sh` must have run before.
- `engine-jvm.sh [SITE] [-v]`: the engine inside `java.wasm`, started from Java as the app does (`src/nativelib/EngineProbe.java`).
  First `nativelib/c/translate_app.py APK build/nativelib/c/app-psdk`, then `nativelib/jvm/link.sh app build/nativelib/c/app-psdk`.
- `surface.sh classes|snapshot|chrome [COUNT]|speed [FRAMES]`: the engine drawing on the app's own `SurfaceView`, with the app's published
  classes, in motu's renderer inside `java.wasm` (`surface/Engine.kt`, `surface/drawing.rb`). `GL_TRACE=1` logs its WebGL calls.
- `src/nativelib/KdfProbe.java`: `libepsakdf.so` from Java.
- `src/com/`: stand-ins for the app's classes whose native methods the libraries export.

## Results (2026-12-20)

**All 4 libraries of the release APK translate**, none refused: 15 minutes, 20 of the engine's Java functions bound. Relinking
`java.wasm` with them takes 13 minutes (166 MB, not compressed).

**The engine alone** (`engine-node.sh`): 46 checks against known answers, all right.

- OpenSSL 1.1.1m (SHA-2, SHA-3, MD5, PBKDF2, AES-256-GCM against published vectors) and zlib;
- Ruby: big integers, floats, UTF-8, regular expressions, exceptions, garbage collection, 200,000 strings, a stack overflow
  caught, threads;
- Ruby's fibers, 13 checks: values both ways, `Enumerator#next`, exceptions out of a fiber, 500 at once, 20,000 with half left
  suspended, in threads, a stack overflow inside one, a loop like PSDK's map events (`024 Interpreter_1.rb`). A `resume`
  takes 14 µs in Node, and each suspended fiber 256 KB of ours besides Ruby's own stack;
- the engine's own start-up, 7 checks.

**Inside `java.wasm`** (`engine-jvm.sh`, Node): the library loads in 0.2 s, its Ruby files are unpacked in 1.6 s, the first
script takes 3.9 s (Ruby starts) and later ones 20 to 120 ms. Fibers, threads, files, `LiteRGSS` and a script that raises are
right.

**Drawing, in Chrome** (`surface.sh chrome`): the engine draws four coloured quadrants and a moving bar on the `SurfaceView`
of a Compose screen, at 720x400. The first 10 to 15 live frames are black, while Ruby starts; all 136 after them are right.

- **Torn frames, in motu:** with motu as it is, 8 of 386 drawn frames showed the older frame above a point and the newer one
  below. Its `SurfaceLayers.draw` records a bitmap that `take` may fill again before the frame is rastered. With a copy of that
  class that never reuses a bitmap still in use (in motu since `8892bbd`): 0 of 386. The figures here are with it.
- **Memory:** flat at 1.2 GB over 15,000 frames without a rate limit. After the renderer's `shutdown` it fills up: motu does
  not remove the views then, so the engine is not told and goes on drawing.
- **Time per frame** (`surface.sh speed`, no limit of 60 a second, 5,400 frames, three runs on a quiet machine): 11.8, 11.4 and
  10.9 ms on average, so 60 frames a second fit, with about 5 ms to spare for a game's own work. That is with WjASM at
  `67c6c45` (its JIT calling compiled code directly); one run on the build before gave 12.5 ms.
- **The stalls of 2 s every 4.3 s are gone** with hwui's wait in 64 bits (before: 16.6 and 17.3 ms on average, 9 to 10 ms in
  between; see "Drawing on an app's `SurfaceView`" in `docs/native-libs-results.md`). Each run still has one frame of 0.55 to
  0.6 s, about 60 s after the page started in all three: a timer of 60 s somewhere, not found yet. The next longest is under 90 ms.

**With its libraries as modules** (`translate_app.py --modules`; `LIBS=DIR/lib surface.sh …`, on the `java.wasm` that is the same for
every app, `out/nl-loader`; see "Libraries loaded while the program runs" in `docs/native-libs-results.md`):

- 132 of 150 live frames right, the first 18 black, none wrong.
- 9.4, 9.7 and 9.6 ms a frame on average (three runs, as above), against 11.8, 11.4 and 10.9 ms linked into `java.wasm`. Likely
  because Asyncify no longer rewrites the engine's code; not measured apart.
- No long frame 60 s after the start; the longest after the first 60 is under 200 ms. The collections logged meanwhile are short ones, 8 to 15 ms.
- From the translation cache (all four libraries at the same link address, each module stamped with its `.so`): 131 right, 19
  black, none wrong. The APK's first translation took 2,145 s, the second 1 s.
- 1.3 GB of memory, 0.1 more: each module's bytes stay, for threads that come to it later.
- The engine's module is 91 MB, from a 27 MB library, and takes 12 minutes to build.

**Not tested:** sound (the layer has no OpenSL ES), touch, a real game, the app's own screens.

**Open risk:** Ruby may free a texture from whichever thread collects garbage; a second thread using the WebGL context stops
the program with a message.

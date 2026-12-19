# PSDK, as a sample app

The translation layer (`nativelib/`) knows no app and no language runtime. This folder holds what is about one app, PSDK: a
game engine (`librgss_runtime.so`, 27 MB) with Ruby 3.0.7, OpenSSL and zlib inside. It is a large, real test for the layer,
and never a reason for a special case in it.

- `engine-node.sh librgss_runtime.so`: the engine alone, translated, under Node (`enginetest.cpp`). The first run takes about
  half an hour and 9 GB; later ones only relink. `nativelib/c/test/run.sh` must have run before.
- `engine-jvm.sh [SITE] [-v]`: the engine inside `java.wasm`, started from Java as the app does (`src/nativelib/EngineProbe.java`).
  First `nativelib/c/translate_app.py APK build/nativelib/c/app-psdk`, then `nativelib/jvm/link.sh app build/nativelib/c/app-psdk`.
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

**Not tested:** the engine drawing or playing sound (the layer has no OpenSL ES), Android's real classes, a browser, the app.

**Open risk:** Ruby may free a texture from whichever thread collects garbage; a second thread using the WebGL context stops
the program with a message.

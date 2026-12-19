# Licenses

WjASM's own code is under the **MIT License** ([LICENSE](LICENSE)). It was chosen as the most open
license that still combines with OpenJDK: HotSpot is GPL-2.0-only, and MIT code may be linked into a
GPL-2.0 program. Apache-2.0, for instance, may not be linked into a GPL-2.0-only program.

The parts below come from other projects and keep their own licenses. A file or directory not listed is
MIT.

| Path | License | Origin |
| :-- | :-- | :-- |
| `aot/hotspot-aot.patch` (including the new `cpu/zero/aot_zero.hpp` and `aot_zero.cpp` it adds) | GPL-2.0-only ([text](LICENSES/GPL-2.0-only-OpenJDK.txt)) | Changes to OpenJDK's HotSpot, which is GPL-2.0-only. The files it adds are part of HotSpot once applied, so they take the same license. |
| `aot/hotspot-orig/` | GPL-2.0-only | Unmodified OpenJDK files, kept to diff against |
| `aosp/backport/`, `aosp/patches/` | Apache-2.0 ([text](LICENSES/Apache-2.0.txt)) | Android Open Source Project sources, backported or patched |
| `robo/direct-patches/org/robolectric/internal/bytecode/SandboxClassLoader.java`, `robo/patches/org/robolectric/` | Apache-2.0 | Modified copies of Robolectric 4.18.1 classes |

Fetched, not committed:
- `deps/jdksrc`: OpenJDK, GPL-2.0-only. Its class library files carry the Classpath Exception, which
  [the same text](LICENSES/GPL-2.0-only-OpenJDK.txt) states.
- `browser-jvm/`: GPL-2.0.
- AOSP, Robolectric, Skia and the other libraries `aosp/` builds: each under its own license.

## What a site you ship is under

A built site (`out/<site>`) is distributed software. Each file keeps the license of what it is made of:

- **`java.wasm` and `java.js`:** HotSpot with the patch, browser-jvm's port, and WjASM's runtime, so
  **GPL-2.0-only as a whole.** Whoever ships it must offer the corresponding source: this repository
  at the commit built, the OpenJDK tag, and browser-jvm's commit.
- **`jdk.bundle.gz`:** OpenJDK's class library, GPL-2.0 with the Classpath Exception. It does not
  extend to the Java code that runs on it (the app, Robolectric).
- **A snapshot:** a memory image of all of the above plus the app. Treat it as containing each of them.

**Open point, to settle before publishing a site that has native graphics (`AOSP_LIBS`):** such a
`java.wasm` statically links AOSP's natives (Apache-2.0, with Skia under BSD) into HotSpot
(GPL-2.0-only). The FSF considers Apache-2.0 incompatible with GPL-2.0-only. On a normal JVM these
natives would be a separate shared library loaded through JNI. Two candidate fixes:

- load them as a separate wasm module (Emscripten dynamic linking), the shape the native-library
  spike ([docs/native-libs-spike.md](docs/native-libs-spike.md)) is measuring anyway;
- get a legal opinion that the JNI boundary keeps them separate even when linked into one binary.

A site without native graphics has no Apache-2.0 code in `java.wasm`.

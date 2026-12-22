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

Fetched, not committed:
- `deps/jdksrc`: OpenJDK, GPL-2.0-only. Its class library files carry the Classpath Exception, which
  [the same text](LICENSES/GPL-2.0-only-OpenJDK.txt) states.
- `browser-jvm/`: GPL-2.0.

## What a site you ship is under

A built site (`out/<site>`) is distributed software. Each file keeps the license of what it is made of:

- **`java.wasm` and `java.js`:** HotSpot with the patch, browser-jvm's port, and WjASM's runtime, so
  **GPL-2.0-only as a whole.** Whoever ships it must offer the corresponding source: this repository
  at the commit built, the OpenJDK tag, and browser-jvm's commit.
- **`jdk.bundle.gz`:** OpenJDK's class library, GPL-2.0 with the Classpath Exception. It does not
  extend to the Java code that runs on it (the app, Robolectric).
- **A snapshot:** a memory image of all of the above plus the app. Treat it as containing each of them.

**Native libraries under other licenses: a module of their own.** A JVM loads a JNI library as a
separate shared library, and a program built with `-sMAIN_MODULE` does the same here: the library is
its own wasm module (Emscripten's `SIDE_MODULE`), opened with `dlopen` at run time. Motu's Android
natives (AOSP, Apache-2.0, with Skia under BSD) ship that way: `libandroid_runtime.so` next to
`java.wasm` (motu's `packages/android-browser/wjasm/link`, `ANDROID_SO`), in its own files with its own
licenses. That keeps them out of the GPL-2.0-only binary as a desktop JVM keeps a JNI library out
of `libjvm.so`; it is the same shape, not a legal opinion.

- **A snapshot** of such a program holds both in its memory image, as a core dump of a desktop JVM
  holds `libjvm.so` and its JNI libraries. Its parts keep their own licenses.
- **Linking them into `java.wasm` instead** is still possible (`EXTRA_LINK`, motu's link without
  `ANDROID_SO`). It puts Apache-2.0 code inside one GPL-2.0-only binary, which the FSF considers
  incompatible: do not publish such a site without a legal opinion that the JNI boundary is enough.

A site without native graphics has no Apache-2.0 code in `java.wasm`.

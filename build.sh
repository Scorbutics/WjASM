#!/usr/bin/env bash
# Driver: runs browser-jvm's port/build.sh by hand (no Bazel), with the deps
# fetched into deps/ (checksums as pinned in browser-jvm's MODULE.bazel).
#   build.sh host | configure | make <targets>
#   SNAP=1 build.sh make static-jdk-image   links the snapshot runtime too
set -euo pipefail
S="$(cd "$(dirname "$0")" && pwd)"
source "$HOME/emsdk/emsdk_env.sh" >/dev/null 2>&1
# Host clang links with lld: emsdk's lld, linked as ld.lld (none installed).
export PATH="$S/deps/hostbin:$PATH"
export JDKSRC="$S/deps/jdksrc" BOOTJDK="$S/deps/jdk-27.0.1.1+4"
export HOSTBUILDDIR="$S/build/host" BUILDDIR="$S/build/wasm"
export EMSDK_BIN="$HOME/emsdk/upstream" LIBFFI="$S/deps/libffi-wasm"
export EMSDK_PYTHON="$(command -v python3)" BUILD_CC=clang BUILD_CXX=clang++

# browser-jvm's link settings (port/build.sh's default), unchanged.
BASE_LDFLAGS="-O2 -sPROXY_TO_PTHREAD -sEXIT_RUNTIME=1 -sMODULARIZE=1 -sEXPORT_NAME=createJava -sENVIRONMENT=web,worker,node -sFORCE_FILESYSTEM=1 -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=256MB -sMAXIMUM_MEMORY=4GB -sSTACK_SIZE=8MB -sDEFAULT_PTHREAD_STACK_SIZE=2MB -sPTHREAD_POOL_SIZE=8 -lnodefs.js"
RUNTIME_METHODS="FS,ENV,NODEFS,wasmMemory,stringToNewUTF8"
SHIM="$S/browser-jvm/port/shim"
if [[ "${SNAP:-0}" == 1 ]]; then
  # The snapshot runtime, as shims: compiled and scanned for JNI names like
  # browser-jvm's own.
  cp "$S/snap/snap.c" "$S/snap/snap_jni.c" "$S/snap/snap.h" "$S/snap/net.c" "$SHIM/"
  python3 "$S/snap/gen_ffi.py" "$SHIM/snap_ffi.c"
  cp "$S/deps/libffi-wasm/include/ffi.h" "$S/deps/libffi-wasm/include/ffitarget.h" "$S/browser-jvm/port/include/"
  export JVM_PORT_LDFLAGS="$BASE_LDFLAGS ${SNAP_EXTRA_LDFLAGS:-} -sASYNCIFY=1 -sASYNCIFY_IMPORTS=snap_unwind -Wl,--wrap=emscripten_futex_wait -Wl,--wrap=ffi_call --js-library $S/snap/snap.js -sALLOW_TABLE_GROWTH --js-library $S/jit/jit_install.js $S/build/jit/bytecode_jit.o $S/build/jit/jit_module.o -sEXPORTED_RUNTIME_METHODS=$RUNTIME_METHODS,snapRestoreRuntime,snapResumeThreads,snapContinue,snapRequest,snapCounts,snapFfiLast,wasmTable"
else
  rm -f "$SHIM/net.c" "$SHIM/snap.c" "$SHIM/snap_jni.c" "$SHIM/snap.h" "$SHIM/snap_ffi.c" "$S/browser-jvm/port/include/ffi.h" "$S/browser-jvm/port/include/ffitarget.h"
  export JVM_PORT_LDFLAGS="$BASE_LDFLAGS -sEXPORTED_RUNTIME_METHODS=$RUNTIME_METHODS"
fi
# AOSP_LIBS=<dir> (with SNAP=1): Robolectric's native runtime, built by aosp/build.py into <dir>/lib,
# linked into java.wasm; snap/android_onload.c makes it the built-in library "android_runtime".
if [[ -n "${AOSP_LIBS:-}" ]]; then
  cp "$S/snap/android_onload.c" "$SHIM/"
  OTHER=$(ls "$AOSP_LIBS"/lib/*.a | grep -v '/libandroid_runtime\.a$' | tr '\n' ' ')
  # AOSP_GL=<dir>: the live surface on the GPU (aosp/gl/SkiaWebGLPipeline.cpp, WebGL2 on an OffscreenCanvas
  # of hwui's render thread): Skia with its Ganesh GL backend, built by `aosp/build.py --gl` into <dir>,
  # in place of the CPU-only one, and the pipeline compiled with hwui's own flags. Evidence frames stay
  # on the CPU raster either way (only the renderer the page arms takes the pipeline).
  if [[ -n "${AOSP_GL:-}" ]]; then
    HWUI_FLAGS=$(awk '/^build .*\/libhwui\/.*renderthread\/CanvasContext.cpp.o: cc/{getline; sub(/^  flags = /,""); print; exit}' "$AOSP_LIBS/build.ninja")
    eval "em++ $HWUI_FLAGS -DSK_GANESH -DSK_GL -c $S/aosp/gl/SkiaWebGLPipeline.cpp -o $AOSP_GL/motu_webgl.o"
    OTHER="$(echo "$OTHER" | tr ' ' '\n' | grep -v '/libskia\.a$' | tr '\n' ' ') $AOSP_GL/lib/libskia.a $AOSP_GL/motu_webgl.o"
    export JVM_PORT_LDFLAGS="$JVM_PORT_LDFLAGS -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 ${AOSP_GL_LDFLAGS:-}" # AOSP_GL_LDFLAGS: more, e.g. -sFULL_ES2=1 (native-libs)
    # Skia's GPU backend out of Asyncify (snap/asyncify-remove.txt): only the render thread runs it, and
    # an hwui whose render thread parks only while idle (aosp/patches: host RenderThread.cpp) never
    # parks inside it. An hwui built before that keeps it instrumented.
    # (grep -c reads it all: with pipefail, grep -q closing the pipe early fails the test on SIGPIPE.)
    if [[ "${SNAP:-0}" == 1 && $("$(dirname "$(command -v emcc)")/../bin/llvm-nm" "$AOSP_LIBS/lib/libhwui.a" 2>/dev/null | grep -c " snap_park_only_idle$") -gt 0 ]]; then
      export JVM_PORT_LDFLAGS="$JVM_PORT_LDFLAGS -sASYNCIFY_REMOVE=@$S/snap/asyncify-remove.txt"
    fi
  fi
  export JVM_PORT_LDFLAGS="$JVM_PORT_LDFLAGS -fexceptions -Wl,--whole-archive $AOSP_LIBS/lib/libandroid_runtime.a -Wl,--no-whole-archive -Wl,--start-group $OTHER -Wl,--end-group"
else
  rm -f "$SHIM/android_onload.c"
fi
exec bash "$S/browser-jvm/port/build.sh" "$@"

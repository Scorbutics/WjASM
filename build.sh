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
  export JVM_PORT_LDFLAGS="$BASE_LDFLAGS ${SNAP_EXTRA_LDFLAGS:-} -sASYNCIFY=1 -sASYNCIFY_IMPORTS=snap_unwind -Wl,--wrap=emscripten_futex_wait -Wl,--wrap=ffi_call --js-library $S/snap/snap.js --js-library $S/snap/exit.js -sALLOW_TABLE_GROWTH --js-library $S/jit/jit_install.js $S/build/jit/bytecode_jit.o $S/build/jit/jit_module.o $S/build/jit/jit_leaf.o -sEXPORTED_RUNTIME_METHODS=$RUNTIME_METHODS,snapRestoreRuntime,snapResumeThreads,snapContinue,snapRequest,snapCounts,snapFfiLast,wasmTable"
else
  rm -f "$SHIM/net.c" "$SHIM/snap.c" "$SHIM/snap_jni.c" "$SHIM/snap.h" "$SHIM/snap_ffi.c" "$S/browser-jvm/port/include/ffi.h" "$S/browser-jvm/port/include/ffitarget.h"
  export JVM_PORT_LDFLAGS="$BASE_LDFLAGS -sEXPORTED_RUNTIME_METHODS=$RUNTIME_METHODS"
fi
# Extensions from outside this tree (a platform's own libraries; WjASM is only the JVM):
#   SHIMS="a.c b.c"   C files built into the JVM as its own natives are (compiled, scanned for JNI names:
#                     a JNI_OnLoad_<name> there makes <name> a library built into the program)
#   EXTRA_LINK=FILE   one entry a line, in order: objects and archives (*.o, *.a) linked in, anything else a
#                     link option (-Wl,--whole-archive before an archive applies to it); # starts a comment
for f in $(cat "$SHIM/.extra-shims" 2>/dev/null); do rm -f "$SHIM/$f"; done
: > "$SHIM/.extra-shims"
for f in ${SHIMS:-}; do cp "$f" "$SHIM/"; basename "$f" >> "$SHIM/.extra-shims"; done
if [[ -n "${EXTRA_LINK:-}" ]]; then
  while IFS= read -r e || [[ -n $e ]]; do
    e="${e%%#*}"; e="${e#"${e%%[![:space:]]*}"}"; e="${e%"${e##*[![:space:]]}"}"
    [[ -n $e ]] && JVM_PORT_LDFLAGS="$JVM_PORT_LDFLAGS $e"
  done < "$EXTRA_LINK"
  export JVM_PORT_LDFLAGS
fi
# Dynamic linking (EXTRA_LINK with -sMAIN_MODULE: a JNI library as a separate wasm module): the table of
# the JDK's built-in natives keeps answering dlopen(NULL), and Emscripten's dlopen the rest (snap/dlfcn_dylink.py).
DLFCN_MODE=static
if [[ " ${JVM_PORT_LDFLAGS:-} " == *" -sMAIN_MODULE"* ]]; then
  DLFCN_MODE=dylink
  export WJASM_PYTHON="$EMSDK_PYTHON" EMSDK_PYTHON="$S/snap/dlfcn-python.sh"
  # Its modules compiled before a restored page starts (snap.js snapPrecompileDsos).
  export JVM_PORT_LDFLAGS="${JVM_PORT_LDFLAGS/snapRestoreRuntime,/snapRestoreRuntime,snapPrecompileDsos,snapDlsyncAsync,snapSymbol,}"
fi
DLFCN="$BUILDDIR/support/static-native/launcher/emscripten/static_dlfcn"
if [[ "$(cat "$DLFCN.mode" 2>/dev/null || echo static)" != "$DLFCN_MODE" ]]; then rm -f "$DLFCN.c" "$DLFCN.o"; fi
if [[ -d "$(dirname "$DLFCN")" ]]; then echo "$DLFCN_MODE" > "$DLFCN.mode"; fi
exec bash "$S/browser-jvm/port/build.sh" "$@"

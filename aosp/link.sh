#!/usr/bin/env bash
# Link AOSP's host libandroid_runtime (built by build.py + ninja) with motu's JNI bridge into one
# ES module + wasm that the page loads under CheerpJ. Needs emsdk (`source ~/emsdk/emsdk_env.sh`).
#
#   aosp-wasm/link.sh <build dir> <out dir>    e.g. build/wasm-native build/native-out (stage.mjs copies it)
#   MOTU_GL=build/wasm-native-gl aosp-wasm/link.sh …   the live surface on WebGL2 (see gl/)
#
# JSPI: every JNI native is entered through WebAssembly.promising (the bridge wraps table entries),
# and every JNIEnv call that runs Java code is a suspending import (EM_ASYNC_JS in motu_jni.c).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
B="$(cd "$1" && pwd)"
OUT="$2"
mkdir -p "$OUT"
AOSP="${AOSP:-$(cd "$HERE/../build/aosp" && pwd)}"

emcc -c -O2 -Wall -I "$AOSP/libnativehelper/include_jni" "$HERE/jni/motu_jni.c" -o "$B/motu_jni.o"

# MOTU_GL=<the --gl build dir>: the live surface draws with Skia's Ganesh GL on WebGL2
# (gl/SkiaWebGLPipeline.cpp, compiled with hwui's own flags plus Ganesh), against that build's Skia.
GL_OBJ=()
GL_FLAGS=()
SKIA_GL=""
if [ -n "${MOTU_GL:-}" ]; then
  G="$(cd "$MOTU_GL" && pwd)"
  SKIA_GL="$G/lib/libskia.a"
  FLAGS=$(awk '/^build .*\/libhwui\/.*renderthread\/CanvasContext.cpp.o: cc/{getline; sub(/^  flags = /,""); print; exit}' "$B/build.ninja")
  eval "em++ $FLAGS -DSK_GANESH -DSK_GL -c $HERE/gl/SkiaWebGLPipeline.cpp -o $B/motu_webgl.o"
  GL_OBJ=("$B/motu_webgl.o")
  GL_FLAGS=(-sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2)
fi

# Only the archives this build.ninja produces: a lib/*.a left by an earlier source tree must never link.
LIBS=()
for a in "$B"/lib/*.a; do
  [ "$(basename "$a")" = libandroid_runtime.a ] && continue
  [ -n "$SKIA_GL" ] && [ "$(basename "$a")" = libskia.a ] && { LIBS+=("$SKIA_GL"); continue; }
  grep -q "^build $a:" "$B/build.ninja" || { echo "skipping stale $(basename "$a")"; continue; }
  LIBS+=("$a")
done

em++ -O2 -g0 -fwasm-exceptions -sSUPPORT_LONGJMP=wasm --emit-symbol-map ${MOTU_LINK_FLAGS:-} \
  -sJSPI -sJSPI_EXPORTS=motu_jni_onload \
  -sMODULARIZE -sEXPORT_ES6 -sENVIRONMENT=web \
  -sALLOW_MEMORY_GROWTH -sINITIAL_MEMORY=128MB -sSTACK_SIZE=8MB \
  -sFORCE_FILESYSTEM \
  -sERROR_ON_UNDEFINED_SYMBOLS=0 ${GL_FLAGS[@]+"${GL_FLAGS[@]}"} \
  -sEXPORTED_FUNCTIONS=_motu_jni_onload,_motu_jni_env,_motu_jni_vm,_malloc,_free${MOTU_GL:+,_motu_webgl_arm} \
  -sEXPORTED_RUNTIME_METHODS=HEAPU8,HEAP8,HEAP16,HEAPU16,HEAP32,HEAPU32,HEAPF32,HEAPF64,HEAP64,wasmTable,FS \
  -Wl,--error-limit=0 \
  "$B/motu_jni.o" ${GL_OBJ[@]+"${GL_OBJ[@]}"} \
  -Wl,--whole-archive "$B/lib/libandroid_runtime.a" -Wl,--no-whole-archive \
  -Wl,--start-group "${LIBS[@]}" -Wl,--end-group \
  -o "$OUT/motu_native.mjs" 2>&1 | tee "$B/link.log" | grep -v "^warning: undefined symbol" | head -40 || true

[ -f "$OUT/motu_native.wasm" ] || { echo "link failed (see $B/link.log)"; exit 1; }
cp "$HERE/jni/motu_jni.mjs" "$OUT/motu_jni.mjs"
# Which natives can never reach a suspending import, so the bridge may call them without JSPI.
node "$HERE/sync-natives.mjs" "$OUT/motu_native.wasm" "$OUT/motu_native.sync.json" \
  "$(dirname "$(command -v emcc)")/../bin/wasm-dis" "$OUT/motu_native.mjs.symbols"
echo "undefined: $(grep -c 'undefined symbol' "$B/link.log" || true)"
ls -la "$OUT"/motu_native.*

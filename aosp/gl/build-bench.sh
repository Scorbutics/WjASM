#!/usr/bin/env bash
# Build the Skia-on-WebGL2 bench (step 1 of android-lagoon-webgl-surface.md) against the --gl Skia:
#   python3 -I aosp-wasm/build.py build/aosp build/wasm-native-gl --gl && ninja -C build/wasm-native-gl
#   aosp-wasm/gl/build-bench.sh            -> build/skia-gl-bench/{index.html, bench.mjs, bench.wasm}
# Skia's dependencies (png, jpeg, freetype, …) come from the CPU build's archives (build/wasm-native).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
B="$(cd "$HERE/../../build" && pwd)"
OUT="$B/skia-gl-bench"
mkdir -p "$OUT"
JAR=$(find ~/.m2 -name 'android-all-instrumented-15-*.jar' | head -1)

# The ripple's SkSL, as the framework the renderer runs declares it (RippleShader.SHADER).
javap -constants -p -cp "$JAR" android.graphics.drawable.RippleShader | grep 'String SHADER = ' \
  | sed 's/.*String SHADER = //; s/;$//' | { read -r lit; printf '// generated from android-all RippleShader.SHADER\nstatic const char* kRippleSkSL = %s;\n' "$lit"; } > "$OUT/ripple_sksl.h"

# libskia's own compile flags (include dirs, defines) from the --gl ninja file.
FLAGS=$(awk '/^build .*libskia\/external\/skia\/src\/core\/SkCanvas.cpp.o: cc/{getline; sub(/^  flags = /,""); print; exit}' "$B/wasm-native-gl/build.ninja")
eval "em++ $FLAGS -I$OUT -c $HERE/skia_gl_bench.cpp -o $OUT/skia_gl_bench.o"

DEPS=()
for a in "$B"/wasm-native/lib/*.a; do
  case "$(basename "$a")" in libskia.a|libandroid_runtime.a|libhwui.a) continue;; esac
  DEPS+=("$a")
done
em++ -O2 -g0 -fwasm-exceptions -sSUPPORT_LONGJMP=wasm \
  -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 \
  -sMODULARIZE -sEXPORT_ES6 -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH -sINITIAL_MEMORY=64MB -sSTACK_SIZE=4MB \
  -sEXPORTED_FUNCTIONS=_motu_skia_gl_bench -sEXPORTED_RUNTIME_METHODS=UTF8ToString,ccall \
  "$OUT/skia_gl_bench.o" -Wl,--start-group "$B/wasm-native-gl/lib/libskia.a" "${DEPS[@]}" -Wl,--end-group \
  -o "$OUT/bench.mjs"
cp "$HERE/index.html" "$OUT/index.html"
ls -la "$OUT"/bench.*

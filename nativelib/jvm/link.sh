#!/usr/bin/env bash
# Path A, statically: relinks java.wasm from build/wasm's objects (read only; its own java.wasm is not
# touched) into build/nativelib/jvm-<variant>, with graphics-path built from source as library "gpath".
#   nativelib/jvm/link.sh gpath     java.wasm + graphics-path (the A build)
#   nativelib/jvm/link.sh control   the same relink without it (the size and speed baseline)
#   nativelib/jvm/link.sh c         the shipped arm64 .so translated (option C, nativelib/c)
#   nativelib/jvm/link.sh app DIR [obj...]   an app's libraries as nativelib/c/translate_app.py left them in DIR
#   nativelib/jvm/link.sh loader [obj...]    for any app: its translated libraries are loaded while it runs (nativelib/c/rt/jvm.inc)
# Then a site: out/nl-<variant> (java.js, java.wasm, and build/wasm's jdk.bundle.gz from out/snap-q).
set -euo pipefail
S="$(cd "$(dirname "$0")/../.." && pwd)"
V="$1"; OUT="$S/build/nativelib/jvm-$V"; SRC="$S/build/nativelib/gpath-src"
# INPUTS: a copy of what is linked (build/wasm, build/jit, jit, snap, deps at the same relative paths), to leave the checkout's alone.
I="${INPUTS:-$S}"
L="$I/build/wasm/support/static-native/launcher"
source "$HOME/emsdk/emsdk_env.sh" >/dev/null 2>&1
mkdir -p "$OUT"
INC="-I$I/build/wasm/images/static-jdk/include -I$I/build/wasm/images/static-jdk/include/linux"
EXTRA=(); LINK_EXTRA=()
if [[ "$V" == gpath ]]; then
  GP="-pthread -O2 -std=c++17 -fno-exceptions -fno-rtti -ffast-math -ffp-contract=fast -fvisibility=hidden \
      -DJNI_OnLoad=gpath_JNI_OnLoad -D__unused=__attribute__((unused)) -include stddef.h -I$S/nativelib/compat -I$SRC $INC"
  for f in Conic PathIterator pathway; do em++ $GP -c -o "$OUT/$f.o" "$SRC/$f.cpp"; done
  emcc -pthread -O2 $INC -c -o "$OUT/gpath_onload.o" "$S/nativelib/jvm/gpath_onload.c"
  EXTRA=("$OUT/Conic.o" "$OUT/PathIterator.o" "$OUT/pathway.o" "$OUT/gpath_onload.o")
fi
if [[ "$V" == app ]]; then
  # An app's arm64 libraries, translated by nativelib/c/translate_app.py into $2; more objects may follow
  # (a probe's own natives). The relink is named after $2's folder.
  APP="$(cd "$2" && pwd)"; shift 2
  V="app-$(basename "$APP")"; OUT="$S/build/nativelib/jvm-$V"; mkdir -p "$OUT"
  mapfile -t EXTRA < "$APP/objects.txt"
  EXTRA+=("$@")
  mapfile -t LINK_EXTRA < "$APP/link.txt"
fi
if [[ "$V" == c ]]; then
  # Option C: the shipped arm64 .so translated by nativelib/c/lift.sh (build/nativelib/c/work/gpath.lib.bc).
  CB="$S/build/nativelib/c"; CR="$S/nativelib/c/rt"
  python3 "$CR/gen_bridges.py" 4 "(Landroid/graphics/Path;IF)J" "(J)V" "(J)Z" "(J[FI)I" "(J)I" "([FI[FFF)I" > "$OUT/bridges.inc"
  emcc -pthread -O3 -Wno-override-module -c -o "$OUT/gpath-lib.o" "$CB/work/gpath.lib.bc"
  em++ -pthread -O2 -std=c++20 -mexception-handling $INC -I"$CR" -I"$CB/elfconv/backend/remill/include" -DECV_BRIDGES="\"$OUT/bridges.inc\"" \
    -Wno-deprecated-declarations -c -o "$OUT/ecv_rt.o" "$CR/ecv_rt.cpp"
  # The same flags as A's shim, so the synthetic path is the same.
  emcc -pthread -O2 $INC -I"$CR" -c -o "$OUT/gpath_c_onload.o" "$S/nativelib/c/jvm/gpath_c_onload.c"
  EXTRA=("$OUT/gpath-lib.o" "$OUT/ecv_rt.o" "$OUT/gpath_c_onload.o")
fi
if [[ "$V" == loader ]]; then
  shift; CR="$S/nativelib/c/rt"; SLOTS=${SLOTS:-262144}  # functions all the modules may have
  em++ -pthread -O2 -std=c++20 -mexception-handling $INC -I"$I/deps/libffi-wasm/include" -I"$CR" -I"$S/build/nativelib/c/elfconv/backend/remill/include" \
    -DECV_GLES -DECV_MODULES -DECV_JVM -DECV_TABLE_SLOTS=$SLOTS -Wno-deprecated-declarations -c -o "$OUT/ecv_rt.o" "$CR/ecv_rt.cpp"
  # ecv_rt.o has the first word on dlopen, dlsym and ffi_call: the program's own get other names.
  emcc -pthread -O2 -I"$I/deps/libffi-wasm/include" -D__wrap_ffi_call=ecv_next_ffi_call -c -o "$OUT/snap_ffi.o" "$I/browser-jvm/port/shim/snap_ffi.c"
  EXTRA=("$OUT/ecv_rt.o" "$@")
  LINK_EXTRA=(-sTABLE_BASE=$SLOTS -sPRINTF_LONG_DOUBLE=1 -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 -sFULL_ES2=1)
  for a in $(< "$CR/exports.txt"); do LINK_EXTRA+=("-Wl,--export=$a"); done
  for js in fibers sockets modules; do LINK_EXTRA+=(--js-library "$CR/$js.js"); done
fi
# The original link line, its paths moved to this checkout.
OLD=/mnt/dev/motu-wasm-jvm/spikes/wasm-jvm
read -r -a CMD < <(sed "s|$OLD|$S|g; s|$S/|$I/|g" "$L/BUILD_LAUNCHER_java_run_ld.cmdline")
LIBS=(); SHIMS=()
for a in "${CMD[@]}"; do
  [[ "$a" == */static/*.a ]] && LIBS+=("$a")
  [[ "$a" == */emscripten/shim/*.o ]] && SHIMS+=("$a")
done
# The dlsym table over every library and shim, plus graphics-path's onload object.
python3 "$S/browser-jvm/port/gen_dlfcn.py" "$OUT/static_dlfcn.c" "${LIBS[@]}" "${SHIMS[@]}" "${EXTRA[@]}"
NEXT=(); [[ "$V" != loader ]] || NEXT=(-Ddlopen=ecv_next_dlopen -Ddlsym=ecv_next_dlsym -Ddlclose=ecv_next_dlclose)
emcc -pthread -O2 "${NEXT[@]}" -c -o "$OUT/static_dlfcn.o" "$OUT/static_dlfcn.c"
NEW=()
for ((i = 0; i < ${#CMD[@]}; i++)); do
  a="${CMD[$i]}"
  if [[ "$a" == -o ]]; then NEW+=(-o "$OUT/java"); i=$((i + 1)); continue; fi
  if [[ "$a" == */emscripten/static_dlfcn.o ]]; then NEW+=("$OUT/static_dlfcn.o" "${EXTRA[@]}"); continue; fi
  if [[ "$V" == loader && "$a" == */shim/snap_ffi.o ]]; then a="$OUT/snap_ffi.o"; fi
  NEW+=("$a")
done
T0=$(date +%s)
"${NEW[@]}" "${LINK_EXTRA[@]}" 2> "$OUT/link.log"
echo "link: $(( $(date +%s) - T0 )) s"
SITE="$S/out/nl-$V"; mkdir -p "$SITE"
cp "$OUT/java" "$SITE/java.js"; cp "$OUT/java.wasm" "$SITE/java.wasm"; cp "$S/out/snap-q/jdk.bundle.gz" "$SITE/"
(cd "$SITE" && sha256sum java.js java.wasm jdk.bundle.gz > SHA256SUMS)
ls -la "$SITE"

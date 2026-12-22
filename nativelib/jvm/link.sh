#!/usr/bin/env bash
# java.wasm for any app whose arm64 libraries were translated by sowasm (its translate.py): it loads them while it runs
# (sowasm's rt/jvm.inc). Relinked from build/wasm's objects (read only; its own java.wasm is not touched).
#   nativelib/jvm/link.sh [obj...]    into build/nativelib/jvm-$NAME, then a site out/nl-$NAME (java.js, java.wasm, and
#                                      build/wasm's jdk.bundle.gz from out/snap-q). NAME: default loader.
# JIT=1: with sowasm's JIT (rt/jit.inc): a library with no module (lib<name>.so alone on java.library.path) is translated
#   while it runs, a function at its first call. JIT=all: every library, its module ignored. At run time, the system property
#   sowasm.jit (java -Dsowasm.jit=off|on|all, and ",trace" to log each function translated) or SOWASM_JIT changes that.
# EXTENSIONS: .inc files (space-separated) that answer more imports for translated libraries (rt/ecv_rt.cpp: ECV_EXTENSION),
#   a platform's own libraries kept out of this tree.
# The site also gets sowasm.provided: what the runtime answers for a library's imports. sowasm's tools/imports.py --provided
#   checks an app's libraries against it, so one that calls what is not there fails its build, not its page.
# EXTRA_LINK: a file, one entry a line: objects and archives (*.o, *.a) to link in, anything else a link option.
# ASYNCIFY_REMOVE: the file of functions Asyncify leaves alone, when the original link line's is no longer there (the platform
#   that made it keeps it).
# SOWASM: sowasm's checkout (default nativelib/sowasm, the submodule); SOWASM_BUILD: its build folder (default its build/),
#   where its lifter was built (remill's headers).
# INPUTS: a copy of what is linked (build/wasm, build/jit, jit, snap, deps at the same relative paths), to leave the checkout's alone.
set -euo pipefail
S="$(cd "$(dirname "$0")/../.." && pwd)"
V="${NAME:-loader}"; OUT="$S/build/nativelib/jvm-$V"
I="${INPUTS:-$S}"
L="$I/build/wasm/support/static-native/launcher"
source "$HOME/emsdk/emsdk_env.sh" >/dev/null 2>&1
mkdir -p "$OUT"
INC="-I$I/build/wasm/images/static-jdk/include -I$I/build/wasm/images/static-jdk/include/linux"
SW=$(cd "${SOWASM:-$S/nativelib/sowasm}" && pwd -P); SB=${SOWASM_BUILD:-$SW/build}
[[ -f $SW/rt/ecv_rt.cpp ]] || { echo "link.sh: no sowasm at $SW: git submodule update --init, or set SOWASM" >&2; exit 1; }
CR="$SW/rt"; SLOTS=${SLOTS:-262144}  # functions all the modules may have
# The JVM's dlfcn: a table of the libraries built in (static), or that table beside Emscripten's dynamic linker
# (dylink: java.wasm a MAIN_MODULE, libraries as wasm side modules), as its build/wasm left it.
DM="$L/emscripten/static_dlfcn.mode"; MODE=static; [[ -f $DM ]] && MODE=$(tr -d ' \n' < "$DM")
[[ $MODE == static || $MODE == dylink ]] || { echo "link.sh: dlfcn mode $MODE: neither static nor dylink" >&2; exit 1; }
WRAP=(); PIC=(); [[ $MODE == dylink ]] && WRAP=(-DECV_DLFCN_WRAP) PIC=(-fPIC)  # (a MAIN_MODULE's objects: position independent)
: > "$OUT/extensions.h"
for e in ${EXTENSIONS:-}; do printf '#include "%s"\n' "$(realpath "$e")" >> "$OUT/extensions.h"; done
em++ -pthread -O2 "${PIC[@]}" -std=c++20 -mexception-handling $INC -I"$I/deps/libffi-wasm/include" -I"$CR" -I"$SB/elfconv/backend/remill/include" \
  -DECV_GLES -DECV_MODULES -DECV_JVM ${JIT:+-DECV_JIT -DECV_JIT_DEFAULT=$([[ $JIT == all ]] && echo 2 || echo 1)} -DECV_TABLE_SLOTS=$SLOTS "${WRAP[@]}" -DECV_EXTENSIONS="\"$OUT/extensions.h\"" -Wno-deprecated-declarations \
  -c -o "$OUT/ecv_rt.o" "$CR/ecv_rt.cpp"
# What this runtime answers for a library's imports, from the same flags: the runtime built as a program that prints it
# (sowasm's -DECV_PROVIDED_MAIN). The site keeps it, for sowasm's tools/imports.py to check an app's libraries against.
em++ -pthread -O1 -std=c++20 -mexception-handling $INC -I"$I/deps/libffi-wasm/include" -I"$CR" -I"$SB/elfconv/backend/remill/include" \
  -DECV_GLES -DECV_MODULES -DECV_JVM ${JIT:+-DECV_JIT} -DECV_TABLE_SLOTS=$SLOTS -DECV_EXTENSIONS="\"$OUT/extensions.h\"" -DECV_PROVIDED_MAIN -w \
  -Wl,--wrap=emscripten_futex_wait -sASSERTIONS=0 -sERROR_ON_UNDEFINED_SYMBOLS=0 -sWARN_ON_UNDEFINED_SYMBOLS=0 -Wl,--unresolved-symbols=ignore-all -sEXIT_RUNTIME \
  -o "$OUT/provided.js" "$CR/ecv_rt.cpp"
node "$OUT/provided.js" > "$OUT/sowasm.provided"
# ecv_rt.o has the first word on dlopen, dlsym and ffi_call: the program's own get other names.
emcc -pthread -O2 "${PIC[@]}" -I"$I/deps/libffi-wasm/include" -D__wrap_ffi_call=ecv_next_ffi_call -c -o "$OUT/snap_ffi.o" "$I/browser-jvm/port/shim/snap_ffi.c"
# The snapshots' own, from this checkout's snap/: its futex wait wrapper hands each wait on to sowasm's ecv_futex_wait.
emcc -pthread -O2 "${PIC[@]}" -c -o "$OUT/snap.o" "$S/snap/snap.c"
EXTRA=("$OUT/ecv_rt.o" "$@")
# Every wait of the C library comes to sowasm (rt/errands.inc), through snap.c's wrapper when the JVM has one: a thread
# that owns a WebGL context does there the GL calls of the other threads whose contexts share it.
LINK_EXTRA=(-sTABLE_BASE=$SLOTS -sPRINTF_LONG_DOUBLE=1 -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 -sFULL_ES2=1 -Wl,--wrap=emscripten_futex_wait)
if [[ -n ${EXTRA_LINK:-} ]]; then
  while IFS= read -r e; do
    [[ -z $e || $e == \#* ]] && continue
    if [[ $e == *.o || $e == *.a ]]; then EXTRA+=("$e"); else LINK_EXTRA+=("$e"); fi
  done < "$EXTRA_LINK"
fi
for a in $(< "$CR/exports.txt"); do LINK_EXTRA+=("-Wl,--export=$a"); done
for js in fibers sockets modules; do LINK_EXTRA+=(--js-library "$CR/$js.js"); done
# The original link line, its paths moved to this checkout.
OLD=/mnt/dev/motu-wasm-jvm/spikes/wasm-jvm
read -r -a CMD < <(sed "s|$OLD|$S|g; s|$S/|$I/|g" "$L/BUILD_LAUNCHER_java_run_ld.cmdline")
for i in "${!CMD[@]}"; do
  [[ ${CMD[$i]} == -sASYNCIFY_REMOVE=@* ]] || continue
  [[ -n ${ASYNCIFY_REMOVE:-} ]] && CMD[$i]="-sASYNCIFY_REMOVE=@$ASYNCIFY_REMOVE"
  [[ -f ${CMD[$i]#-sASYNCIFY_REMOVE=@} ]] || { echo "link.sh: no ${CMD[$i]#-sASYNCIFY_REMOVE=@}: set ASYNCIFY_REMOVE" >&2; exit 1; }
done
LIBS=(); SHIMS=()
for a in "${CMD[@]}"; do
  [[ "$a" == */static/*.a ]] && LIBS+=("$a")
  [[ "$a" == */emscripten/shim/*.o ]] && SHIMS+=("$a")
done
# The dlsym table over every library and shim, and the objects added.
if [[ $MODE == dylink ]]; then  # dlopen and dlclose are Emscripten's: wrapped, not renamed
  python3 "$S/snap/dlfcn_dylink.py" "$S/browser-jvm/port/gen_dlfcn.py" "$OUT/static_dlfcn.c" "${LIBS[@]}" "${SHIMS[@]}" "${EXTRA[@]}"
  NEXT=(-Ddlsym=ecv_next_dlsym); LINK_EXTRA+=(-Wl,--wrap=dlopen,--wrap=dlclose --js-library "$CR/dlfcn-wrap.js")
else
  python3 "$S/browser-jvm/port/gen_dlfcn.py" "$OUT/static_dlfcn.c" "${LIBS[@]}" "${SHIMS[@]}" "${EXTRA[@]}"
  NEXT=(-Ddlopen=ecv_next_dlopen -Ddlsym=ecv_next_dlsym -Ddlclose=ecv_next_dlclose)
fi
emcc -pthread -O2 "${PIC[@]}" "${NEXT[@]}" -c -o "$OUT/static_dlfcn.o" "$OUT/static_dlfcn.c"
NEW=()
for ((i = 0; i < ${#CMD[@]}; i++)); do
  a="${CMD[$i]}"
  if [[ "$a" == -o ]]; then NEW+=(-o "$OUT/java"); i=$((i + 1)); continue; fi
  if [[ "$a" == */emscripten/static_dlfcn.o ]]; then NEW+=("$OUT/static_dlfcn.o" "${EXTRA[@]}"); continue; fi
  if [[ "$a" == */shim/snap_ffi.o ]]; then a="$OUT/snap_ffi.o"; fi
  if [[ "$a" == */shim/snap.o ]]; then a="$OUT/snap.o"; fi
  NEW+=("$a")
done
T0=$(date +%s)
"${NEW[@]}" "${LINK_EXTRA[@]}" 2> "$OUT/link.log"
echo "link: $(( $(date +%s) - T0 )) s"
SITE="$S/out/nl-$V"; mkdir -p "$SITE"
# The JDK's files: BUNDLE, or those of a site the same build/wasm made.
BUNDLE=${BUNDLE:-$(ls -t "$S"/out/snap-*/jdk.bundle.gz 2>/dev/null | head -n 1)}
[[ -f $BUNDLE ]] || { echo "link.sh: no jdk.bundle.gz in out/snap-*: set BUNDLE" >&2; exit 1; }
cp "$OUT/java" "$SITE/java.js"; node "$S/snap/patch-glue.js" "$SITE/java.js"  # (package.sh's fixes to the generated glue)
cp "$OUT/java.wasm" "$SITE/java.wasm"; cp "$BUNDLE" "$SITE/"; cp "$OUT/sowasm.provided" "$SITE/"
for a in "${CMD[@]}"; do [[ $a == *.so && -f $a ]] && cp "$a" "$SITE/"; done  # (the side modules it was linked against)
(cd "$SITE" && sha256sum java.js java.wasm jdk.bundle.gz sowasm.provided $(ls *.so 2>/dev/null) > SHA256SUMS)
ls -la "$SITE"

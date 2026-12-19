#!/usr/bin/env bash
# Option C harnesses (run after lift.sh gpath / kdf):
#   harness-c-x86_64   the translated arm64 libraries compiled for this host (glibc, clang)
#   harness-c.js/.wasm the same, compiled with emcc (node)
# Both run the harness workloads of nativelib/harness/harness.c (-DTRANSLATED).
set -euo pipefail
N=$(cd "$(dirname "$0")" && pwd)
S=$N/../..
B=$S/build/nativelib/c
W=${W:-$B/work}
OUT=$B/harness
mkdir -p "$OUT"
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
mkdir -p "$OUT/jniinc" && cp "$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/include/jni.h" "$OUT/jniinc/"
SIGS=("(Landroid/graphics/Path;IF)J" "(J)V" "(J)Z" "(J[FI)I" "(J)I" "([FI[FFF)I" "([B[BI)[B")
python3 "$N/rt/gen_bridges.py" 4 "${SIGS[@]}" > "$OUT/bridges.inc"
RT_FLAGS="-std=c++20 -O2 -I$OUT/jniinc -I$N/rt -I$B/elfconv/backend/remill/include -DECV_BRIDGES=\"$OUT/bridges.inc\" -Wno-deprecated-declarations"
LIB_FLAGS="-O3 -Wno-override-module"
H_FLAGS="-O2 -ffp-contract=off -DTRANSLATED -I$OUT/jniinc -I$N/rt"

for p in gpath kdf; do clang $LIB_FLAGS -c "$W/$p.lib.bc" -o "$OUT/$p-x86_64.o"; done
clang++ $RT_FLAGS -c "$N/rt/ecv_rt.cpp" -o "$OUT/rt-x86_64.o"
clang $H_FLAGS -c "$S/nativelib/harness/harness.c" -o "$OUT/h-x86_64.o"
clang++ -o "$OUT/harness-c-x86_64" "$OUT"/{h,rt,gpath,kdf}-x86_64.o -lm

if [[ ${1:-} != native ]]; then
  source "$HOME/emsdk/emsdk_env.sh" >/dev/null 2>&1
  for p in gpath kdf; do emcc $LIB_FLAGS -c "$W/$p.lib.bc" -o "$OUT/$p-wasm.o"; done
  em++ $RT_FLAGS -mexception-handling -c "$N/rt/ecv_rt.cpp" -o "$OUT/rt-wasm.o"
  emcc $H_FLAGS -c "$S/nativelib/harness/harness.c" -o "$OUT/h-wasm.o"
  em++ -O2 -o "$OUT/harness-c.js" "$OUT"/{h,rt,gpath,kdf}-wasm.o -sENVIRONMENT=node -sEXIT_RUNTIME=1 \
    -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=2MB --js-library "$N/rt/fibers.js"
fi
ls -la "$OUT"/harness-c*

#!/usr/bin/env bash
# Builds the harness (harness.c) four ways into build/nativelib/harness:
#   harness-x86_64   NDK, static bionic: loads the shipped x86_64 .so (runs on this host)
#   harness-arm64    NDK, static bionic: loads the shipped arm64 .so (runs inside unkernel)
#   harness-src-x86_64  NDK, static bionic, graphics-path linked in from source (source vs binary)
#   harness.js/.wasm emcc, graphics-path linked in from source: path A's code, without the JVM
# Needs nativelib/gpath/fetch.sh to have run. The LINKED builds also link PSDK's libepsakdf from source
# (PSDK_CPP, its own CMake flags: -O2 -fvisibility=hidden).
set -euo pipefail
S="$(cd "$(dirname "$0")/../.." && pwd)"
H="$S/nativelib/harness"; SRC="$S/build/nativelib/gpath-src"; OUT="$S/build/nativelib/harness"
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
CL="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/clang"
mkdir -p "$OUT"
# graphics-path's own flags (its build.gradle), and its JNI_OnLoad renamed so it can be linked.
GP_FLAGS="-std=c++17 -fno-exceptions -fno-rtti -ffast-math -ffp-contract=fast -fvisibility=hidden -O2 -DJNI_OnLoad=gpath_JNI_OnLoad -D__unused=__attribute__((unused)) -I$S/nativelib/compat -I$SRC -include stddef.h"
GP_SRCS="$SRC/Conic.cpp $SRC/PathIterator.cpp $SRC/pathway.cpp"
PSDK_CPP=${PSDK_CPP:-$HOME/dev/PSDK-android/app/src/main/cpp}
# kdf_objs <cc> <c++> <suffix> [flags]: libepsakdf's four files as objects in $OUT/kdf-<suffix>/
kdf_objs() {
  local cc="$1" cxx="$2" d="$OUT/kdf-$3"; shift 3
  mkdir -p "$d"
  for f in sha256 hmac_sha256 hkdf; do $cc "$@" -O2 -fvisibility=hidden -c -o "$d/$f.o" "$PSDK_CPP/$f.c"; done
  $cxx "$@" -std=c++17 -O2 -fvisibility=hidden -c -o "$d/epsa_kdf.o" "$PSDK_CPP/epsa_kdf.cpp"
  echo "$d/sha256.o $d/hmac_sha256.o $d/hkdf.o $d/epsa_kdf.o"
}
for a in x86_64 aarch64; do
  n=$a; [[ $a == aarch64 ]] && n=arm64
  # untagged_malloc.c: see there (unkernel has no Top-Byte-Ignore); on x86_64 too, for the same allocator.
  "$CL" --target=$a-linux-android23 -static -O2 -o "$OUT/harness-$n" "$H/harness.c" "$H/untagged_malloc.c" -Wl,--allow-multiple-definition
done
"$CL" --target=x86_64-linux-android23 -O2 -c -o "$OUT/um.o" "$H/untagged_malloc.c"
"$CL" --target=x86_64-linux-android23 -static -O2 -DLINKED -c -o "$OUT/h-src.o" "$H/harness.c"
KX=$(kdf_objs "$CL" "$CL++" x86_64 --target=x86_64-linux-android23)
"$CL++" --target=x86_64-linux-android23 -static $GP_FLAGS -o "$OUT/harness-src-x86_64" "$OUT/h-src.o" "$OUT/um.o" $KX $GP_SRCS -Wl,--allow-multiple-definition -static-libstdc++
source "$HOME/emsdk/emsdk_env.sh" >/dev/null 2>&1
JNI_INC="$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/include"
mkdir -p "$OUT/jniinc" && cp "$JNI_INC/jni.h" "$OUT/jniinc/"
emcc -O2 -DLINKED -I"$OUT/jniinc" -c -o "$OUT/h-wasm.o" "$H/harness.c"
KW=$(kdf_objs emcc em++ wasm -I"$OUT/jniinc")
em++ $GP_FLAGS -I"$OUT/jniinc" -o "$OUT/harness.js" "$OUT/h-wasm.o" $KW $GP_SRCS -sENVIRONMENT=node -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1
ls -la "$OUT"

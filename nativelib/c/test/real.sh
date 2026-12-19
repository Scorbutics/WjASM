#!/usr/bin/env bash
# A whole library on both sides: the arm64 .so itself (real_arm64.cpp, under unkernel) and its translation (wasm, under
# Node) run the same test and must print the same lines.
#   real.sh LIB.so TEST.cpp PREFIX APP OUT
# APP: where translate_app.py put the library's objects, PREFIX: its name there (ecv_sqlcipher). The test gets a third
# argument, a file the other side left as exchange.db: wasm reads arm64's, then arm64 reads wasm's.
#   real.sh libsqlcipher.so nativelib/c/test/sqlciphertest.cpp ecv_sqlcipher build/nativelib/c/sqlcipher/app build/nativelib/c/sqlcipher
set -euo pipefail
N=$(cd "$(dirname "$0")/.." && pwd); S=$(cd "$N/../.." && pwd); B=$S/build/nativelib/c
lib=$(realpath "$1") test=$(realpath "$2") prefix=$3 app=$(realpath "$4"); mkdir -p "$5"; T=$(realpath "$5")
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}/toolchains/llvm/prebuilt/linux-x86_64/bin
A="--target=aarch64-linux-android30 -O2"
source "$HOME/emsdk/emsdk_env.sh" > /dev/null 2>&1
readelf --dyn-syms -W "$lib" | awk '$7=="UND" && $8 {sub(/@.*/, "", $8); print $8}' | sort -u |
  awk '{printf "IMPORT(%d, \"%s\")\n", NR, $1}' > "$T/imports.inc"
arm64() { # OUTPUT [FILE]
  local put=() arg=()
  [[ $# -lt 2 ]] || { put=(--put="$2:/tmp/other.db"); arg=(/tmp/other.db); }
  timeout 900 node --experimental-wasm-jspi "$N/conform/oracle.mjs" "$T/test-arm64" --mem=700 --put="$lib:/tmp/lib.so" \
    "${put[@]}" --get=/tmp/db/exchange.db:"$T/arm64.db" -- /tmp/lib.so /tmp/db "${arg[@]}" > "$1"
}
(
  "$NDK/clang" $A -c "$S/nativelib/harness/untagged_malloc.c" -o "$T/malloc-arm64.o"
  "$NDK/clang++" $A -std=c++20 -c "$test" -I"$N/test" -o "$T/test-arm64.o"
  "$NDK/clang++" $A -std=c++20 -I"$T" -c "$N/test/real_arm64.cpp" -o "$T/real-arm64.o"
  "$NDK/clang++" $A -static "$T"/{test,real,malloc}-arm64.o -Wl,--allow-multiple-definition -o "$T/test-arm64"
  arm64 "$T/arm64-first.txt"
) & a=$!
(
  mapfile -t objects < <(grep -v '/glue\.o$' "$app/objects.txt")
  INC="-std=c++20 -I$S/build/wasm/images/static-jdk/include -I$S/build/wasm/images/static-jdk/include/linux -I$N/rt -I$N/test"
  em++ -pthread $INC -O2 -c "$test" -o "$T/test-wasm.o"
  em++ -pthread $INC -DPREFIX="$prefix" -O2 -c "$N/test/real_translated.cpp" -o "$T/real-wasm.o"
  em++ -pthread -O1 -o "$T/test.js" "$T"/{test,real}-wasm.o "${objects[@]}" -sENVIRONMENT=node,worker -sEXIT_RUNTIME=1 \
    -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=256MB -sSTACK_SIZE=4MB -sPROXY_TO_PTHREAD -sPTHREAD_POOL_SIZE=6 \
    --js-library "$N/rt/fibers.js" --js-library "$N/rt/sockets.js" -sPRINTF_LONG_DOUBLE=1 -sNODERAWFS=1 -Wno-pthreads-mem-growth
) & w=$!
wait $a; wait $w
rm -rf "$T/db"
timeout 900 node --experimental-wasm-jspi "$T/test.js" - "$T/db" "$T/arm64.db" > "$T/wasm.txt"
cp "$T/db/exchange.db" "$T/wasm.db"
arm64 "$T/arm64.txt" "$T/wasm.db"
if diff "$T/arm64.txt" "$T/wasm.txt"; then echo "identical to arm64 ($(wc -l < "$T/arm64.txt") lines)"; else echo "DIFFERS"; exit 1; fi

#!/usr/bin/env bash
# Option 3's spike: test/jit/jittest.c as an arm64 library, translated while it runs (rt/jit.inc), against the same code as
# an arm64 program (under unkernel); and its speed against the library's lifted module. Outputs in build/nativelib/c/jit.
#   jit.sh [FLAGS]    FLAGS: the C compiler's for the library (default: no SIMD, -mgeneral-regs-only)
set -euo pipefail
N=$(cd "$(dirname "$0")/.." && pwd)
S=$(cd "$N/../.." && pwd)
B=$S/build/nativelib/c
T=$B/jit
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}/toolchains/llvm/prebuilt/linux-x86_64
CC64="$NDK/bin/clang --target=aarch64-linux-android30 -O2"
FLAGS=${1:--fno-vectorize -fno-slp-vectorize -mgeneral-regs-only}
INC="-std=c++20 -I$S/build/wasm/images/static-jdk/include -I$S/build/wasm/images/static-jdk/include/linux -I$N/rt -I$B/elfconv/backend/remill/include -Wno-deprecated-declarations -Wno-invalid-offsetof"
mkdir -p "$T"
source "$HOME/emsdk/emsdk_env.sh" > /dev/null 2>&1
$CC64 $FLAGS -fPIC -shared "$N/test/jit/jittest.c" -o "$T/libjittest.so"
(
  $CC64 $FLAGS -static -DREFERENCE "$N/test/jit/jittest.c" -x c "$N/test/untagged_malloc.c" -Wl,--allow-multiple-definition -o "$T/jittest-arm64"
  node --experimental-wasm-jspi "$N/conform/oracle.mjs" "$T/jittest-arm64" > "$T/reference.txt"
) & ref=$!
(
  W=$T "$N/lift.sh" "$T/libjittest.so" jittest 0x7e5760000000 jit_test > "$T/lift.log" 2>&1
  "$N/jammy.sh" "$B/tools/pieces" "$T/jittest.lib.bc" "$T/jittest" jittest 1 > /dev/null
  SO=$T/libjittest.so IMAGE=$T/jittest.so "$N/module.sh" jittest "$T/jittest.wasm" "$T/jittest.main.0.bc" > /dev/null
) & lifted=$!
em++ -pthread $INC -mexception-handling -DECV_MODULES -DECV_JIT -O2 -c "$N/rt/ecv_rt.cpp" -o "$T/rt.o" & a=$!
em++ -pthread $INC -O2 -c "$N/test/jit/jit_run.cpp" -o "$T/run.o"
wait $a
x=$(printf -- ' -Wl,--export=%s' $(< "$N/rt/exports.txt"))
em++ -pthread -O2 -o "$T/program.js" "$T"/{run,rt}.o $x -sENVIRONMENT=node,worker -sEXIT_RUNTIME=1 -sALLOW_TABLE_GROWTH=1 \
  -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=128MB -sSTACK_SIZE=2MB -sPROXY_TO_PTHREAD --js-library "$N/rt/fibers.js" --js-library "$N/rt/sockets.js" \
  --js-library "$N/rt/modules.js" -sPRINTF_LONG_DOUBLE=1 -sASSERTIONS=1 -sNODERAWFS=1 -Wno-pthreads-mem-growth
wait $ref
r=0
compare() {
  if diff "$T/reference.txt" "$T/$1.txt"; then echo "$1: identical to arm64 ($(wc -l < "$T/$1.txt") lines)"; else echo "$1: DIFFERS"; r=1; fi
}
timeout 300 node --experimental-wasm-jspi "$T/program.js" "$T/libjittest.so" - > "$T/jit.txt" 2> "$T/jit.err" || { tail -n 20 "$T/jit.err"; r=1; }
compare jit
grep -E '^(jit|lifted)' "$T/jit.err" || true
wait $lifted
timeout 300 node --experimental-wasm-jspi "$T/program.js" "$T/libjittest.so" "$T/jittest.wasm" > "$T/lifted.txt" 2> "$T/lifted.err" || { tail -n 20 "$T/lifted.err"; r=1; }
compare lifted
grep -E '^(jit|lifted)' "$T/lifted.err" || true
exit $r

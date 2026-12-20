#!/usr/bin/env bash
# Phase 2's test: cxxtest.cpp against the NDK's libc++_shared.so, both translated, compared with the same
# source run as an arm64 program (static, under unkernel). Outputs in $T (build/nativelib/c/cxx).
#   run.sh [lib] [ref] [test] [x86] [wasm] [modules] [pieces] [translate]   the steps (default: all but modules, pieces, translate)
#     lib: lift libc++_shared   ref: the reference   test: build and lift libcxxtest   x86, wasm: compile, run, compare
#     pieces: as modules, through tools/pieces.cpp: their ELF left out, and libc++_shared in two modules, every other
#       function cold (so that calls go between them all the time)
#     translate (after ref and test): the same two libraries through translate.py --objects, libc++_shared loaded
#       first. LIBCXX: another build of it, such as one an app ships
set -euo pipefail
N=$(cd "$(dirname "$0")/.." && pwd)
S=$(cd "$N/../.." && pwd)
B=$S/build/nativelib/c
T=${T:-$B/cxx}
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}/toolchains/llvm/prebuilt/linux-x86_64
CXX64="$NDK/bin/clang++ --target=aarch64-linux-android30 -O2"
LIBCXX=${LIBCXX:-$NDK/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so}
INC="-std=c++20 -I$S/build/wasm/images/static-jdk/include -I$S/build/wasm/images/static-jdk/include/linux -I$N/rt -I$B/elfconv/backend/remill/include -Wno-deprecated-declarations"
mkdir -p "$T"
steps=" ${*:-lib ref test x86 wasm} "
has() { [[ $steps == *" $1 "* ]]; }

pids=()
if has lib; then
  entry=$(readelf --dyn-syms -W "$LIBCXX" | awk '$4=="FUNC" && $7!="UND" && !e {e=$8} END {print e}')
  W=$T "$N/lift.sh" "$LIBCXX" cxx 0x7e5730000000 "$entry" > "$T/lift.log" 2>&1 & pids+=($!)
fi
if has ref; then
  (
    $CXX64 -static -DREFERENCE "$N/test/cxxtest.cpp" "$N/test/ehtest.cpp" "$N/test/posixtest.cpp" "$N/test/fibertest.cpp" -x c "$N/test/untagged_malloc.c" \
      -Wl,--allow-multiple-definition -o "$T/cxxtest-arm64"
    node --experimental-wasm-jspi "$N/conform/oracle.mjs" "$T/cxxtest-arm64" > "$T/reference.txt"
    # (Below, the runtime must refuse this one: here it must work.)
    [[ $(node --experimental-wasm-jspi "$N/conform/oracle.mjs" "$T/cxxtest-arm64" -- copied) == "co_copied: 11" ]] || { echo "co_copied is wrong on arm64"; exit 1; }
  ) & pids+=($!)
fi
if has test; then
  (
    $CXX64 -fPIC -shared "$N/test/cxxtest.cpp" "$N/test/ehtest.cpp" "$N/test/posixtest.cpp" "$N/test/fibertest.cpp" -lc++_shared -Wl,-soname,libcxxtest.so -o "$T/libcxxtest.so"
    W=$T "$N/lift.sh" "$T/libcxxtest.so" cxxtest 0x7e5740000000 cxx_test > "$T/lift-test.log" 2>&1
  ) & pids+=($!)
fi
for p in "${pids[@]}"; do wait "$p"; done

# objects TARGET COMPILER...: compiles what is older than its input.
objects() {
  local t=$1 cc=$2 cxx=$3 opt=$4 jobs=() p
  for p in cxx cxxtest; do
    [[ $T/$p-$t.o -nt $T/$p.lib.bc ]] || { $cc $opt -Wno-override-module -c "$T/$p.lib.bc" -o "$T/$p-$t.o" & jobs+=($!); }
  done
  $cxx $INC $([[ $t == wasm ]] && echo -mexception-handling) -O2 -c "$N/rt/ecv_rt.cpp" -o "$T/rt-$t.o" & jobs+=($!)
  $cxx $INC -O2 -c "$N/test/run_cxxtest.cpp" -o "$T/run-$t.o" & jobs+=($!)
  for p in "${jobs[@]}"; do wait "$p"; done
}
compare() {
  # An x86_64 host's long double has 64 bits of mantissa, not 113: that line is wasm's to check.
  local skip='^$'; [[ $1 == x86_64 ]] && skip='^long double'
  if diff <(grep -v "$skip" "$T/reference.txt") <(grep -v "$skip" "$T/$1.txt"); then echo "$1: identical to arm64 ($(wc -l < "$T/$1.txt") lines)"; else echo "$1: DIFFERS"; return 1; fi
}
# Stacks that are copied are not supported: the runtime must say so, not go on.
copied() {
  local out; out=$(timeout 60 "$@" copied 2>&1) || true
  [[ $out == *"a library that copies its stacks"* ]] && echo "copied stacks: stopped with a message" || { echo "copied stacks: NOT STOPPED: $out"; return 1; }
}
r=0
if has x86; then
  objects x86_64 clang clang++ -O1
  clang++ -o "$T/cxxtest-x86_64" "$T"/{run,rt,cxx,cxxtest}-x86_64.o -lm -lpthread
  timeout 120 "$T/cxxtest-x86_64" > "$T/x86_64.txt" || r=1
  compare x86_64 || r=1
  copied "$T/cxxtest-x86_64" || r=1
fi
if has wasm; then
  source "$HOME/emsdk/emsdk_env.sh" > /dev/null 2>&1
  objects wasm "emcc -pthread" "em++ -pthread" -O2
  em++ -pthread -O2 -o "$T/cxxtest.js" "$T"/{run,rt,cxx,cxxtest}-wasm.o -sENVIRONMENT=node,worker -sEXIT_RUNTIME=1 \
    -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=128MB -sSTACK_SIZE=2MB -sPROXY_TO_PTHREAD --js-library "$N/rt/fibers.js" --js-library "$N/rt/sockets.js" -sPRINTF_LONG_DOUBLE=1 \
    -sASSERTIONS=1 -sNODERAWFS=1 -Wno-pthreads-mem-growth
  timeout 120 node --experimental-wasm-jspi "$T/cxxtest.js" > "$T/wasm.txt" || r=1
  compare wasm || r=1
  copied node --experimental-wasm-jspi "$T/cxxtest.js" || r=1
fi
# The same two libraries, each a module of its own that the program loads (rt/modules.inc).
if has modules; then
  source "$HOME/emsdk/emsdk_env.sh" > /dev/null 2>&1
  M=$T/modules; mkdir -p "$M"
  for p in cxx cxxtest; do "$N/module.sh" $p "$M/$p.wasm" "$T/$p.lib.bc"; done
  em++ -pthread $INC -mexception-handling -DECV_MODULES -O2 -c "$N/rt/ecv_rt.cpp" -o "$M/rt.o" & a=$!
  em++ -pthread $INC -DMODULES="\"$M\"" -O2 -c "$N/test/run_cxxtest.cpp" -o "$M/run.o" & b=$!
  wait $a; wait $b
  x=$(printf -- ' -Wl,--export=%s' $(< "$N/rt/exports.txt"))  # what modules may import
  em++ -pthread -O2 -o "$M/program.js" "$M"/{run,rt}.o $x -sENVIRONMENT=node,worker -sEXIT_RUNTIME=1 -sALLOW_TABLE_GROWTH=1 \
    -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=128MB -sSTACK_SIZE=2MB -sPROXY_TO_PTHREAD --js-library "$N/rt/fibers.js" --js-library "$N/rt/sockets.js" \
    --js-library "$N/rt/modules.js" -sPRINTF_LONG_DOUBLE=1 -sASSERTIONS=1 -sNODERAWFS=1 -Wno-pthreads-mem-growth
  timeout 120 node --experimental-wasm-jspi "$M/program.js" > "$T/modules.txt" || r=1
  compare modules || r=1
  copied node --experimental-wasm-jspi "$M/program.js" || r=1
fi
# The same, through tools/pieces.cpp.
if has pieces; then
  source "$HOME/emsdk/emsdk_env.sh" > /dev/null 2>&1
  M=$T/pieces; rm -rf "$M"; mkdir -p "$M"
  python3 - "$T/cxx.funcs" > "$M/cxx.hot" <<'PY'
import sys
# Every other function of the library, as offsets from its start (lift.sh's .funcs: "name address" lines)
lines = [l.split() for l in open(sys.argv[1]) if l.strip()]
addrs = sorted(set(int(l[1], 16) for l in lines))
print("\n".join("%x" % (a - 0x7e5730000000) for a in addrs[::2]))
PY
  "$S/nativelib/c/jammy.sh" "$B/tools/pieces" "$T/cxx.lib.bc" "$M/cxx" cxx 2 "$M/cxx.hot" > "$M/cxx.parts"
  "$S/nativelib/c/jammy.sh" "$B/tools/pieces" "$T/cxxtest.lib.bc" "$M/cxxtest" cxxtest 1 > /dev/null
  read -r main cold < "$M/cxx.parts"
  SO=$LIBCXX IMAGE=$T/cxx.so "$N/module.sh" cxx "$M/cxx.wasm" $(for ((i = 0; i < main; i++)); do echo "$M/cxx.main.$i.bc"; done)
  SO=$LIBCXX COLD=$M/cxx.wasm "$N/module.sh" cxx "$M/cxx.cold.wasm" $(for ((i = 0; i < cold; i++)); do echo "$M/cxx.cold.$i.bc"; done)
  SO=$T/libcxxtest.so IMAGE=$T/cxxtest.so "$N/module.sh" cxxtest "$M/cxxtest.wasm" "$M/cxxtest.main.0.bc"
  cp "$LIBCXX" "$M/cxx.so"; cp "$T/libcxxtest.so" "$M/cxxtest.so"
  em++ -pthread $INC -mexception-handling -DECV_MODULES -O2 -c "$N/rt/ecv_rt.cpp" -o "$M/rt.o" & a=$!
  em++ -pthread $INC -DMODULES="\"$M\"" -O2 -c "$N/test/run_cxxtest.cpp" -o "$M/run.o" & b=$!
  wait $a; wait $b
  x=$(printf -- ' -Wl,--export=%s' $(< "$N/rt/exports.txt"))
  em++ -pthread -O2 -o "$M/program.js" "$M"/{run,rt}.o $x -sENVIRONMENT=node,worker -sEXIT_RUNTIME=1 -sALLOW_TABLE_GROWTH=1 \
    -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=128MB -sSTACK_SIZE=2MB -sPROXY_TO_PTHREAD --js-library "$N/rt/fibers.js" --js-library "$N/rt/sockets.js" \
    --js-library "$N/rt/modules.js" -sPRINTF_LONG_DOUBLE=1 -sASSERTIONS=1 -sNODERAWFS=1 -Wno-pthreads-mem-growth
  timeout 120 node --experimental-wasm-jspi "$M/program.js" > "$T/pieces.txt" || r=1
  compare pieces || r=1
  ls -l "$M"/*.wasm | awk '{print "  " $5, $NF}'
fi
# The same, with no module: each function translated as it is first called (rt/jit.inc, the in-browser JIT's spike).
if has jit; then
  source "$HOME/emsdk/emsdk_env.sh" > /dev/null 2>&1
  M=$T/jit; rm -rf "$M"; mkdir -p "$M"
  cp "$LIBCXX" "$M/cxx.so"; cp "$T/libcxxtest.so" "$M/cxxtest.so"
  em++ -pthread $INC -Wno-invalid-offsetof -mexception-handling -DECV_MODULES -DECV_JIT -O2 -c "$N/rt/ecv_rt.cpp" -o "$M/rt.o" & a=$!
  em++ -pthread $INC -DMODULES="\"$M\"" -O2 -c "$N/test/run_cxxtest.cpp" -o "$M/run.o" & b=$!
  wait $a; wait $b
  x=$(printf -- ' -Wl,--export=%s' $(< "$N/rt/exports.txt"))
  em++ -pthread -O2 -o "$M/program.js" "$M"/{run,rt}.o $x -sENVIRONMENT=node,worker -sEXIT_RUNTIME=1 -sALLOW_TABLE_GROWTH=1 \
    -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=128MB -sSTACK_SIZE=2MB -sPROXY_TO_PTHREAD --js-library "$N/rt/fibers.js" --js-library "$N/rt/sockets.js" \
    --js-library "$N/rt/modules.js" -sPRINTF_LONG_DOUBLE=1 -sASSERTIONS=1 -sNODERAWFS=1 -Wno-pthreads-mem-growth
  timeout 300 node --experimental-wasm-jspi "$M/program.js" > "$T/jit.txt" 2> "$M/err.txt" || r=1
  compare jit || r=1
  copied node --experimental-wasm-jspi "$M/program.js" || r=1
fi
if has translate; then
  source "$HOME/emsdk/emsdk_env.sh" > /dev/null 2>&1
  A=$T/translate; rm -rf "$A"; mkdir -p "$A"
  python3 "$N/translate.py" "$A" "$LIBCXX" "$T/libcxxtest.so" --objects > "$A/report.txt" || { cat "$A/report.txt"; exit 1; }
  printf '%s\n' '#include "ecv.h"' '#include <cstdio>' 'extern "C" { ECV_DESC(ecv_c___shared); ECV_DESC(ecv_cxxtest); }' \
    'int main(void) {' '  static char out[65536];' '  uint64_t x[2] = {(uint64_t) (uintptr_t) out, sizeof out};' \
    '  ecv_load(&ecv_c___shared_desc);' '  ecv_lib *l = ecv_load(&ecv_cxxtest_desc);' \
    '  uint64_t n = ecv_call(l, ecv_sym(l, "cxx_test"), x, 2, 0, 0, 0);' '  fwrite(out, 1, n, stdout);' '  return 0;' '}' > "$A/main.cpp"
  em++ -pthread $INC -O2 -c "$A/main.cpp" -o "$A/main.o"
  mapfile -t objects < "$A/objects.txt"
  em++ -pthread -O2 -o "$A/test.js" "$A/main.o" "${objects[@]}" -sENVIRONMENT=node,worker \
    -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=128MB -sSTACK_SIZE=2MB -sPROXY_TO_PTHREAD \
    $(cat "$A/link.txt") -sNODERAWFS=1 -Wno-pthreads-mem-growth
  timeout 120 node --experimental-wasm-jspi "$A/test.js" > "$T/translate.txt" || r=1
  compare translate || r=1
fi
exit $r

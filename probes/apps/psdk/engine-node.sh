#!/usr/bin/env bash
# A large real library: PSDK's engine, translated, called through its exports, the answers compared with known ones
# (enginetest.cpp). Needs about 8 GB of memory and half an hour the first time; later runs only relink.
#   engine-node.sh librgss_runtime.so
# nativelib/c/test/run.sh must have run before (it makes the translated libc++_shared).
set -euo pipefail
A=$(cd "$(dirname "$0")" && pwd); S=$(cd "$A/../../.." && pwd); N=$S/nativelib/c; B=$S/build/nativelib/c; T=$B/app-engine
P=ecv_rgss_runtime; in=$(realpath "$1")
CAP() { systemd-run --user --scope -q -p MemoryMax="$1" -p MemorySwapMax=1G "${@:2}"; }
mkdir -p "$T/work" "$T/obj"
[[ -f $T/work/$P.lib.bc ]] || W=$T/work CAP 9G "$N/lift.sh" "$in" $P 0x7e5730000000
source "$HOME/emsdk/emsdk_env.sh" > /dev/null 2>&1
if [[ ! $T/obj/done -nt $T/work/$P.lib.bc ]]; then
  rm -f "$T"/obj/rgss.*.o "$T"/work/part.*.bc
  CAP 6G "$N/jammy.sh" "$B/tools/split" "$T/work/$P.lib.bc" "$T/work/part" $P 12
  for i in {0..11}; do echo "$i"; done | CAP 8G xargs -P "${JOBS:-3}" -I{} \
    emcc -pthread -O3 -Wno-override-module -c "$T/work/part.{}.bc" -o "$T/obj/rgss.{}.o"
  rm -f "$T"/work/part.*.bc
  touch "$T/obj/done"
fi
I=$S/build/wasm/images/static-jdk/include
INC="-std=c++20 -I$I -I$I/linux -I$N/rt -I$B/elfconv/backend/remill/include -Wno-deprecated-declarations"
em++ -pthread $INC -mexception-handling -O2 -c "$N/rt/ecv_rt.cpp" -o "$T/obj/rt.o" & a=$!
em++ -pthread $INC -O2 -c "$A/enginetest.cpp" -o "$T/obj/run.o"
wait $a
em++ -pthread -O1 -o "$T/enginetest.js" "$T"/obj/{run,rt}.o "$T"/obj/rgss.*.o "$B/cxx/cxx-wasm.o" \
  -sENVIRONMENT=node,worker -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=512MB -sSTACK_SIZE=8MB \
  -sPROXY_TO_PTHREAD --js-library "$N/rt/fibers.js" --js-library "$N/rt/sockets.js" -sPRINTF_LONG_DOUBLE=1 -sASSERTIONS=1 -Wno-pthreads-mem-growth
r=0  # two processes: Ruby starts once in one
timeout 250 node --experimental-wasm-jspi "$T/enginetest.js" > "$T/out.txt" 2>&1 & a=$!
timeout 250 node --experimental-wasm-jspi "$T/enginetest.js" vm > "$T/vm.txt" 2>&1 || r=1
wait $a || r=1
cat "$T/out.txt"; echo "--- the engine's own Ruby"; cat "$T/vm.txt"
exit $r

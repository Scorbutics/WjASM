#!/usr/bin/env bash
# Libraries loaded at run time (dlopen of a SIDE_MODULE) with snapshots: threads that wait inside the
# library are snapshotted there and continue in a new process, which reloads the library at the same
# memory and table bases before they rewind (Emscripten's dlsync; snap.js's invokeEntryPoint).
#   snap/test-dylink/run.sh      prints the three checksums: run, snapshot then restore; all equal
set -euo pipefail
cd "$(dirname "$0")"; source ~/emsdk/emsdk_env.sh >/dev/null 2>&1
SNAP=..; O=$(mktemp -d); trap 'rm -rf "$O"' EXIT
emcc -O2 -pthread side.c -o "$O/libside.so" -sSIDE_MODULE=1 -sASYNCIFY=1 -Wno-pthreads-mem-growth -Wno-experimental
# The library on the link line: java.wasm exports what it imports (MAIN_MODULE=2), and does not load it at
# startup (AUTOLOAD_DYLIBS=0): the program dlopen()s it, before anything else adds to the table.
emcc -O2 -pthread main.c $SNAP/snap.c -I$SNAP "$O/libside.so" -sAUTOLOAD_DYLIBS=0 -o "$O/main.js" -sMAIN_MODULE=2 \
  -sPROXY_TO_PTHREAD -sEXIT_RUNTIME=1 -sMODULARIZE=1 -sEXPORT_NAME=createProto -sENVIRONMENT=node,worker \
  -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=64MB -sMAXIMUM_MEMORY=1GB -sPTHREAD_POOL_SIZE=6 \
  -sASYNCIFY=1 -sASYNCIFY_IMPORTS=snap_unwind -Wl,--wrap=emscripten_futex_wait --embed-file "$O/libside.so@/libside.so" \
  --js-library $SNAP/snap.js "-sEXPORTED_RUNTIME_METHODS=wasmMemory,snapRestoreRuntime,snapResumeThreads,snapContinue,snapSymbol" \
  -Wno-pthreads-mem-growth -Wno-js-compiler -Wno-experimental 2>&1 | grep -v "warning: user library" >&2 || true
sum() { grep -a '^checksum' | cut -d' ' -f2; }
# A library's functions are not on Module (only the program's are): the page finds them with snapSymbol.
node -e '
  const Module = { print() {}, printErr() {}, arguments: [], onExit() {
    const s = (n) => typeof Module.snapSymbol(n), got = [s("side_walk"), s("main_value"), s("no_such_function")].join(" ");
    console.log("snapSymbol: a library function, one of the program, an unknown name: " + got);
    process.exit(got === "function function object" ? 0 : 1);
  } };
  require(process.argv[1])(Module);' "$O/main.js" || { echo "snapSymbol: FAILED"; exit 1; }
a=$(node $SNAP/snap-node.js run "$O/main.js" 2>/dev/null | sum)
node $SNAP/snap-node.js snapshot "$O/main.js" "$O/snap.bin" snapshot > /dev/null 2>&1
b=$(node $SNAP/snap-node.js restore "$O/main.js" "$O/snap.bin" 2>/dev/null | sum)
echo "run $a, restored $b"
[[ -n "$a" && "$a" == "$b" ]] && echo "dylink with snapshots: OK" || { echo "dylink with snapshots: FAILED"; exit 1; }

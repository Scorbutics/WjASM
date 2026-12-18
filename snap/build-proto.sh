#!/usr/bin/env bash
# Builds a snap prototype: build-proto.sh [name]   (default proto; name.c -> out/name.js)
set -euo pipefail
cd "$(dirname "$0")"
source ~/emsdk/emsdk_env.sh >/dev/null 2>&1
NAME="${1:-proto}"
mkdir -p out
emcc -O2 -pthread "$NAME.c" snap.c -o "out/$NAME.js" \
  -sPROXY_TO_PTHREAD -sEXIT_RUNTIME=1 -sMODULARIZE=1 -sEXPORT_NAME=createProto -sENVIRONMENT=node,worker \
  -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=64MB -sMAXIMUM_MEMORY=1GB -sPTHREAD_POOL_SIZE=6 \
  -sASYNCIFY=1 -sASYNCIFY_IMPORTS=snap_unwind -Wl,--wrap=emscripten_futex_wait \
  --js-library snap.js "-sEXPORTED_RUNTIME_METHODS=wasmMemory,snapRestoreRuntime,snapResumeThreads,snapContinue" -Wno-pthreads-mem-growth -Wno-js-compiler

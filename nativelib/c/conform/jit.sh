#!/usr/bin/env bash
# The conformance tests (gen.py) of the libraries given, run by the JIT (rt/jit.inc) and compared with arm64 under QEMU
# (fetch-qemu.sh): each part's conform.so, loaded with no module, its tests translated as they are first called.
# Output: $O/oracle.txt, $O/jit.txt, then diff.py's summary. usage: conform/jit.sh lib.so [lib.so ...]
set -euo pipefail
N=$(cd "$(dirname "$0")/.." && pwd)
S=$N/../..
B=$S/build/nativelib/c
O=${O:-$B/conform-jit}
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
QEMU=$S/build/nativelib/qemu/root/usr/bin/qemu-aarch64
CL="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/clang --target=aarch64-linux-android30"
[[ -x $QEMU ]] || { echo "conform/jit.sh: QEMU is the oracle here: run nativelib/c/fetch-qemu.sh"; exit 1; }
source "$HOME/emsdk/emsdk_env.sh" > /dev/null 2>&1
INC="-I$S/build/wasm/images/static-jdk/include -I$S/build/wasm/images/static-jdk/include/linux -I$N/rt"

rm -rf "$O"; mkdir -p "$O"
python3 "$N/conform/gen.py" "$O" "$@"
em++ -std=c++20 -pthread $INC -I"$B/elfconv/backend/remill/include" -Wno-deprecated-declarations -Wno-invalid-offsetof \
  -mexception-handling -DECV_MODULES -DECV_JIT -O2 -c "$N/rt/ecv_rt.cpp" -o "$O/rt.o"
x=$(printf -- ' -Wl,--export=%s' $(< "$N/rt/exports.txt"))
part() {
  local P=$1
  $CL -O1 -static -I"$P" -o "$P/conform-arm64" "$N/conform/run.c" "$P/conform.S" "$N/test/untagged_malloc.c" -Wl,--allow-multiple-definition
  $CL -shared -nostdlib -o "$P/conform.so" "$P/conform.S"
  "$QEMU" -cpu max "$P/conform-arm64" > "$P/oracle.txt"
  emcc -pthread -O1 -DTRANSLATED -DJIT -I"$P" $INC -c "$N/conform/run.c" -o "$P/run.o"
  em++ -pthread -O2 -o "$P/program.js" "$P/run.o" "$O/rt.o" $x -sENVIRONMENT=node,worker -sEXIT_RUNTIME=1 -sALLOW_TABLE_GROWTH=1 \
    -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=128MB -sSTACK_SIZE=2MB -sPROXY_TO_PTHREAD --js-library "$N/rt/fibers.js" \
    --js-library "$N/rt/sockets.js" --js-library "$N/rt/modules.js" -sPRINTF_LONG_DOUBLE=1 -sNODERAWFS=1 -Wno-pthreads-mem-growth
  node --experimental-wasm-jspi "$P/program.js" "$P/conform.so" > "$P/jit.txt" 2> "$P/jit.err" || echo "$(basename "$P"): the JIT stopped: $(grep -m1 ecv: "$P/jit.err")"
  echo "$(basename "$P"): $(wc -l < "$P/oracle.txt") lines"
}
export -f part; export N O CL QEMU INC x
ls -d "$O"/part* | sort -V | xargs -P "${JOBS:-3}" -I{} bash -c 'part {}'
for f in oracle jit; do for p in $(ls -d "$O"/part* | sort -V); do cat "$p/$f.txt"; done > "$O/$f.txt"; done
python3 - "$O" <<'PY'
import sys, collections
o = sys.argv[1]
def load(n):
    return {tuple(l.split()[:2]): l.split()[2] for l in open(f"{o}/{n}.txt") if len(l.split()) == 3}
ref, jit = load("oracle"), load("jit")
desc = {}
for p in sorted(__import__("glob").glob(f"{o}/part*/tests.inc")):
    for l in open(p):
        w, d = l[2:].split(", ", 1)
        desc[w] = d.strip().rstrip(')').strip('"')
bad, untr, missing = collections.OrderedDict(), set(), 0
for k, v in ref.items():
    if k not in jit: missing += 1
    elif jit[k] == "untranslated": untr.add(k[0])
    elif jit[k] != v: bad.setdefault(k[0], 0); bad[k[0]] += 1
words = {k[0] for k in ref}
print(f"jit: {len(words)} instruction words, {len(words) - len(bad) - len(untr)} the same as arm64, {len(bad)} differ, "
      f"{len(untr)} untranslated, {missing} results missing")
for w in list(bad)[:60]: print("  differs", w, desc.get(w, ""))
for w in sorted(untr)[:60]: print("  untranslated", w, desc.get(w, ""))
PY

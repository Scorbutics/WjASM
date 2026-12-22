#!/usr/bin/env bash
# The translator against real code, without HotSpot: every method of the given jars and class
# directories translated (translate_all, native) and compiled by V8 (validate.mjs).
#   jit/test/check.sh <jar or dir>...
set -euo pipefail
S="$(cd "$(dirname "$0")/../.." && pwd)"
B="$S/build/jit-check"
mkdir -p "$B"
rm -f "$B"/list.* "$B"/modules.* "$B"/check.*
pids=()
for f in jit/test/translate_all jit/bytecode_jit jit/jit_module; do
  clang++ -std=c++17 -O1 -g -fsanitize=address,undefined -c -o "$B/${f##*/}.o" "$S/$f.cpp" & pids+=($!)
done
for p in "${pids[@]}"; do wait "$p"; done
clang++ -fsanitize=address,undefined -o "$B/translate_all" "$B"/translate_all.o "$B"/bytecode_jit.o "$B"/jit_module.o
rm -rf "$B/classes" && mkdir -p "$B/classes"
n=0
for a in "$@"; do
  if [ -d "$a" ]; then find "$a" -name '*.class'
  else n=$((n + 1)); mkdir -p "$B/classes/$n"; (cd "$B/classes/$n" && unzip -qo "$a" '*.class' 2>/dev/null || true); find "$B/classes/$n" -name '*.class'
  fi
done > "$B/list.txt"
echo "$(wc -l < "$B/list.txt") classes"
# Shared out between JOBS processes, each with its own callees to put in place: so the bytes of wasm depend a
# little on JOBS. Always 4 unless told, to be compared (111,752,313 for java.base; 112,465,292 with 1).
JOBS="${JOBS:-4}"
awk -v n="$JOBS" -v b="$B/list." '{ print > (b (NR - 1) % n) }' "$B/list.txt"
pids=()
for ((k = 0; k < JOBS; k++)); do
  [ -s "$B/list.$k" ] || continue
  { "$B/translate_all" "$B/modules.$k.bin" < "$B/list.$k" && node "$S/jit/test/validate.mjs" "$B/modules.$k.bin"; } > "$B/check.$k.txt" 2>&1 &
  pids+=($!)
done
fail=0
for p in "${pids[@]}"; do wait "$p" || fail=1; done
awk '/methods translated/ { ok += $1; all += $3; bytes += $6; next } /again with an entry/ { osr += $1; osr_bytes += $9; next } /modules compiled/ { v += $1; bad += $4; next } { print }
  END { printf "%d of %d methods translated, %d bytes of wasm\n%d again with an entry at a loop, %d bytes\n%d modules compiled, %d rejected\n", ok, all, bytes, osr, osr_bytes, v, bad }' "$B"/check.[0-9]*.txt
exit $fail

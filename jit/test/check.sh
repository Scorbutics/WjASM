#!/usr/bin/env bash
# The translator against real code, without HotSpot: every method of the given jars and class
# directories translated (translate_all, native) and compiled by V8 (validate.mjs).
#   jit/test/check.sh <jar or dir>...
set -euo pipefail
S="$(cd "$(dirname "$0")/../.." && pwd)"
B="$S/build/jit-check"
mkdir -p "$B"
clang++ -std=c++17 -O1 -g -fsanitize=address,undefined -o "$B/translate_all" \
  "$S/jit/test/translate_all.cpp" "$S/jit/bytecode_jit.cpp" "$S/jit/jit_module.cpp"
rm -rf "$B/classes" && mkdir -p "$B/classes"
n=0
for a in "$@"; do
  if [ -d "$a" ]; then find "$a" -name '*.class'
  else n=$((n + 1)); mkdir -p "$B/classes/$n"; (cd "$B/classes/$n" && unzip -qo "$a" '*.class' 2>/dev/null || true); find "$B/classes/$n" -name '*.class'
  fi
done > "$B/list.txt"
echo "$(wc -l < "$B/list.txt") classes"
"$B/translate_all" "$B/modules.bin" < "$B/list.txt"
node "$S/jit/test/validate.mjs" "$B/modules.bin"

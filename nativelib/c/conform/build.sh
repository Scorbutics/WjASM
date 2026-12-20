#!/usr/bin/env bash
# Builds and runs the conformance tests for the libraries given (default: the two spike libraries, rebased in
# work/). gen.py splits the tests into parts; each part is built twice and run:
#   conform-arm64      the oracle: static arm64 (bionic), run under unkernel (oracle.mjs)
#   conform-x86_64     the same tests translated (lift.sh) and run by nativelib/c/rt
# With QEMU there (fetch-qemu.sh), the same arm64 program runs under it too: a second oracle, oracle2.txt.
# Output: $O/oracle.txt and $O/translated.txt, one line per test and input. JOBS parts run at once (default 3).
set -euo pipefail
N=$(cd "$(dirname "$0")/.." && pwd)
S=$N/../..
B=$S/build/nativelib/c
O=${O:-$B/conform}
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
QEMU=$S/build/nativelib/qemu/root/usr/bin/qemu-aarch64
CL="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/clang --target=aarch64-linux-android30"

if [[ ${1:-} == --part ]]; then
  P=$2
  $CL -O1 -static -I"$P" -o "$P/conform-arm64" "$N/conform/run.c" "$P/conform.S" \
    "$N/test/untagged_malloc.c" -Wl,--allow-multiple-definition
  $CL -shared -nostdlib -o "$P/conform.so" "$P/conform.S"
  first=$(grep -m1 -o '^T([0-9a-f]*' "$P/tests.inc" | cut -c3-)
  W=$P "$N/lift.sh" "$P/conform.so" conform 0x7e5720000000 "t_$first" > "$P/lift.log" 2>&1 || { cat "$P/lift.log"; exit 1; }
  clang -O1 -Wno-override-module -c "$P/conform.lib.bc" -o "$P/conform-lib.o"
  clang -O2 -DTRANSLATED -I"$P" -I"$N/rt" -I$S/build/wasm/images/static-jdk/include -I$S/build/wasm/images/static-jdk/include/linux -c "$N/conform/run.c" -o "$P/run-x86_64.o"
  clang++ -o "$P/conform-x86_64" "$P/run-x86_64.o" "$O/rt-x86_64.o" "$P/conform-lib.o" -lm
  "$P/conform-x86_64" > "$P/translated.txt"
  node --experimental-wasm-jspi "$N/conform/oracle.mjs" "$P/conform-arm64" > "$P/oracle.txt"
  if [[ -x $QEMU ]]; then "$QEMU" -cpu max "$P/conform-arm64" > "$P/oracle2.txt"; else : > "$P/oracle2.txt"; fi
  rm -f "$P"/conform.{bc,lib.bc,S} "$P"/*.o  # large
  echo "$(basename "$P"): $(wc -l < "$P/oracle.txt") lines"
  exit
fi

mkdir -p "$O"
rm -rf "$O"/part*
LIBS=("$@"); [[ $# -gt 0 ]] || LIBS=("$B/work/gpath.so")
python3 "$N/conform/gen.py" "$O" "${LIBS[@]}"
: > "$O/oracle.txt"; : > "$O/oracle2.txt"; : > "$O/translated.txt"
ls -d "$O"/part* > /dev/null 2>&1 || exit 0  # every instruction was tested before
clang++ -std=c++20 -O2 -I$S/build/wasm/images/static-jdk/include -I$S/build/wasm/images/static-jdk/include/linux -I"$N/rt" -I"$B/elfconv/backend/remill/include" -Wno-deprecated-declarations \
  -c "$N/rt/ecv_rt.cpp" -o "$O/rt-x86_64.o"
export O
ls -d "$O"/part* | sort -V | xargs -P "${JOBS:-3}" -I{} "$0" --part {}
for f in oracle oracle2 translated; do
  for p in $(ls -d "$O"/part* | sort -V); do cat "$p/$f.txt"; rm "$p/$f.txt"; done > "$O/$f.txt"
done

#!/usr/bin/env bash
# stack.py against functions that change stacks in each way we know, and against what only looks like it (test/stack/),
# the C ones at every optimization level. Only translates the question, not the code: a second or two.
set -euo pipefail
N=$(cd "$(dirname "$0")/.." && pwd); T=$(cd "$N/../.." && pwd)/build/nativelib/c/stack
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}/toolchains/llvm/prebuilt/linux-x86_64
mkdir -p "$T"; r=0
for o in O0 O1 O2 O3 Oz "O2 -fomit-frame-pointer" "O1 -mbranch-protection=standard"; do
  so=$T/${o// /}.so
  "$NDK/bin/clang++" --target=aarch64-linux-android30 -$o -fPIC -shared -Wno-everything "$N"/test/stack/{asm.S,cc.cpp} -o "$so"
  python3 "$N/funcs.py" "$so" > "$so.funcs"
  python3 "$N/eh.py" "$so" "$so.funcs" > "$so.eh" 2> /dev/null || true
  python3 - "$o" "$so.funcs" "$so.eh" <<'PY' || r=1
import sys
names = {int(a, 16): n for n, a in map(str.split, open(sys.argv[2]))}
got = {names[int(l.split()[1], 16)] for l in open(sys.argv[3]) if l.startswith("switch")}
want = {n for n in names.values() if n.startswith("leave_")}
assert len(want) > 10, "the test's functions are not in the library"
missed, wrong = sorted(want - got), sorted(got - want)
print("%-32s %d of %d reported, %d others cleared%s%s" % (
    "-" + sys.argv[1], len(want & got), len(want), len(names) - len(want) - len(wrong),
    "; MISSED " + " ".join(missed) if missed else "", "; WRONGLY REPORTED " + " ".join(wrong) if wrong else ""))
sys.exit(bool(missed or wrong))
PY
done
exit $r

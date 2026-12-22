#!/usr/bin/env bash
# JIT-compiled frames through a snapshot (bytecode_jit.hpp, SNAPSHOTS): probes/SnapProbe parks its threads
# (one waiting 40 calls deep, a pool thread, main in Snap.take) with every method compiled, snapshots, and
# goes on in a new process. SnapLocks does it holding monitors. Their
# answers must be the same as a run with no snapshot and no JIT.
#   jit/test/snap.sh [site] [extra JVM flags...]     (default out/snap-jit; flags: -Djit.eager=true -Daot.off=true)
set -uo pipefail
S="$(cd "$(dirname "$0")/../.." && pwd)"
SITE="${1:-$S/out/snap-jit}"; shift || true
FLAGS=("$@"); [ ${#FLAGS[@]} -eq 0 ] && FLAGS=(-Djit.eager=true -Daot.off=true)
B="$S/build/jit-test/snap"
mkdir -p "$B"
"$S/deps/jdk-27.0.1.1+4/bin/javac" -d "$B" "$S/probes/Snap.java" "$S/probes/SnapProbe.java" "$S/jit/test/SnapLocks.java" || exit 2
# Answers that do not depend on the snapshot (its own line and the thread count do).
answers() { grep -E '^(state sum|class stamp|waiter saw|string hash|lock:)' "$1"; }
fail=0
for c in SnapProbe SnapLocks; do
  node "$S/snap/jvm-node.js" run "$SITE" "$B" -cp /work/host "$c" > "$B/$c.plain.txt" 2>&1
  node "$S/snap/jvm-node.js" snapshot "$SITE" "$B" "$B/jit.snap" -Djit=true -XX:+UseSerialGC "${FLAGS[@]}" -cp /work/host "$c" snap > "$B/$c.taken.txt" 2>&1
  echo "snapshot: $(ls -la "$B/jit.snap" 2>/dev/null | awk '{print $5}') bytes"
  # The second restore as on a machine with a weaker memory order than the one that took the snapshot: whatever the
  # snapshot holds, fences from the start, and every thread asks before it resumes (jit_order.inline.hpp).
  for weak in "" 1; do
    WJASM_WEAK_MEMORY=$weak node "$S/snap/jvm-node.js" restore "$SITE" "$B" "$B/jit.snap" > "$B/$c.restored$weak.txt" 2>&1
    grep -E 'Snap.take' "$B/$c.restored$weak.txt"
    if [ -n "$(answers "$B/$c.plain.txt")" ] && diff <(answers "$B/$c.plain.txt") <(answers "$B/$c.restored$weak.txt"); then
      echo "$c restored with JIT frames${weak:+, weak memory}: the same answers as a plain run"
    else
      echo "$c DIFFERENT (build/jit-test/snap/*.txt)"; tail -15 "$B/$c.restored$weak.txt"; fail=1
    fi
  done
  threads=$(sed -n 's/.*restore: \([0-9]*\) threads resumed.*/\1/p' "$B/$c.restored1.txt")
  asked=$(grep -c 'asks its memory order: was 1, forced to 1' "$B/$c.restored1.txt")
  if grep -q 'restored: weak memory was 0, now 1' "$B/$c.restored1.txt" && [ -n "$threads" ] && [ "$asked" = "$threads" ] && ! grep -q 'order: was 0' "$B/$c.restored1.txt"; then
    echo "$c: the snapshot said x86's order; $asked of $threads threads asked, fences from the start"
  else
    echo "$c: memory order not asked by each thread ($asked of $threads)"; grep '\[jit\]' "$B/$c.restored1.txt"; fail=1
  fi
  [ $fail = 0 ] && rm -f "$B/jit.snap"
done
exit $fail

#!/usr/bin/env bash
# JIT-compiled frames through a snapshot (bytecode_jit.hpp, SNAPSHOTS): probes/SnapProbe parks its threads
# (one waiting 40 calls deep, a pool thread, main in Snap.take) with every method compiled, snapshots, and
# goes on in a new process. Its answers must be the same as a run with no snapshot and no JIT.
#   jit/test/snap.sh [site] [extra JVM flags...]     (default out/snap-jit; flags: -Djit.eager=true -Daot.off=true)
set -uo pipefail
S="$(cd "$(dirname "$0")/../.." && pwd)"
SITE="${1:-$S/out/snap-jit}"; shift || true
FLAGS=("$@"); [ ${#FLAGS[@]} -eq 0 ] && FLAGS=(-Djit.eager=true -Daot.off=true)
B="$S/build/jit-test/snap"
mkdir -p "$B"
"$S/deps/jdk-27.0.1.1+4/bin/javac" -d "$B" "$S/probes/Snap.java" "$S/probes/SnapProbe.java" "$S/jit/test/JitSnapCalls.java" || exit 2
# Answers that do not depend on the snapshot (its own line and the thread count do).
answers() { grep -E '^(state sum|class stamp|waiter saw|string hash)' "$1"; }
node "$S/snap/jvm-node.js" run "$SITE" "$B" -cp /work/host SnapProbe > "$B/plain.txt" 2>&1
node "$S/snap/jvm-node.js" snapshot "$SITE" "$B" "$B/jit.snap" -Djit=true -XX:+UseSerialGC "${FLAGS[@]}" -cp /work/host SnapProbe snap > "$B/taken.txt" 2>&1
echo "snapshot: $(ls -la "$B/jit.snap" 2>/dev/null | awk '{print $5}') bytes"
node "$S/snap/jvm-node.js" restore "$SITE" "$B" "$B/jit.snap" > "$B/restored.txt" 2>&1
grep -E 'Snap.take' "$B/restored.txt"
if [ -n "$(answers "$B/plain.txt")" ] && diff <(answers "$B/plain.txt") <(answers "$B/restored.txt"); then
  echo "restored with JIT frames: the same answers as a plain run"; rm -f "$B/jit.snap"
else
  echo "DIFFERENT (build/jit-test/snap/*.txt)"; tail -15 "$B/restored.txt"; exit 1
fi
# Calls between compiled methods (JitSnapCalls), all compiled, then compiled when hot, then made by the VM.
for how in "${FLAGS[*]}" "-Djit.threshold=20 -Daot.off=true" "-Djit.eager=true -Daot.off=true -Djit.direct=false"; do
  node "$S/snap/jvm-node.js" run "$SITE" "$B" -cp /work/host JitSnapCalls > "$B/calls.txt" 2>&1
  # shellcheck disable=SC2086
  node "$S/snap/jvm-node.js" snapshot "$SITE" "$B" "$B/calls.snap" -Djit=true -XX:+UseSerialGC $how -cp /work/host JitSnapCalls snap > "$B/calls-taken.txt" 2>&1
  timeout 120 node "$S/snap/jvm-node.js" restore "$SITE" "$B" "$B/calls.snap" > "$B/calls-restored.txt" 2>&1
  rm -f "$B/calls.snap"
  calls() { grep -aE '^(thread|after) ' "$1"; }
  if [ "$(calls "$B/calls.txt" | wc -l)" = 14 ] && diff <(calls "$B/calls.txt") <(calls "$B/calls-restored.txt") > "$B/calls.diff"; then
    echo "JitSnapCalls ($how): the same answers as a plain run"
  else
    echo "JitSnapCalls ($how): DIFFERENT (build/jit-test/snap/calls*.txt)"; tail -15 "$B/calls-restored.txt"; exit 1
  fi
done

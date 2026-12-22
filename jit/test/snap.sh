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
jvm() { timeout -k 10 "${SNAP_TIMEOUT:-120}" node "$S/snap/jvm-node.js" "$@"; }  # a thread that never parks fails, and does not hang
"$S/deps/jdk-27.0.1.1+4/bin/javac" -d "$B" "$S/probes/Snap.java" "$S/probes/SnapProbe.java" || exit 2
# Answers that do not depend on the snapshot (its own line and the thread count do).
answers() { grep -E '^(state sum|class stamp|waiter saw|string hash)' "$1"; }
jvm run "$SITE" "$B" -cp /work/host SnapProbe > "$B/plain.txt" 2>&1
rm -f "$B"/*.snap
jvm snapshot "$SITE" "$B" "$B/jit.snap" -Djit=true "${FLAGS[@]}" -cp /work/host SnapProbe snap > "$B/taken.txt" 2>&1
echo "snapshot: $(ls -la "$B/jit.snap" 2>/dev/null | awk '{print $5}') bytes"
jvm restore "$SITE" "$B" "$B/jit.snap" > "$B/restored.txt" 2>&1
grep -E 'Snap.take' "$B/restored.txt"
if [ -n "$(answers "$B/plain.txt")" ] && diff <(answers "$B/plain.txt") <(answers "$B/restored.txt"); then
  echo "restored with JIT frames: the same answers as a plain run"; rm -f "$B/jit.snap"
else
  echo "DIFFERENT (build/jit-test/snap/*.txt)"; tail -15 "$B/restored.txt"; exit 1
fi
# Threads parked in loops they entered interpreted and run in compiled code (JitProbeOsr), and gone on after.
"$S/deps/jdk-27.0.1.1+4/bin/javac" -d "$B" "$S/probes/Snap.java" "$S/jit/test/JitProbeOsr.java" || exit 2
want=$("$S/deps/jdk-27.0.1.1+4/bin/java" -cp "$B" JitProbeOsr plain 2>/dev/null)
# looped LEAST options...: at least LEAST of the loops in compiled code.
looped() {
  local least="$1"; shift
  jvm snapshot "$SITE" "$B" "$B/osr.snap" -XX:+UseSerialGC -Daot.off=true -Djit.log=true "$@" -cp /work/host JitProbeOsr snap > "$B/osr-taken.txt" 2>&1 ||
    { echo "NO SNAPSHOT with $* (exit $?; build/jit-test/snap/osr-taken.txt)"; tail -5 "$B/osr-taken.txt"; exit 1; }
  jvm restore "$SITE" "$B" "$B/osr.snap" > "$B/osr-restored.txt" 2>&1
  local loops=$(grep -acE '^\[jit\] compiled JitProbeOsr\.(waits|spins|snapshot)\(.*, entered at' "$B/osr-taken.txt")
  if [ "$loops" -ge "$least" ] && [ -n "$want" ] && grep -qxF "$want" "$B/osr-restored.txt" && grep -q 'Snap.take() = 1' "$B/osr-restored.txt"; then
    echo "restored in 3 running loops, $loops compiled: the same answers as the host JVM's"; rm -f "$B/osr.snap"
  else
    echo "DIFFERENT ($loops loops compiled, $*; build/jit-test/snap/osr-*.txt); wanted: $want"; tail -15 "$B/osr-restored.txt"; exit 1
  fi
}
looped 3 -Djit=true -Djit.threshold=1000
looped 0 -Djit=false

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
jvm() { timeout -k 10 "${SNAP_TIMEOUT:-120}" node "$S/snap/jvm-node.js" "$@"; }  # a thread that never parks fails, and does not hang
"$S/deps/jdk-27.0.1.1+4/bin/javac" -d "$B" "$S/probes/Snap.java" "$S/probes/SnapProbe.java" "$S/jit/test/SnapLocks.java" || exit 2
# Answers that do not depend on the snapshot (its own line and the thread count do).
answers() { grep -E '^(state sum|class stamp|waiter saw|string hash|lock:)' "$1"; }
fail=0
rm -f "$B"/*.snap
for c in SnapProbe SnapLocks; do
  jvm run "$SITE" "$B" -cp /work/host "$c" > "$B/$c.plain.txt" 2>&1
  jvm snapshot "$SITE" "$B" "$B/jit.snap" -Djit=true -XX:+UseSerialGC "${FLAGS[@]}" -cp /work/host "$c" snap > "$B/$c.taken.txt" 2>&1
  echo "snapshot: $(ls -la "$B/jit.snap" 2>/dev/null | awk '{print $5}') bytes"
  # The second restore as on a machine with a weaker memory order than the one that took the snapshot: whatever the
  # snapshot holds, fences from the start, and every thread asks before it resumes (jit_order.inline.hpp).
  for weak in "" 1; do
    WJASM_WEAK_MEMORY=$weak jvm restore "$SITE" "$B" "$B/jit.snap" > "$B/$c.restored$weak.txt" 2>&1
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
# Threads parked in loops they entered interpreted and run in compiled code (JitProbeOsr), and gone on after.
"$S/deps/jdk-27.0.1.1+4/bin/javac" -d "$B" "$S/probes/Snap.java" "$S/jit/test/JitProbeOsr.java" || exit 2
want=$("$S/deps/jdk-27.0.1.1+4/bin/java" -cp "$B" JitProbeOsr plain 2>/dev/null)
# looped LEAST options...: at least LEAST of the loops in compiled code.
looped() {
  local least="$1"; shift
  jvm snapshot "$SITE" "$B" "$B/osr.snap" -XX:+UseSerialGC -Daot.off=true -Djit.log=true "$@" -cp /work/host JitProbeOsr snap > "$B/osr-taken.txt" 2>&1 ||
    { echo "NO SNAPSHOT with $* (exit $?; build/jit-test/snap/osr-taken.txt)"; tail -5 "$B/osr-taken.txt"; exit 1; }
  jvm restore "$SITE" "$B" "$B/osr.snap" > "$B/osr-restored.txt" 2>&1
  WJASM_WEAK_MEMORY=1 jvm restore "$SITE" "$B" "$B/osr.snap" > "$B/osr-restored1.txt" 2>&1
  local threads=$(sed -n 's/.*restore: \([0-9]*\) threads resumed.*/\1/p' "$B/osr-restored1.txt") asked=$(grep -c 'asks its memory order: was 1, forced to 1' "$B/osr-restored1.txt")
  if ! grep -qxF "$want" "$B/osr-restored1.txt" || [ -z "$threads" ] || [ "$threads" != "$asked" ]; then
    echo "DIFFERENT with weak memory ($asked of $threads threads asked, $*)"; tail -15 "$B/osr-restored1.txt"; exit 1
  fi
  local loops=$(grep -acE '^\[jit\] compiled JitProbeOsr\.(waits|spins|snapshot)\(.*, entered at' "$B/osr-taken.txt")
  if [ "$loops" -ge "$least" ] && [ -n "$want" ] && grep -qxF "$want" "$B/osr-restored.txt" && grep -q 'Snap.take() = 1' "$B/osr-restored.txt"; then
    echo "restored in 3 running loops, $loops compiled: the same answers as the host JVM's"; rm -f "$B/osr.snap"
  else
    echo "DIFFERENT ($loops loops compiled, $*; build/jit-test/snap/osr-*.txt); wanted: $want"; tail -15 "$B/osr-restored.txt"; exit 1
  fi
}
looped 3 -Djit=true -Djit.threshold=1000
looped 0 -Djit=false
# Calls between compiled methods (JitSnapCalls), all compiled, then compiled when hot, then made by the VM.
"$S/deps/jdk-27.0.1.1+4/bin/javac" -d "$B" "$S/probes/Snap.java" "$S/jit/test/JitSnapCalls.java" "$S/jit/test/JitSnapThrow.java" "$S/jit/test/JitSnapReceivers.java" || exit 2
# Then exceptions that leave synchronized methods parked in a call: their locks are free afterwards (JitSnapThrow).
# And calls with their usual callee in place, seen before the snapshot and compiled after it (JitSnapReceivers).
for c in JitSnapCalls JitSnapThrow JitSnapReceivers; do
  jvm run "$SITE" "$B" -cp /work/host "$c" > "$B/$c.plain.txt" 2>&1
  for how in "${FLAGS[*]}" "-Djit.threshold=20 -Daot.off=true" "-Djit.eager=true -Daot.off=true -Djit.direct=false"; do
    # shellcheck disable=SC2086
    jvm snapshot "$SITE" "$B" "$B/calls.snap" -Djit=true -XX:+UseSerialGC $how -cp /work/host "$c" snap > "$B/$c.taken.txt" 2>&1
    jvm restore "$SITE" "$B" "$B/calls.snap" > "$B/$c.restored.txt" 2>&1
    rm -f "$B/calls.snap"
    calls() { grep -aE '^(thread|after) ' "$1"; }
    want=14; [ "$c" = JitSnapThrow ] && want=9; [ "$c" = JitSnapReceivers ] && want=12
    if [ "$(calls "$B/$c.plain.txt" | wc -l)" = $want ] && diff <(calls "$B/$c.plain.txt") <(calls "$B/$c.restored.txt") > "$B/$c.diff"; then
      echo "$c ($how): the same answers as a plain run"
    else
      echo "$c ($how): DIFFERENT (build/jit-test/snap/$c.*.txt)"; tail -15 "$B/$c.restored.txt"; fail=1
    fi
  done
done
exit $fail

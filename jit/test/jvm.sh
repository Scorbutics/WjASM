#!/usr/bin/env bash
# The JIT in the JVM, against the host JVM: each probe class run by the host's java, then by the JIT
# site with every JitProbe* method compiled (-Djit=true -Djit.eager=true -Djit.only=JitProbe); the answers must be the same.
#   jit/test/jvm.sh [site]        (default out/snap-jit)
# JIT_PROPS: more JVM options, e.g. "-Daot.off=true -Djit.only=" (no AOT code; the JDK's methods compiled too).
# The runs are independent and go JOBS at a time (default: the processors, 4 at most).
set -uo pipefail
S="$(cd "$(dirname "$0")/../.." && pwd)"
SITE="${1:-$S/out/snap-jit}"
B="$S/build/jit-test"
JDK="${JDK:-$S/deps/jdk-27.0.1.1+4}"; export PATH="$JDK/bin:$PATH"
export LC_ALL=C.UTF-8  # the answers hold more than ASCII, which the host JVM prints as its locale says
N=$(nproc); JOBS="${JOBS:-$((N < 4 ? N : 4))}"
mkdir -p "$B"
EXPORTS="--add-exports=java.base/jdk.internal.misc=ALL-UNNAMED"  # JitProbeIntrinsics' Unsafe
javac -nowarn $EXPORTS -d "$B" "$S/probes/Snap.java" "$S"/jit/test/JitProbe*.java || exit 2
# probe CLASS NAME LABEL options...: compared with CLASS.host.txt; its report in NAME.report
probe() {
  local c="$1" n="$2" label="$3"; shift 3
  timeout -k 10 "${JVM_TIMEOUT:-300}" node "$S/snap/jvm-node.js" run "$SITE" "$B" -Duser.language=en -Duser.country=US -Djit=true -XX:+UseSerialGC "$@" \
    ${JIT_LOG:+-Djit.log=true} ${JIT_PROPS:-} -cp /work/host "$c" > "$B/$n.jit.txt" 2> "$B/$n.jit.err"
  if [[ -s "$B/$c.host.txt" ]] && diff -a "$B/$c.host.txt" "$B/$n.jit.txt" > "$B/$n.diff"; then
    echo "$label: $(wc -l < "$B/$c.host.txt") answers, all the host JVM's"
  else
    echo "$label: $(grep -ac '^<' "$B/$n.diff") answers differ (build/jit-test/$n.diff); stderr:"
    head -20 "$B/$n.jit.err"; return 1
  fi
}
for c in JitProbe JitProbeObjects JitProbeHot JitProbeOsr JitProbeAlloc JitProbeIntrinsics; do
  java $EXPORTS -Duser.language=en -Duser.country=US -cp "$B" "$c" > "$B/$c.host.txt" 2>&1
done
for c in JitProbeHandleNull JitProbeHandleGc; do
  java -cp "$B" "$c" > "$B/$c.host.txt" 2> /dev/null
done
names=(); pids=()
start() {
  while (( $(jobs -rp | wc -l) >= JOBS )); do wait -n; done
  probe "$@" > "$B/$2.report" & pids+=($!); names+=("$2")
}
for c in JitProbe JitProbeObjects; do start "$c" "$c" "$c" -Djit.eager=true -Djit.only=JitProbe; done
# The code for what is resolved (calls, casts, allocation, ...): compiled hot, once it is. Then without it.
for how in jit.inline=true jit.callees=false jit.inline=false; do
  start JitProbeHot "JitProbeHot.$how" "JitProbeHot ($how)" -Djit.threshold=20 -Djit.only=JitProbeHot "-D$how"
done
# Method handles on a null receiver: the exception from every kind, and a collection that meets it.
start JitProbeHandleNull JitProbeHandleNull JitProbeHandleNull -Djit.threshold=20
start JitProbeHandleGc JitProbeHandleGc JitProbeHandleGc -XX:+UseSerialGC -Xmn2m
# Allocation, stores and monitors in place, and each through the helpers.
start JitProbeAlloc JitProbeAlloc "JitProbeAlloc" -Djit.threshold=20 -Djit.only=JitProbeAlloc
start JitProbeAlloc JitProbeAlloc.off "JitProbeAlloc (stores, arrays, locks off)" -Djit.threshold=20 -Djit.only=JitProbeAlloc -Djit.stores=false -Djit.arrays=false -Djit.locks=false
# As on a machine with a weaker memory order than x86's (jit_order.inline.hpp): every barrier a fence.
WJASM_WEAK_MEMORY=1 start JitProbeAlloc JitProbeAlloc.weak "JitProbeAlloc (weak memory)" -Djit.threshold=20 -Djit.only=JitProbeAlloc
# The default collector is G1, with which a reference's store always goes through the VM; bench/ and the page use Serial.
start JitProbeHot "JitProbeHot.g1" "JitProbeHot (G1)" -XX:-UseSerialGC -XX:+UseG1GC -Djit.threshold=20 -Djit.only=JitProbeHot
start JitProbeAlloc "JitProbeAlloc.g1" "JitProbeAlloc (G1)" -XX:-UseSerialGC -XX:+UseG1GC -Djit.threshold=20 -Djit.only=JitProbeAlloc
# JDK methods with a fixed meaning and volatile fields: in place and as C functions, then as calls.
for how in jit.intrinsics=true jit.loops=false jit.arraycopy=false jit.volatile=false jit.writes=false jit.intrinsics=false; do
  start JitProbeIntrinsics "JitProbeIntrinsics.$how" "JitProbeIntrinsics ($how)" $EXPORTS -Djit.threshold=20 -Djit.only=JitProbeIntrinsics "-D$how"
done
start JitProbeIntrinsics "JitProbeIntrinsics.g1" "JitProbeIntrinsics (G1)" $EXPORTS -XX:-UseSerialGC -XX:+UseG1GC -Djit.threshold=20 -Djit.only=JitProbeIntrinsics
# A running loop taken into compiled code, soon and at the usual count; and left in the interpreter.
for how in jit.threshold=130 jit.threshold=4000 jit.osr=false; do
  start JitProbeOsr "JitProbeOsr.$how" "JitProbeOsr ($how)" -XX:+UseSerialGC -Djit.only=JitProbeOsr "-D$how"
done
fail=0
for i in "${!pids[@]}"; do wait "${pids[$i]}" || fail=1; cat "$B/${names[$i]}.report"; done
exit $fail

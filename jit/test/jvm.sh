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
HOST=-XX:-OmitStackTraceInFastThrow  # else C2 may throw a hot exception without its stack trace, which WjASM never does
EXPORTS="--add-exports=java.base/jdk.internal.misc=ALL-UNNAMED"  # JitProbeIntrinsics' Unsafe
javac -nowarn $EXPORTS -d "$B" "$S/probes/Snap.java" "$S"/jit/test/JitProbe*.java "$S/jit/test/HeldMonitor.java" "$S/jit/test/SpinGc.java" || exit 2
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
for c in JitProbe JitProbeObjects JitProbeUnresolved JitProbeHot JitProbeCalls JitProbeFirst JitProbeOverflow JitProbeNull JitProbeOsr JitProbeAlloc JitProbeIntrinsics JitProbeReceivers JitProbeThreads JitProbeRefused JitProbeControl; do
  java $HOST $EXPORTS -Duser.language=en -Duser.country=US -cp "$B" "$c" > "$B/$c.host.txt" 2>&1
done
for c in JitProbeHandleNull JitProbeHandleGc HeldMonitor SpinGc; do
  java $HOST -cp "$B" "$c" > "$B/$c.host.txt" 2> /dev/null
done
printf 'Premain-Class: JitProbeRedefine\nCan-Redefine-Classes: true\n' > "$B/redefine.txt"
jar cfm "$B/redefine.jar" "$B/redefine.txt" -C "$B" JitProbeRedefine.class || exit 2
java -javaagent:"$B/redefine.jar" -cp "$B" JitProbeRedefine > "$B/JitProbeRedefine.host.txt" 2> /dev/null
names=(); pids=()
start() {
  while (( $(jobs -rp | wc -l) >= JOBS )); do wait -n; done
  probe "$@" > "$B/$2.report" & pids+=($!); names+=("$2")
}
for c in JitProbe JitProbeObjects JitProbeUnresolved; do start "$c" "$c" "$c" -Djit.eager=true -Djit.only=JitProbe; done
# The code for what is resolved (calls, casts, allocation, ...): compiled hot, once it is. Then without it.
for how in jit.inline=true jit.callees=false jit.inline=false; do
  start JitProbeHot "JitProbeHot.$how" "JitProbeHot ($how)" -Djit.threshold=20 -Djit.only=JitProbeHot "-D$how"
done
# Method handles on a null receiver: the exception from every kind, and a collection that meets it.
start JitProbeHandleNull JitProbeHandleNull JitProbeHandleNull -Djit.threshold=20
start JitProbeHandleNull JitProbeHandleNull.eager "JitProbeHandleNull (all compiled)" -Djit.eager=true -Daot.off=true
start JitProbeHandleNull JitProbeHandleNull.direct "JitProbeHandleNull (jit.direct=false)" -Djit.threshold=20 -Djit.direct=false
start JitProbeHandleGc JitProbeHandleGc.hot "JitProbeHandleGc (compiled)" -Xmn2m -Djit.threshold=20 -Daot.off=true
for how in true false; do start SpinGc "SpinGc.$how" "SpinGc (jit=$how)" "-Djit=$how"; done
# Bytecode that returns with a monitor held.
for how in true false; do start HeldMonitor "HeldMonitor.$how" "HeldMonitor (jit.direct=$how)" -Djit.threshold=20 "-Djit.direct=$how"; done
start JitProbeHandleGc JitProbeHandleGc JitProbeHandleGc -XX:+UseSerialGC -Xmn2m
# A null in a small callee compiled in its caller's code, wherever it came from.
for how in jit.writes=true jit.writes=false jit.callees=false; do
  start JitProbeNull "JitProbeNull.$how" "JitProbeNull ($how)" -Djit.threshold=20 -Djit.only=JitProbeNull "-D$how"
done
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
for how in jit.threshold=130 jit.threshold=4000 jit.osr=false "jit.threshold=130 -Djit.direct=false"; do
  # shellcheck disable=SC2086
  start JitProbeOsr "JitProbeOsr.${how// /}" "JitProbeOsr ($how)" -Djit.only=JitProbeOsr -D$how
done
# Jumps, loops, switches, and references kept in wasm locals: each off, and with methods compiled at once or loops entered.
for how in jit.threshold=20 jit.refs=false jit.jumps=false jit.nests=false jit.eager=true "jit.threshold=130 -Djit.osr=true" "jit.callees=false -Djit.direct=false"; do
  # shellcheck disable=SC2086
  start JitProbeControl "JitProbeControl.${how// /}" "JitProbeControl ($how)" -Djit.threshold=20 -Djit.only=JitProbeControl -Xmn1m -D$how
done
# Calls between compiled methods, and with each part of them off.
for how in jit.refs=false jit.jumps=false jit.nests=false jit.direct=true jit.direct=false jit.interfaces=false jit.handles=false jit.sync=false; do
  start JitProbeCalls "JitProbeCalls.$how" "JitProbeCalls ($how)" -Djit.threshold=20 -Djit.only=JitProbeCalls "-D$how"
done
# The usual callee of a virtual or interface call in place of it; soon, later, and not.
for how in jit.threshold=20 jit.threshold=300 "jit.threshold=20 -Djit.receivers=false" "jit.threshold=100 -XX:-UseSerialGC -XX:+UseG1GC"; do
  # shellcheck disable=SC2086
  start JitProbeReceivers "JitProbeReceivers.${how// /}" "JitProbeReceivers ($how)" -Xmn2m -Daot.off=true -D$how
done
# Classes redefined under compiled callers: by the probe itself, an agent.
start JitProbeRedefine JitProbeRedefine "JitProbeRedefine" -Djit.threshold=300 -Daot.off=true -Djit.log=true -javaagent:/work/host/redefine.jar
# Overflows in compiled code, the wasm engine having optimised it or not yet (warm: compiled before the first one. A deep
# recursion that is still interpreted can end the wasm engine's stack first, whatever the JIT does).
for t in 20 4000; do start JitProbeOverflow "JitProbeOverflow.$t" "JitProbeOverflow (jit.threshold=$t)" "-Djit.threshold=$t" -Dwarm=6000; done
start JitProbeFirst JitProbeFirst JitProbeFirst -Djit.threshold=20 -Djit.only=JitProbeFirst -Djit.log=true
# Threads: what a worker has, modules taken many at a time; then an engine that refuses each thread's modules after so
# many, and a limit on the code: what is not compiled is interpreted, the answers are the same.
T="-Djit.threshold=20 -Djit.only=JitProbe -Djit.log=true"
# shellcheck disable=SC2086
{
start JitProbeThreads JitProbeThreads JitProbeThreads $T
for n in 0 3 30; do
  WJASM_JIT_REFUSE=$n start JitProbeThreads "JitProbeThreads.refuse$n" "JitProbeThreads (refused after $n)" $T
  WJASM_JIT_REFUSE=$n start JitProbeCalls "JitProbeCalls.refuse$n" "JitProbeCalls (refused after $n)" $T
  WJASM_JIT_REFUSE=$n start JitProbeOsr "JitProbeOsr.refuse$n" "JitProbeOsr (refused after $n)" $T
  WJASM_JIT_REFUSE=$n start JitProbeReceivers "JitProbeReceivers.refuse$n" "JitProbeReceivers (refused after $n)" $T
done
WJASM_JIT_REFUSE=30 start JitProbeCalls JitProbeCalls.refuseVM "JitProbeCalls (refused after 30, jit.direct=false)" $T -Djit.direct=false
start JitProbeRefused JitProbeRefused JitProbeRefused -Xmn2m $T
for n in 1 2 3; do
  WJASM_JIT_REFUSE_OTHERS=$n start JitProbeRefused "JitProbeRefused.$n" "JitProbeRefused (threads after the first refused after $n)" -Xmn2m $T
done
start JitProbeThreads JitProbeThreads.limit "JitProbeThreads (1 MB of code)" $T -Djit.code=1
}
fail=0
for i in "${!pids[@]}"; do wait "${pids[$i]}" || fail=1; cat "$B/${names[$i]}.report"; done
# Two sites, one class: looked up once or twice, then the cache answers (10,000 calls).
looked=$(grep -ac 'interface call looked up in first' "$B/JitProbeFirst.jit.err")
if (( looked >= 1 && looked <= 20 )); then echo "JitProbeFirst: $looked calls looked up, the cache answered the others"
else echo "JitProbeFirst: $looked interface calls looked up, 1 to 20 expected"; fail=1; fi
# saw LOG LEAST TEXT: the run did go that way
saw() {
  local n; n=$(grep -ac "$3" "$B/$1.jit.err")
  if (( n >= $2 )); then echo "$1: \"$3\" $n times"; else echo "$1: \"$3\" $n times, at least $2 expected"; fail=1; fi
}
saw JitProbeThreads 10 "worker has .* modules already"
saw JitProbeThreads 6 "modules taken as one"
saw JitProbeThreads.refuse3 1 "no more methods are compiled: the browser refused"
saw JitProbeRedefine 1 "an agent may redefine classes"
if grep -aq "an agent may redefine classes" "$B/JitProbeRefused.jit.err"; then echo "JitProbeRefused: has no agent, and its calls are the VM's"; fail=1; fi
saw JitProbeRefused.1 1 "no room for more compiled code"
saw JitProbeThreads.limit 1 "no more methods are compiled: the limit"
exit $fail

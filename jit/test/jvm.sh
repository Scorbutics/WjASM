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
javac -d "$B" "$S"/jit/test/JitProbe*.java || exit 2
# probe CLASS NAME LABEL options...: compared with CLASS.host.txt; its report in NAME.report
probe() {
  local c="$1" n="$2" label="$3"; shift 3
  node "$S/snap/jvm-node.js" run "$SITE" "$B" -Duser.language=en -Duser.country=US -Djit=true -XX:+UseSerialGC "$@" \
    ${JIT_LOG:+-Djit.log=true} ${JIT_PROPS:-} -cp /work/host "$c" > "$B/$n.jit.txt" 2> "$B/$n.jit.err"
  if [[ -s "$B/$c.host.txt" ]] && diff -a "$B/$c.host.txt" "$B/$n.jit.txt" > "$B/$n.diff"; then
    echo "$label: $(wc -l < "$B/$c.host.txt") answers, all the host JVM's"
  else
    echo "$label: $(grep -ac '^<' "$B/$n.diff") answers differ (build/jit-test/$n.diff); stderr:"
    head -20 "$B/$n.jit.err"; return 1
  fi
}
for c in JitProbe JitProbeObjects JitProbeUnresolved JitProbeHot JitProbeCalls JitProbeFirst JitProbeOverflow; do
  java -Duser.language=en -Duser.country=US -cp "$B" "$c" > "$B/$c.host.txt" 2>&1
done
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
# The default collector is G1, with which a reference's store always goes through the VM; bench/ and the page use Serial.
start JitProbeHot "JitProbeHot.g1" "JitProbeHot (G1)" -XX:-UseSerialGC -XX:+UseG1GC -Djit.threshold=20 -Djit.only=JitProbeHot
# Calls between compiled methods, and with each part of them off.
for how in jit.direct=true jit.direct=false jit.interfaces=false jit.handles=false jit.sync=false; do
  start JitProbeCalls "JitProbeCalls.$how" "JitProbeCalls ($how)" -Djit.threshold=20 -Djit.only=JitProbeCalls "-D$how"
done
# Overflows in compiled code, the wasm engine having optimised it or not yet (warm: compiled before the first one. A deep
# recursion that is still interpreted can end the wasm engine's stack first, whatever the JIT does).
for t in 20 4000; do start JitProbeOverflow "JitProbeOverflow.$t" "JitProbeOverflow (jit.threshold=$t)" "-Djit.threshold=$t" -Dwarm=6000; done
start JitProbeFirst JitProbeFirst JitProbeFirst -Djit.threshold=20 -Djit.only=JitProbeFirst -Djit.log=true
fail=0
for i in "${!pids[@]}"; do wait "${pids[$i]}" || fail=1; cat "$B/${names[$i]}.report"; done
# Two sites, one class: looked up once or twice, then the cache answers (10,000 calls).
looked=$(grep -ac 'interface call looked up in first' "$B/JitProbeFirst.jit.err")
if (( looked >= 1 && looked <= 20 )); then echo "JitProbeFirst: $looked calls looked up, the cache answered the others"
else echo "JitProbeFirst: $looked interface calls looked up, 1 to 20 expected"; fail=1; fi
exit $fail

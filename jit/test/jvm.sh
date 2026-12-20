#!/usr/bin/env bash
# The JIT in the JVM, against the host JVM: each probe class run by the host's java, then by the JIT
# site with every JitProbe* method compiled (-Djit=true -Djit.eager=true -Djit.only=JitProbe); the answers must be the same.
#   jit/test/jvm.sh [site]        (default out/snap-jit)
# JIT_PROPS: more JVM options, e.g. "-Daot.off=true -Djit.only=" (no AOT code; the JDK's methods compiled too).
set -uo pipefail
S="$(cd "$(dirname "$0")/../.." && pwd)"
SITE="${1:-$S/out/snap-jit}"
B="$S/build/jit-test"
JDK="${JDK:-$S/deps/jdk-27.0.1.1+4}"; export PATH="$JDK/bin:$PATH"
mkdir -p "$B"
javac -d "$B" "$S"/jit/test/JitProbe*.java || exit 2
fail=0
for c in JitProbe JitProbeObjects; do
  java -Duser.language=en -Duser.country=US -cp "$B" "$c" > "$B/$c.host.txt" 2>&1
  node "$S/snap/jvm-node.js" run "$SITE" "$B" -Duser.language=en -Duser.country=US -Djit=true -Djit.eager=true -Djit.only=JitProbe \
    ${JIT_LOG:+-Djit.log=true} ${JIT_PROPS:-} -cp /work/host "$c" > "$B/$c.jit.txt" 2> "$B/$c.jit.err"
  if diff "$B/$c.host.txt" "$B/$c.jit.txt" > "$B/$c.diff"; then
    echo "$c: $(wc -l < "$B/$c.host.txt") answers, all the host JVM's"
  else
    fail=1
    echo "$c: $(grep -c '^<' "$B/$c.diff") answers differ (build/jit-test/$c.diff); stderr:"
    head -20 "$B/$c.jit.err"
  fi
done
# The code for what is resolved (calls, casts, allocation, ...): compiled hot, once it is. Then without it.
java -Duser.language=en -Duser.country=US -cp "$B" JitProbeHot > "$B/JitProbeHot.host.txt" 2>&1
for how in "jit.inline=true" "jit.callees=false" "jit.inline=false"; do
  node "$S/snap/jvm-node.js" run "$SITE" "$B" -Duser.language=en -Duser.country=US -Djit=true -Djit.threshold=20 -Djit.only=JitProbeHot \
    -D$how ${JIT_LOG:+-Djit.log=true} ${JIT_PROPS:-} -cp /work/host JitProbeHot > "$B/JitProbeHot.jit.txt" 2> "$B/JitProbeHot.jit.err"
  if diff "$B/JitProbeHot.host.txt" "$B/JitProbeHot.jit.txt" > "$B/JitProbeHot.$how.diff"; then
    echo "JitProbeHot ($how): $(wc -l < "$B/JitProbeHot.host.txt") answers, all the host JVM's"
  else
    fail=1
    echo "JitProbeHot ($how): $(grep -c '^<' "$B/JitProbeHot.$how.diff") answers differ (build/jit-test/JitProbeHot.$how.diff); stderr:"
    head -20 "$B/JitProbeHot.jit.err"
  fi
done
exit $fail

#!/usr/bin/env bash
# Pipes through a snapshot (snap/web/pipes.js): what PipeProbe reads after a restore is what it reads with none.
#   snap/test-pipes/run.sh [site]      (default out/snap-android; about 15 s)
set -uo pipefail
S="$(cd "$(dirname "$0")/../.." && pwd)"
SITE="${1:-$S/out/snap-android}"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
javac --release 17 -d "$B" "$S/snap/test-pipes/PipeProbe.java" || exit 2
export JVM_PLUGIN="$S/snap/test-pipes/plugin.js"
want=$'pipe: before\npipe: after\npipe: last, end'
node "$S/snap/jvm-node.js" run "$SITE" "$B" -cp /work/host PipeProbe > "$B/plain.txt" 2>&1
[ "$(grep '^pipe:' "$B/plain.txt")" = "$want" ] || { echo "the plain run is wrong"; tail -15 "$B/plain.txt"; exit 1; }
node "$S/snap/jvm-node.js" snapshot "$SITE" "$B" "$B/p.snap" -cp /work/host PipeProbe > "$B/taken.txt" 2>&1 || { echo "no snapshot"; tail -15 "$B/taken.txt"; exit 1; }
timeout 60 node "$S/snap/jvm-node.js" restore "$SITE" "$B" "$B/p.snap" > "$B/restored.txt" 2>&1
[ "$(grep '^pipe:' "$B/restored.txt")" = "$want" ] || { echo "DIFFERENT after the restore"; tail -15 "$B/restored.txt"; exit 1; }
echo "pipes restored: the same answers as a plain run"

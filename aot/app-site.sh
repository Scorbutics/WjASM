#!/usr/bin/env bash
# A site compiled for ONE app: the base hot list (Compose, Robolectric, the JDK, motu's renderer: what every
# app runs) plus what THIS app still runs interpreted in a recorded lagoon session.
#
#   aot/app-site.sh <tag> <warm.nrp> <session.nrp> [base list] [base site]
#
#   warm.nrp     what the lagoon's snapshot is taken on (robo/warm-lagoon.nrp: its tour, ending in !snapshot).
#                Its work is the warm-up, already done in a snapshot: it is subtracted.
#   session.nrp  what a person does in the lagoon (robo/lagoon-session.nrp; recorded from the lagoon's page).
#   base list    the list the base site was built from (default aot/lists/hot-lagoon.list).
#   base site    the site both runs profile on (default out/snap-r). Only interpreted methods are counted
#                (-Dzero.profile), so what the base list already compiles does not show again.
#
# Produces out/aot/app-<tag>/ (profiles, the list, the generated C++) and the site out/snap-<tag>, with its
# .br copies. APP / CLASSPATH_FILE / WEBN (env.sh) name the app. SHARE (default 0.95): the part of the
# session's interpreted work the added methods cover; MAX (default 1000): at most that many methods
# added, the hottest first. A session whose work is a long tail (android-hello's: 170 methods cover half
# of it, 950 70%, 5,000 95%) would otherwise grow java.wasm by thousands of methods for a few % more.
#
# The build puts the generated C++ into deps/jdksrc's cpu/zero, which other builds share: it waits for
# any build running in this checkout to end first.
set -euo pipefail
S="$(cd "$(dirname "$0")/.." && pwd)"
TAG="$1"; WARM="$(realpath "$2")"; SESSION="$(realpath "$3")"
BASE_LIST="$(realpath "${4:-$S/aot/lists/hot-lagoon.list}")"; BASE_SITE="${5:-out/snap-r}"
SHARE=${SHARE:-0.95}; MAX=${MAX:-1000}
cd "$S"
. "$S/env.sh"
O="$S/out/aot/app-$TAG"; mkdir -p "$O"

# A build tool (by its program name, not by a command line that merely mentions one) working in this
# checkout: it may be reading cpu/zero, which step 4 rewrites.
building() {
  for pid in $(pgrep -x 'make|gmake|clang|clang\+\+|wasm-ld|wasm-opt|ccache' || true); do
    if tr '\0' ' ' < "/proc/$pid/cmdline" 2>/dev/null | grep -q -e "$S" -e jdksrc || [[ "$(readlink "/proc/$pid/cwd" 2>/dev/null)" == "$S"* ]]; then
      echo "$pid"; return 0
    fi
  done
  return 1
}

# 1. Profiles: the warm-up, and the session. Both end with a shutdown, which writes the profile.
# Written only when they change: a profile newer than its script is kept.
script() {  # script <recording> <out>
  grep -v '^!snapshot' "$1" > "$2.new"
  grep -q '"type":"shutdown"' "$2.new" || echo "{\"type\":\"shutdown\",\"seq\":$(( $(grep -c . "$2.new") + 1 ))}" >> "$2.new"
  if cmp -s "$2.new" "$2"; then rm -f "$2.new"; else mv "$2.new" "$2"; fi
}
script "$WARM" "$O/boot.nrp"
script "$SESSION" "$O/bench.nrp"
for n in boot bench; do
  [[ -s "$O/$n.prof" && "$O/$n.prof" -nt "$O/$n.nrp" && "$O/$n.prof" -nt "$CLASSPATH_FILE" ]] && continue
  echo "app-site: profiling $n on $BASE_SITE" >&2
  EXTRA_PROPS="-Dzero.profile=$O/$n.prof" DIRECT=1 NATIVE=1 PAGE=1 NODE_FLAGS=--no-warnings \
    timeout 3600 bash robo/run-node.sh run "$BASE_SITE" "$O/$n.nrp" > "$O/$n.out" 2> "$O/$n.err" \
    || { echo "app-site: the $n run failed: $O/$n.err" >&2; exit 1; }
  [[ -s "$O/$n.prof" ]] || { echo "app-site: the $n run wrote no profile" >&2; exit 1; }
done

# 2. The list: the base, then the methods covering SHARE of the session's interpreted work beyond the
# warm-up. Hidden classes ('#' in the name: lambdas, method handles) have no name to compile under.
python3 aot/hotlist.py "$SHARE" "$O/bench.prof" "$O/boot.prof" | grep -v '#' | head -n "$MAX" > "$O/session.list"
python3 - "$BASE_LIST" "$O/session.list" "$O/hot.list" <<'EOF'
import sys
base = [l.strip() for l in open(sys.argv[1]) if l.strip() and not l.startswith('#')]
seen = set(base)
new = [l.strip() for l in open(sys.argv[2]) if l.strip() and '#' not in l and l.strip() not in seen]
open(sys.argv[3], 'w').write('\n'.join(base + new) + '\n')
print(f"app-site: {len(base)} base + {len(new)} from the session = {len(base) + len(new)} methods", file=sys.stderr)
EOF

# 3. The C++ for them.
APPCP=$(grep -v "^$" "$CLASSPATH_FILE" | paste -sd:)
rm -rf "$O/gen"; mkdir -p "$O/gen"
build/host/images/jdk/bin/java -cp "$(cat aot/compiler/asm.classpath)" aot/compiler/AotCompiler.java \
  --jdk build/image-snap-q \
  --cp "build/robo-direct.jar:build/robo-patches.jar:$APPCP:build/direct-deps/android-all-instrumented-15-robolectric-14663667-2-i7.jar" \
  --methods "$O/hot.list" --out "$O/gen" --classes-dir out/aot/dump-d > "$O/compile.log" 2>&1 \
  || { tail -20 "$O/compile.log" >&2; exit 1; }
tail -3 "$O/compile.log" >&2

# 4. The site, and its compressed copies. Not while another build may be reading cpu/zero.
while pid=$(building); do echo "app-site: waiting for the build in $S (pid $pid) before rewriting cpu/zero" >&2; sleep 60; done
# The site, and its compressed copies (read back: this disk has returned bad reads).
bash aot/install-gen.sh "$O/gen" "snap-$TAG" > "$O/build.log" 2>&1 || { tail -20 "$O/build.log" >&2; exit 1; }
ENC=br KEEP=br node aot/compress-site.js "out/snap-$TAG/java.wasm" "out/snap-$TAG/java.js" >&2
echo "app-site: out/snap-$TAG (list $O/hot.list)" >&2

#!/usr/bin/env bash
# The random programs for a merge (fuzz.sh): each run mixes what different parts of the tier compile. A line a run.
#   jit/test/fuzz-merge.sh <site> [run...]     (default: 1 to 7; about a minute and a half each, 3 at most)
#   1 a bit of all, and the programs written by hand     2 locks, calls, lambdas and exceptions, with snapshots
#   3 fields and arrays written by callees that throw    4 loops, allocation and locks, with snapshots
#   5 volatile fields and atomics with threads           6 small callees that meet a null, loops that throw
#   7 exceptions through locks, parked by a snapshot     off: 1 again, with every switch of FUZZ_OFF off
# Exit: 0 the same, 1 different, 2 could not run. What each run said is in build/jit-fuzz-merge/<run>.txt (or by FUZZ_BUILD).
set -uo pipefail
cd "$(dirname "$0")/../.."; site="${1:?a site}"; shift
O="${FUZZ_BUILD:-build/jit-fuzz}-merge"; mkdir -p "$O"; worst=0
OFF="${FUZZ_OFF:--Djit.stores=false -Djit.arrays=false -Djit.locks=false -Djit.order=false -Djit.intrinsics=false -Djit.volatile=false -Djit.arraycopy=false -Djit.writes=false -Djit.loops=false -Djit.direct=false -Djit.interfaces=false -Djit.sync=false -Djit.handles=false -Djit.osr=false}"
# run NAME ONLY CONFIGS seeds...
run() {
  local n="$1"; FUZZ_ONLY="$2" FUZZ_CONFIGS="$3" timeout "${FUZZ_LIMIT:-175}" jit/test/fuzz.sh "$site" "${@:4}" > "$O/$n.txt" 2>&1; local r=$?
  (( r > 2 )) && r=2
  grep -q '^DIFFERENT' "$O/$n.txt" && r=1  # found, whatever stopped it afterwards (a lock kept makes threads wait)
  echo "run $n: $(case $r in 0) echo same;; 1) echo DIFFERENT;; *) echo COULD NOT RUN;; esac): $(grep -E 'answers the same|^DIFFERENT|could not' "$O/$n.txt" | tr '\n' ' ' | cut -c1-600)"
  # Something different counts for more than something that did not run.
  if (( r == 1 || worst == 0 )); then worst=$r; fi
}
[ $# -gt 0 ] || set -- 1 2 3 4 5 6 7
for n in "$@"; do case "$n" in
  1) run 1 "" "first inline eager jdk" 0 7000-7010 ;;
  2) run 2 "lock except lambda handle control" "inline late eager snap" 7100-7111 ;;
  3) run 3 "field array except control class" "inline late nocallees jdk" 7200-7211 ;;
  4) run 4 "control alloc lock array" "late tlab snap snapjdk" 7300-7311 ;;
  5) run 5 "atomic field unsafe control" "inline jdk snap snapjdk" $(seq 7401 2 7423) ;;
  6) run 6 "null loop leave" "inline late eager jdk" 7500-7511 ;;
  7) FUZZ_BATCH=6 run 7 "leave null" "snap snapjdk" $(seq 7601 2 7623) ;;
  off) FUZZ_PROPS="$OFF ${FUZZ_PROPS:-}" run off "" "inline eager jdk snap" 0 7000-7010 ;;
  *) echo "no run $n"; exit 2 ;;
esac; done
exit $worst

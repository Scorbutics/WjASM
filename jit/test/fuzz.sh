#!/usr/bin/env bash
# Random Java programs on HotSpot and on a WjASM site: the answers must be the same (jit/test/fuzz/FuzzRun.java).
#   jit/test/fuzz.sh <site> [count | seed... | from-to...]     (default: 12 programs, seeds 1 to 12; one seed: 7-7)
# A count also runs the program 0 (jit/test/fuzz/F0.java), written by hand: overflows, contended locks, ...
# Exit: 0 the same, 1 different (the seed, the method and the first round that differs are printed), 2 could not run.
#   FUZZ_PROPS="-Djit.osr=false"  more JVM options for the site
#   FUZZ_CONFIGS="inline snap"    only these property sets (FuzzRun.CONFIGS)
#   FUZZ_ONLY="lock alloc"        six times more of these: pure array field bits math string identity atomic unsafe class
#                                 lambda handle alloc control copy except lock (other programs than without it);
#                                 null leave loop usual: small callees that meet a null, exceptions through locks (with
#                                 snap: parked there), loops that throw;
#                                 usual: calls that meet one class, then others; with only these, short programs of little else
#   FUZZ_REDUCE=300               make each failing program small, for at most so many seconds each
#   FUZZ_SHOW=4                   how many failing programs to look into
#   FUZZ_SELFTEST=1               give the site programs with one node replaced: most must be reported (host: by HotSpot alone)
#   FUZZ_STRICT=1                 also report what is known to differ (Rt.H.known, F0.CASES)
#   FUZZ_JOBS=3 FUZZ_BATCH=12 FUZZ_TIMEOUT=240 (seconds a process) FUZZ_BUILD=build/jit-fuzz
set -uo pipefail
S="$(cd "$(dirname "$0")/../.." && pwd)"
[ $# -ge 1 ] || { sed -n '2,20p' "$0"; exit 2; }
JDK="${JDK:-$S/deps/jdk-27.0.1.1+4}"
B="${FUZZ_BUILD:-$S/build/jit-fuzz}"
export LC_ALL=C.UTF-8
unset JAVA_TOOL_OPTIONS _JAVA_OPTIONS JDK_JAVA_OPTIONS
mkdir -p "$B/rt" "$B/tool" && B="$(cd "$B" && pwd)" || exit 2
exec 9> "$B/lock"; flock 9  # one run at a time in a build directory
rm -rf "${B:?}"/cand* "${B:?}"/run*.out* "${B:?}"/*.snap "${B:?}"/rt/*
"$JDK/bin/javac" -encoding UTF-8 -d "$B/tool" "$S/jit/test/fuzz/FuzzGen.java" "$S/jit/test/fuzz/FuzzRun.java" || exit 2
"$JDK/bin/javac" -encoding UTF-8 -g -nowarn -XDsuppressNotes -Xlint:none -d "$B/rt" "$S/jit/test/fuzz/Rt.java" "$S/jit/test/fuzz/F0.java" "$S/jit/test/fuzz/F0First.java" "$S/probes/Snap.java" || exit 2
SITE="$1"; shift
exec "$JDK/bin/java" ${TMPDIR:+-Djava.io.tmpdir="$TMPDIR"} -XX:ErrorFile="${TMPDIR:-/tmp}/jit-fuzz-hs_err_%p.log" -Dfuzz.root="$S" -Dfuzz.build="$B" -cp "$B/tool" FuzzRun "$SITE" "$@"

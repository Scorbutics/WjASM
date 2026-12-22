#!/usr/bin/env bash
# Two builds against each other and HotSpot's C1, after the first against itself, which shows what this machine's
# noise alone looks like: a difference between the builds that is no bigger says nothing.
#   bench/compare.sh <site before> <site after> [run.js options]      about 25 minutes; leave the machine alone
set -uo pipefail
S="$(cd "$(dirname "$0")/.." && pwd)"
[ $# -ge 2 ] || { sed -n '2,4p' "$0"; exit 2; }
BEFORE="$(cd "$1" && pwd)" || exit 2; AFTER="$(cd "$2" && pwd)" || exit 2; shift 2
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
ln -s "$BEFORE" "$T/before"; ln -s "$BEFORE" "$T/before-again"; ln -s "$AFTER" "$T/after"
fail=0
echo "== The build before, against itself"
node "$S/bench/run.js" "$T/before" --vs "$T/before-again" --group programs --rounds 3 "$@" || fail=$?
echo; echo "== Before and after"
node "$S/bench/run.js" "$T/before" --vs "$T/after" --rounds 5 "$@" || fail=$?
exit $fail

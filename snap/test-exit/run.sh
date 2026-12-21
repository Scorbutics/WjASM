#!/usr/bin/env bash
# exit() while another thread writes to stdout: with snap.js's exit it ends (code 7), without it
# it may hang. TIMEOUT seconds per run (default 20), RUNS runs each (default 5).
set -uo pipefail
H="$(cd "$(dirname "$0")" && pwd)"; S="$(cd "$H/../.." && pwd)"; B="$S/build/test-exit"; mkdir -p "$B"
source "$HOME/emsdk/emsdk_env.sh" >/dev/null 2>&1
F=(-O2 -pthread -sPROXY_TO_PTHREAD -sEXIT_RUNTIME=1 -sPTHREAD_POOL_SIZE=4 -sENVIRONMENT=node)
emcc "${F[@]}" "$H/main.c" -o "$B/plain.js" || exit 2
emcc "${F[@]}" --js-library "$S/snap/exit.js" "$H/main.c" -o "$B/fixed.js" || exit 2
for v in plain fixed; do
  ok=0; hung=0
  for i in $(seq "${RUNS:-5}"); do
    timeout "${TIMEOUT:-20}" node "$B/$v.js" > /dev/null 2>&1; rc=$?
    if [[ $rc == 7 ]]; then ok=$((ok + 1)); elif [[ $rc == 124 ]]; then hung=$((hung + 1)); else echo "$v: exit $rc"; fi
  done
  echo "$v: $ok exited with 7, $hung hung"
done

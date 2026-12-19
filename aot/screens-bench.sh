#!/bin/bash
# Two screens, CheerpJ against ours in Chrome, alternating (fresh browser each): screens-bench.sh <rounds> <tag>
# people: the people list (frames-chrome-mid.nrp); expense: ExpenseForm, "ready to save" (expense-long.nrp).
# Each: two passes of draw + recompose (30 frames), then 5 draw passes of 60; "steady" = median of those 5.
cd "$(dirname "$0")/.." || exit 2
. ./env.sh
CHEERPJ_URL=${CHEERPJ_URL:-$(node tools/env.js CHEERPJ_URL)} || exit 2
rounds=$1 tag=$2; P=$PWD/out/aot/screens-$tag; mkdir -p "$P"
CORES=${CORES:-6-11}; SNAP=out/aot/snaps/direct-snap-q-max1100.snap
for r in $(seq 1 "$rounds"); do
  for screen in people expense; do
    if [[ $screen == people ]]; then script=out/aot/frames-chrome-mid.nrp; mount=""; else script=out/aot/expense-long.nrp; mount=out/aot/expense-mount.nrp; fi
    load=$(cut -d' ' -f1 /proc/loadavg)
    MOUNT=$mount timeout 900 taskset -c $CORES node aot/cheerpj-bench.mjs "$CHEERPJ_URL" 1 "$P/cj-$screen-$r.json" 5 > "$P/cj-$screen-$r.log" 2>&1
    echo "$r $screen cheerpj load $load $(grep '^{' "$P/cj-$screen-$r.log" | head -1)" | tee -a "$P/runs.txt"
    load=$(cut -d' ' -f1 /proc/loadavg)
    timeout 900 taskset -c $CORES node aot/chrome-bench.js snap-q "$SNAP" out/aot/direct-snap-q-$screen.files 1 "$script" > "$P/q-$screen-$r.log" 2>&1
    echo "$r $screen ours load $load $(grep '^{' "$P/q-$screen-$r.log" | head -1)" | tee -a "$P/runs.txt"
  done
done

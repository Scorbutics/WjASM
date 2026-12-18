#!/bin/bash
# Snapshot-based A/B renderer bench: snap-bench.sh <rounds> <tag> <variant>...
# A variant is a site, optionally with JVM properties: snap-inl or "snap-inl:-Daot.inline=false".
# Per variant, one snapshot after boot + mount (robo/warm.nrp) with those properties, retaken only when
# the site's java.wasm is newer. Each run restores it and runs the frames (out/aot/frames-after.nrp);
# variants and tiers interleave, every run pinned to CORES (default 6-11), its load average logged.
cd "$(dirname "$0")/.." || exit 2
rounds=$1 tag=$2; shift 2
P=$PWD/out/aot/snap-$tag; mkdir -p "$P" out/aot/snaps
CORES=${CORES:-6-11}
# DIRECT=1 (robo/run-node.sh): motu's direct framework calls; its snapshots are kept apart.
name_of() { echo "${DIRECT:+direct-}$1" | sed 's/^direct-$//; s/:/~/; s/[^A-Za-z0-9_.~=-]/_/g'; }
for v in "$@"; do
  site=${v%%:*} props=""; [[ $v == *:* ]] && props=${v#*:}
  n=$(name_of "$v"); s=out/aot/snaps/$n.snap
  if [[ ! -f $s || out/$site/java.wasm -nt $s ]]; then
    EXTRA_PROPS="$props" NATIVE=1 timeout 900 taskset -c $CORES bash robo/run-node.sh snapshot out/$site robo/warm.nrp $PWD/$s > $P/$n-take.log 2> $P/$n-take.err
    grep -h "snapshot at" $P/$n-take.err || { echo "snapshot of $v failed"; exit 2; }
  fi
done
for r in $(seq 1 "$rounds"); do
  for tier in "lo:--liftoff-only" "tf:--no-warnings"; do
    IFS=: read tn fl <<< "$tier"
    for v in "$@"; do
      site=${v%%:*}; n=$(name_of "$v"); f=$P/$n-$tn-$r
      load=$(cut -d' ' -f1 /proc/loadavg)
      NODE_FLAGS="$fl" NATIVE=1 timeout 600 taskset -c $CORES bash robo/run-node.sh restore out/$site out/aot/frames-after.nrp $PWD/out/aot/snaps/$n.snap > $f.log 2> $f.err
      echo "$r $tn $n load-before $load load-after $(cut -d' ' -f1 /proc/loadavg) $(grep -o 'resumed at [0-9]* ms' $f.err) $(grep -o 'exit [0-9]* at [0-9]* ms' $f.err)" | tee -a $P/runs.txt
    done
  done
done

#!/bin/bash
# Interleaved A/B renderer bench: ab-bench.sh <rounds> <tag> <site>... ; NODE_FLAGS per tier.
# Each run's load average is logged, so a run under foreign load can be told apart.
cd "$(dirname "$0")/.." || exit 2
rounds=$1 tag=$2; shift 2
P=$PWD/out/aot/ab-$tag; mkdir -p "$P"
for r in $(seq 1 "$rounds"); do
  for tier in "lo:--liftoff-only" "tf:--no-warnings"; do
    IFS=: read name fl <<< "$tier"
    for site in "$@"; do
      f=$P/$site-$name-$r
      load=$(cut -d' ' -f1 /proc/loadavg)
      NODE_FLAGS="$fl" NATIVE=1 timeout 900 taskset -c ${CORES:-6-11} bash robo/run-node.sh run out/$site out/aot/bench.nrp > $f.log 2> $f.err
      echo "$r $name $site load-before $load load-after $(cut -d' ' -f1 /proc/loadavg) $(grep -o 'answered in.*' $f.err)" | tee -a $P/runs.txt
    done
  done
done

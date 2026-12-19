#!/usr/bin/env bash
# Option C against A and the native .so, the harness workloads, interleaved so they share the machine's
# load, pinned to cores 6-11; R runs (default 5). Raw lines to build/nativelib/results/c-bench.txt.
set -euo pipefail
S=$(cd "$(dirname "$0")/../.." && pwd)
H=$S/build/nativelib/harness; C=$S/build/nativelib/c/harness; OUT=$S/build/nativelib/results/c-bench.txt
G=$(ls -d "$HOME"/.gradle/caches/9.8.0/transforms/*/transformed/graphics-path-1.1.0/jni | head -1)
P=$HOME/dev/PSDK-android/app/build/intermediates/stripped_native_libs/release/stripReleaseDebugSymbols/out/lib
R=${R:-5}
: > "$OUT"
run() {  # label, workload..., command...
  local label=$1; shift
  echo "$label $(taskset -c 6-11 "$@" | tail -1)" >> "$OUT"
}
for i in $(seq "$R"); do
  for w in "conic 50000" "iter 2000" "kdf 2000 1024" "kdf 20 1048576"; do
    lib=$G/x86_64/libandroidx.graphics.path.so; [[ $w == kdf* ]] && lib=$P/x86_64/libepsakdf.so
    run "x86_64.so $w" "$H/harness-x86_64" "$lib" $w
    run "A.wasm $w" node "$H/harness.js" - $w
    run "C.x86_64 $w" "$C/harness-c-x86_64" - $w
    run "C.wasm $w" node "$C/harness-c.js" - $w
  done
done
python3 - "$OUT" <<'PY'
import re, statistics, sys, collections
v = collections.defaultdict(list)
for l in open(sys.argv[1]):
    m = re.match(r"(\S+) (\w+ \d+(?: \d+)?) .*?(?:ns_per_call=([\d.]+)).*?(?:MBps=([\d.]+))?", l)
    if m: v[(m.group(1), m.group(2))].append(float(m.group(3)))
for (k, w), xs in sorted(v.items(), key=lambda kv: (kv[0][1], kv[0][0])):
    print(f"{w:16s} {k:10s} median ns/call {statistics.median(xs):12.1f}  ({len(xs)} runs)")
PY

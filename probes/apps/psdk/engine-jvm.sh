#!/usr/bin/env bash
# PSDK's engine, translated, inside java.wasm, started as the app does (src/nativelib/EngineProbe.java).
#   nativelib/c/translate_app.py APK build/nativelib/c/app-psdk; nativelib/jvm/link.sh app build/nativelib/c/app-psdk
#   probes/apps/psdk/engine-jvm.sh [SITE] [-v]     -v: every line Ruby and the engine log
set -euo pipefail
A=$(cd "$(dirname "$0")" && pwd); S=$(cd "$A/../../.." && pwd); SITE=$S/out/nl-app-app-psdk; V=()
for a; do [[ $a == -v ]] && V=(v) || SITE=$a; done
O=$S/build/nativelib/c/engine-probe; mkdir -p "$O"
(cd "$A/src" && "$S/build/host/images/jdk/bin/javac" -d "$O" nativelib/EngineProbe.java)
# Ruby's fibers need JSPI, behind a flag in Node 24.
rm -f "$O/probe.txt"; r=0
timeout "${LIMIT:-400}" node --experimental-wasm-jspi "$S/snap/jvm-node.js" run "$SITE" "$O" -cp . nativelib.EngineProbe "${V[@]}" || r=$?
cat "$O/probe.txt"; exit $r

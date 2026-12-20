#!/usr/bin/env bash
# PSDK's engine drawing on the app's own SurfaceView, in motu's renderer inside java.wasm (surface/Engine.kt, drawing.rb).
#   surface.sh classes    from the app's published libraries (its Gradle cache); LITERGSS: their version
#   surface.sh snapshot   the renderer, warm, with the library loaded
#   surface.sh chrome [COUNT]   the engine drawing: OpenGL ES, so only in Chrome. The first seconds are black: it starts Ruby
#   surface.sh speed [FRAMES]   what a frame costs the engine: no limit of 60 a second; on a quiet machine
# After engine-jvm.sh's two build steps (out/nl-app-app-psdk). LIBS: a folder of modules (translate_app.py --modules), loaded by
# the java.wasm that is the same for every app (out/nl-loader), in a work folder of its own.
set -euo pipefail
A=$(cd "$(dirname "$0")" && pwd); S=$(cd "$A/../../.." && pwd); T=$S/build/nativelib/c/psdk-surface
SITE=$S/out/nl-app-app-psdk
if [[ -n ${LIBS:-} ]]; then T=$T-modules SITE=$S/out/nl-loader EXTRA_PROPS="-Djava.library.path=$(cd "$LIBS" && pwd) ${EXTRA_PROPS:-}"; fi
LITERGSS=${LITERGSS:-1.17.12}
JARS=("$T/probe.jar" "$T/rubyvm.jar" "$T/host.jar")
EXTRA_PROPS="-Xlog:gc:stderr ${EXTRA_PROPS:-}"  # in the snapshot, so in what is restored from it
. "$S/nativelib/c/test/surface/lib.sh"
case ${1:-} in
  classes)
    G=$HOME/.gradle/caches/modules-2/files-2.1
    unzip -p "$(ls "$G"/com.scorbutics.rubyvm/rgss-runtime-android/"$LITERGSS"-ruby3.0/*/*.aar)" classes.jar > "$T/rubyvm.jar"
    unzip -p "$(ls "$G"/com.scorbutics.litergss/litergss-host-android/"$LITERGSS"/*/*.aar)" classes.jar > "$T/host.jar"
    classes "$T/probe.jar" "$T/rubyvm.jar:$T/host.jar" "$A/surface/Engine.kt"
    "$JDK/bin/jar" --update --file "$T/probe.jar" -C "$A/surface" drawing.rb
    ;;
  snapshot) warm psdk.probe.EngineKt.Ready ;;
  chrome)
    r=0
    in_node reads psdk.probe.EngineKt.Ready 1 || r=1  # (which files a restored renderer reads)
    in_chrome chrome psdk.probe.EngineKt.Game "${2:-150}" "$T/reads-reads.json" || r=1
    grep -h '\[engine\]' "$T/chrome.err" | tail -n 20 || true
    judge chrome || r=1
    exit $r
    ;;
  speed)  # It ends before the script's "shutdown": the renderer then takes no more frames, and the engine's fill the memory.
    n=${2:-6000}
    in_node reads psdk.probe.EngineKt.Ready 1
    MEM_LOG=1 STOP_AT="message=drawn $n," in_chrome speed psdk.probe.EngineKt.Uncapped 5000 "$T/reads-reads.json"
    grep -oE 'message=drawn [0-9]+, [0-9.]+' "$T/speed.err" | awk '$2 + 0 > 600 {print $3}' | sort -n |
      awk '{a[NR] = $1; s += $1} END {if (!NR) exit 1; print NR " times 60 frames: mean " s / NR ", median " a[int((NR + 1) / 2)] ", least " a[1] ", most " a[NR] " ms a frame"}'
    grep -o '\[mem\].*' "$T/speed.err" | tail -n 1
    ;;
  *) sed -n '2,8p' "$0"; exit 2 ;;
esac

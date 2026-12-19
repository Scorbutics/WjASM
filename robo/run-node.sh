#!/usr/bin/env bash
# Phase 2: motu's Android renderer (android-hello's unit-test classpath) on the wasm JVM under Node,
# Robolectric with LEGACY graphics and SQLite, NRP over stdin/stdout.
#   robo/run-node.sh <mode: run|snapshot|restore> <site> <nrp script> [snapshot file]
# Host paths are mounted at the same paths: the classpath and test_config use absolute ones.
set -euo pipefail
S="$(cd "$(dirname "$0")/.." && pwd)"
MODE="$1"; SITE="$2"; SCRIPT="$3"; FILE="${4:-}"
. "$S/env.sh"  # APP, CLASSPATH_FILE, WEBN, JVM_MOUNTS (local.env)
CP=$(grep -v "^$" "$CLASSPATH_FILE" | paste -sd:)
# NATIVE=1: Robolectric's native graphics, linked into java.wasm (Phase 4; the site must be an AOSP_LIBS
# build). The loader patch (robo/patches, built into build/robo-patches.jar) goes first on the path.
# Fonts and ICU data are the copies the CheerpJ stage serves.
GRAPHICS=LEGACY
if [[ "${NATIVE:-0}" == 1 ]]; then
  CP="$S/build/robo-patches.jar:$CP"
  GRAPHICS=NATIVE
  EXTRA_PROPS="-Dmotu.zero=true -Dmotu.zero.fonts=$WEBN/fonts/ -Dmotu.zero.icu=$WEBN/icudt75l.dat ${EXTRA_PROPS:-}"
fi
ALL=$HOME/.m2/repository/org/robolectric/android-all-instrumented/15-robolectric-14663667-2-i7
# DIRECT=1: motu's direct framework calls (packages/android-browser: MotuDirect), as on the CheerpJ page —
# the framework jar staged through MotuPrefix and the engine-neutral loader patches first on the path.
# Without it every android.* call goes through Robolectric's invokedynamic chain of MethodHandles.
if [[ "${DIRECT:-0}" == 1 ]]; then
  ALL=$S/build/direct-deps
  CP="$S/build/robo-direct.jar:$CP"
  # robo/build-direct.sh: keep the class attributes MotuClassFix drops for CheerpJ (teardown needs them).
  EXTRA_PROPS="-Dmotu.classfix.inner=false ${EXTRA_PROPS:-}"
  # The whole heap committed from the start: in wasm the reservation is linear memory anyway, and a heap
  # that never shrinks leaves no given-back pages with old bytes in them, so the zeroing below reaches
  # every free page (snapshot 430 -> 251 MB stored).
  XMS=${XMS:-512m}
  # A snapshot first collects and zeroes the free heap (robo/direct-patches MotuSnapGc): SNAP_GC=0 keeps it as it is.
  if [[ "$MODE" == snapshot && "${SNAP_GC:-1}" == 1 ]]; then EXTRA_PROPS="-Dmotu.snapgc=true $EXTRA_PROPS"; export SNAP_GC=1; fi
fi
# PAGE=1: motu's page transport (robo/build-page.sh): frames leave raw through /dev/motu-frames, not as
# a PNG in a stdout line. Requests and replies stay on stdin/stdout. Pictures are raw too (frameFormat).
TRANSPORT=stdio
if [[ "${PAGE:-0}" == 1 ]]; then
  CP="${PAGE_JAR:-$S/build/robo-page.jar}:$CP" # PAGE_JAR: see build-page.sh
  TRANSPORT=page
  EXTRA_PROPS="-Dmotu.frameFormat=raw ${EXTRA_PROPS:-}"
fi
VM="-XX:+UseSerialGC -XX:+ReduceSignalUsage -XX:-UsePerfData -XX:ReservedCodeCacheSize=16m -XX:CompressedClassSpaceSize=128m -XX:MaxMetaspaceSize=256m -Xmx${XMX:-512m} -Xms${XMS:-64m} --enable-native-access=ALL-UNNAMED"
PROPS="-Djava.awt.headless=true -Drobolectric.graphicsMode=$GRAPHICS -Drobolectric.sqliteMode=LEGACY -Drobolectric.offline=true -Drobolectric.dependency.dir=$ALL -Dmotu.transport=$TRANSPORT -Dmotu.renderer= -Dmotu.phases=false -Dmotu.witness=false -Dfile.encoding=UTF-8 -Duser.country=US -Duser.language=en --add-opens=java.base/java.io=ALL-UNNAMED ${EXTRA_PROPS:-}"
export JVM_CWD=${JVM_CWD:-$APP/app}
# The script is fed live (one message per answer; "!snapshot" lines take the snapshot), see jvm-node.js.
export JVM_SCRIPT="$SCRIPT"
case "$MODE" in
  restore) exec node ${NODE_FLAGS:---liftoff-only} "$S/snap/jvm-node.js" restore "$SITE" "$S" "$FILE" ;;
  snapshot) exec node ${NODE_FLAGS:---liftoff-only} "$S/snap/jvm-node.js" snapshot "$SITE" "$S" "$FILE" $VM $PROPS -cp "$CP" org.junit.runner.JUnitCore dev.motu.android.MotuRenderer ;;
  *) exec node ${NODE_FLAGS:---liftoff-only} "$S/snap/jvm-node.js" run "$SITE" "$S" $VM $PROPS -cp "$CP" org.junit.runner.JUnitCore dev.motu.android.MotuRenderer ;;
esac

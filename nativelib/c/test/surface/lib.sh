# For a screen that a translated library draws on: the steps test/surface.sh and an app's own probe (probes/apps/) share.
# The caller sets S (the checkout), T (its build folder), SITE (a site with the library linked in), JARS (its classes
# and what they need besides the renderer's classpath).
. "$S/env.sh"
JDK=${JDK:-$S/build/host/images/jdk}
SURFACE=$S/nativelib/c/test/surface
ANDROID_JAR=$(ls "${ANDROID_HOME:-$HOME/Android/Sdk}"/platforms/android-3[56]*/android.jar | head -n 1)
CAP() { systemd-run --user --scope -q -p MemoryMax="$1" -p MemorySwapMax=1G "${@:2}"; }
mkdir -p "$T"

classes() {  # JAR EXTRA_CLASSPATH SOURCE...: Kotlin (with Compose) and Java, by the app's own Kotlin version
  local out=$1 extra=$2 d=$T/classes v k=$HOME/.gradle/caches/modules-2/files-2.1 cp java=() f; shift 2
  jar() { find "$k/$1" -name "$2" | head -n 1; }
  cp=$ANDROID_JAR${extra:+:$extra}:$(grep -v '^$' "$CLASSPATH_FILE" | paste -sd:)
  v=$(grep -oE 'kotlin-stdlib-[0-9.]+\.jar' "$CLASSPATH_FILE" | head -n 1 | sed 's/kotlin-stdlib-//; s/\.jar//')
  rm -rf "$d"; mkdir -p "$d"
  "$JDK/bin/java" -cp "$(jar org.jetbrains.kotlin/kotlin-compiler-embeddable/$v "*-$v.jar"):$(jar org.jetbrains.kotlin/kotlin-stdlib/$v "*-$v.jar"):$(jar org.jetbrains.kotlin/kotlin-script-runtime "*[0-9].jar"):$(jar org.jetbrains.kotlin/kotlin-reflect "*[0-9].jar"):$(jar org.jetbrains.kotlinx/kotlinx-coroutines-core-jvm "*[0-9].jar"):$(jar org.jetbrains/annotations "*[0-9].jar")" \
    org.jetbrains.kotlin.cli.jvm.K2JVMCompiler -no-stdlib -no-reflect -no-jdk -jvm-target 11 -nowarn \
    -Xplugin="$(jar org.jetbrains.kotlin/kotlin-compose-compiler-plugin-embeddable/$v "*-$v.jar")" -cp "$cp" -d "$d" "$@"
  for f; do [[ $f == *.java ]] && java+=("$f"); done
  [[ ${#java[@]} == 0 ]] || "$JDK/bin/javac" --release 11 -nowarn -cp "$cp" -d "$d" "${java[@]}"
  "$JDK/bin/jar" --create --date=2010-01-01T00:00:02Z --file "$out" -C "$d" .
}
renderer() {  # MODE SCRIPT [SNAPSHOT]
  (cat "$CLASSPATH_FILE"; printf '%s\n' "${JARS[@]}") > "$T/classpath.txt"
  # What Java answers on an arm64 phone; the wasm JVM says "emscripten", which an app's own checks refuse.
  EXTRA_PROPS="-Dos.name=Linux -Dos.arch=aarch64 ${EXTRA_PROPS:-}" \
  DIRECT=1 NATIVE=1 CLASSPATH_FILE=$T/classpath.txt NODE_FLAGS="--liftoff-only --experimental-wasm-jspi" CAP 8G timeout "${LIMIT:-400}" \
    bash "$S/robo/run-node.sh" "$1" "$SITE" "${@:2}"
}
ticks() {  # COMPOSABLE COUNT: the screen, then that many live frames
  echo '{"type":"mount","seq":3,"slot":"p","target":"'"$1"'","seed":{},"frame":"none"}'
  for ((i = 4; i < 4 + $2; i++)); do echo '{"type":"tick","seq":'$i',"dtMs":16}'; done
  echo '{"type":"shutdown","seq":'$i'}'
}
warm() {  # COMPOSABLE: warm.snap, the renderer with that screen up. Native threads cannot be in a snapshot.
  printf '%s\n' '{"type":"hello","seq":1}' '{"type":"mount","seq":2,"slot":"p","target":"'"$1"'","seed":{},"frame":"none"}' '!snapshot' > "$T/warm.nrp"
  renderer snapshot "$T/warm.nrp" "$T/warm.snap" > "$T/warm.txt" 2>&1 || { tail -n 20 "$T/warm.txt"; return 1; }
  ! grep -a '"type":"error"' "$T/warm.txt" || { echo "the screen failed: see $T/warm.txt"; return 1; }
}
in_node() {  # NAME COMPOSABLE COUNT: $T/NAME.txt; the files read go to $T/NAME-reads.json
  ticks "$2" "$3" > "$T/$1.nrp"
  JVM_READS=$T/$1-reads.json renderer restore "$T/$1.nrp" "$T/warm.snap" > "$T/$1.txt" 2> "$T/$1.err"
}
in_chrome() {  # NAME COMPOSABLE COUNT READS: $T/NAME.txt
  ticks "$2" "$3" > "$T/$1.nrp"
  [[ $T/warm.snap.gz -nt $T/warm.snap ]] || gzip -1 -c "$T/warm.snap" > "$T/warm.snap.gz"
  node "$S/robo/pack-reads.js" "$4" "$T/warm.snap" "$T/warm.files"
  CLASSPATH_FILE=$T/classpath.txt timeout "${LIMIT:-400}" node "$SURFACE/chrome.js" "$SITE" "$T" "$1" > "$T/$1.txt" 2> "$T/$1.err"
}
judge() {  # NAME
  python3 "$SURFACE/check.py" "$T/$1.txt" "$T/$1-frames" && return
  echo "see $T/$1.err"; return 1
}

#!/usr/bin/env bash
# The module loader in the JVM (rt/jvm.inc): test/jni's libraries with the probe JniTest, on the desktop JDK (the same C, built
# for the host) and in the site out/nl-loader (nativelib/jvm/link.sh loader); the output must be the same. Both libraries are
# translated at the same link address, as translate_app.py --modules does.
#   jni.sh [build] [run]    T: the work folder; ARGS: JniTest's arguments (a number: that many calls, timed)
set -euo pipefail
N=$(cd "$(dirname "$0")/.." && pwd); S=$(cd "$N/../.." && pwd); T=${T:-$S/build/nativelib/c/jni}
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}/toolchains/llvm/prebuilt/linux-x86_64
JDK=${JDK:-$S/build/host/images/jdk}
steps=" ${*:-build run} "; mkdir -p "$T/host" "$T/lib"
if [[ $steps == *" build "* ]]; then
  clang -O2 -shared -fPIC "$N/test/jni/dep.c" -o "$T/host/libjnidep.so"
  clang -O2 -shared -fPIC -I"$JDK/include" -I"$JDK/include/linux" "$N/test/jni/jnitest.c" -L"$T/host" -ljnidep -Wl,-rpath,'$ORIGIN' -o "$T/host/libjnitest.so"
  A="$NDK/bin/clang --target=aarch64-linux-android30 -O2 -shared -fPIC"
  $A "$N/test/jni/dep.c" -Wl,-soname,libjnidep.so -o "$T/lib/libjnidep.so"
  $A "$N/test/jni/jnitest.c" -L"$T/lib" -ljnidep -Wl,-soname,libjnitest.so -o "$T/lib/libjnitest.so"
  W=$T "$N/lift.sh" "$T/lib/libjnidep.so" jnidep 0x7e5750000000 dep_ready > "$T/lift.log" 2>&1
  W=$T "$N/lift.sh" "$T/lib/libjnitest.so" jnitest 0x7e5750000000 >> "$T/lift.log" 2>&1
  for p in jnidep jnitest; do SO=$T/lib/lib$p.so "$N/module.sh" $p "$T/lib/lib$p.so.wasm" "$T/$p.lib.bc"; done
  "$JDK/bin/javac" --release 17 -nowarn -d "$T/classes" "$S/probes/nativelib/src/nativelib/JniTest.java"
fi
"$JDK/bin/java" -Djava.library.path="$T/host" -cp "$T/classes" nativelib.JniTest ${ARGS:-} > "$T/reference.txt"
[[ $steps == *" run "* ]] || { cat "$T/reference.txt"; exit; }
cd "$T"
r=0; timeout 200 node --experimental-wasm-jspi "$S/browser-jvm/port/run-node.js" "${SITE:-$S/out/nl-loader}" java -Xint -Djava.library.path=lib -cp classes nativelib.JniTest ${ARGS:-} \
  > loader.txt 2> loader.err || r=$?
if diff reference.txt loader.txt; then echo "jni: the same as on the desktop JDK ($(wc -l < loader.txt) lines)"; else r=1; fi
grep 'native call' loader.err || true; [[ $r == 0 ]] || tail -n 30 loader.err; exit $r

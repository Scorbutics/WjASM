#!/usr/bin/env bash
# sowasm's module loader in this JVM (its rt/jvm.inc): sowasm's test/jni libraries with the probe JniTest, on the desktop JDK
# (the same C, built for the host) and in the site out/nl-loader (link.sh); the output must be the same. Both libraries are
# translated at the same link address, as translate.py does.
#   test-jni.sh [build] [run] [mix]    T: the work folder; ARGS: JniTest's arguments (a number: that many calls, timed);
#   SOWASM: sowasm's checkout (default nativelib/sowasm), its lifter built. JIT=1: no modules; the site (link.sh JIT=1)
#   translates the libraries while they run; SITE default out/nl-jit. JVM_OPTS: the site's JVM options (default -Xint), as "-Djit=true -Djit.eager=true"
# mix (after build): JniMix, the library called from code the JVM's JIT compiles, threads in it at once; plain, then through a snapshot.
set -euo pipefail
S=$(cd "$(dirname "$0")/../.." && pwd -P); N=$(cd "${SOWASM:-$S/nativelib/sowasm}" && pwd -P); T=${T:-$S/build/nativelib/jni}
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}/toolchains/llvm/prebuilt/linux-x86_64
JDK=${JDK:-$S/build/host/images/jdk}; export JNI_INC=${JNI_INC:-$JDK/include}
steps=" ${*:-build run mix} "; mkdir -p "$T/host" "$T/lib"
if [[ $steps == *" build "* ]]; then
  clang -O2 -shared -fPIC "$N/test/jni/dep.c" -o "$T/host/libjnidep.so"
  clang -O2 -shared -fPIC -I"$JDK/include" -I"$JDK/include/linux" "$N/test/jni/jnitest.c" -L"$T/host" -ljnidep -Wl,-rpath,'$ORIGIN' -o "$T/host/libjnitest.so"
  A="$NDK/bin/clang --target=aarch64-linux-android30 -O2 -shared -fPIC"
  $A "$N/test/jni/dep.c" -Wl,-soname,libjnidep.so -o "$T/lib/libjnidep.so"
  $A "$N/test/jni/jnitest.c" -L"$T/lib" -ljnidep -Wl,-soname,libjnitest.so -o "$T/lib/libjnitest.so"
  mkdir -p "$T/jit-lib"; cp "$T"/lib/*.so "$T/jit-lib/"  # the libraries alone, for the JIT
  if [[ -z ${JIT:-} ]]; then
    W=$T "$N/lift.sh" "$T/lib/libjnidep.so" jnidep 0x7e5750000000 dep_ready > "$T/lift.log" 2>&1
    W=$T "$N/lift.sh" "$T/lib/libjnitest.so" jnitest 0x7e5750000000 >> "$T/lift.log" 2>&1
    for p in jnidep jnitest; do SO=$T/lib/lib$p.so "$N/module.sh" $p "$T/lib/lib$p.so.wasm" "$T/$p.lib.bc"; done
  fi
  "$JDK/bin/javac" --release 17 -nowarn -d "$T/classes" "$S/probes/Snap.java" "$S"/probes/nativelib/src/nativelib/Jni{Test,Mix}.java
fi
"$JDK/bin/java" -Djava.library.path="$T/host" -cp "$T/classes" nativelib.JniTest ${ARGS:-} > "$T/reference.txt"
cd "$T"
[[ -n ${SITE:-} ]] || SITE=$S/out/nl-$([[ -n ${JIT:-} ]] && echo jit || echo loader)
r=0
if [[ $steps == *" run "* ]]; then
  timeout 200 node --experimental-wasm-jspi "$S/browser-jvm/port/run-node.js" "$SITE" java ${JVM_OPTS:--Xint} -Djava.library.path=${JIT:+jit-}lib -cp classes nativelib.JniTest ${ARGS:-} \
    > loader.txt 2> loader.err || r=$?
  if diff reference.txt loader.txt; then echo "jni: the same as on the desktop JDK ($(wc -l < loader.txt) lines)"; else r=1; fi
  grep 'native call' loader.err || true; [[ $r == 0 ]] || tail -n 30 loader.err; true
fi
if [[ $steps == *" mix "* ]]; then
  timeout 60 "$JDK/bin/java" -XX:-OmitStackTraceInFastThrow --enable-native-access=ALL-UNNAMED -Djava.library.path="$T/host" -cp "$T/classes" nativelib.JniMix > mix.reference.txt
  L=$PWD/mix.snap; jvm() { timeout -k 10 200 node --experimental-wasm-jspi "$S/snap/jvm-node.js" "$@"; }
  same() { if diff mix.reference.txt "$1.txt"; then echo "mix, $2: the same as on the desktop JDK ($(wc -l < "$1.txt") lines)"; else r=1; tail -n 30 "$1.err"; fi; }
  for how in "-Djit=false" "-Djit=true" "-Djit=true -Djit.threshold=20 -Daot.off=true" "-Djit=true -Djit.eager=true -Daot.off=true"; do
    A=($how -XX:+UseSerialGC -Djava.library.path=${JIT:+jit-}lib -cp classes nativelib.JniMix)
    jvm run "$SITE" . "${A[@]}" > mix.txt 2> mix.err || r=$?; same mix "$how"
    jvm snapshot "$SITE" . "$L" "${A[@]}" snap > taken.txt 2> taken.err || r=$?
    jvm restore "$SITE" . "$L" > restored.txt 2> restored.err || r=$?; grep -hE 'take|threads resumed' restored.err || true; same restored "$how, through a snapshot"
    rm -f "$L"
  done
fi
exit $r

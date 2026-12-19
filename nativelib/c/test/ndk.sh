#!/usr/bin/env bash
# libandroid (rt/android.inc) and JNI: ndktest.c, translated, in the host's JVM, with stand-ins for Android's classes and
# for motu's dev.motu.android.Ndk (test/ndk). Every line must begin with "ok".
set -euo pipefail
N=$(cd "$(dirname "$0")/.." && pwd); S=$(cd "$N/../.." && pwd); B=$S/build/nativelib/c; T=$B/ndk; mkdir -p "$T"
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}/toolchains/llvm/prebuilt/linux-x86_64
JDK=${JDK:-$S/build/host/images/jdk}
INC="-std=c++20 -I$B/harness/jniinc -I$N/rt -I$B/elfconv/backend/remill/include -Wno-deprecated-declarations"
(
  "$NDK/bin/clang" --target=aarch64-linux-android30 -O2 -w -shared -fPIC "$N/test/ndktest.c" -o "$T/libndktest.so" -landroid -llog
  W=$T "$N/lift.sh" "$T/libndktest.so" ndktest 0x7e5700000000 Java_nativelib_NdkTest_run > "$T/lift.log" 2>&1 || { tail -n 5 "$T/lift.log"; exit 1; }
  clang -O1 -fPIC -Wno-override-module -c "$T/ndktest.lib.bc" -o "$T/ndktest.o"
) & a=$!
clang++ $INC -fPIC -O1 -c "$N/rt/ecv_rt.cpp" -o "$T/rt.o" & b=$!
clang++ $INC -fPIC -O1 -c "$N/test/ndk_host.cpp" -o "$T/host.o" & c=$!
"$JDK/bin/javac" -d "$T/classes" $(find "$N/test/ndk" -name '*.java') & d=$!
for p in $a $b $c $d; do wait "$p"; done
clang++ -shared -o "$T/libhost.so" "$T"/{ndktest,rt,host}.o -lm -lpthread
timeout 60 "$JDK/bin/java" -Xcheck:jni -cp "$T/classes" nativelib.NdkTest "$T/libhost.so" > "$T/out.txt" 2> "$T/err.txt" || { cat "$T/out.txt"; tail -n 20 "$T/err.txt"; exit 1; }
grep -E "^(ok|FAIL)" "$T/out.txt"; grep -E 'ecv|FATAL|Exception' "$T/err.txt" || true
! grep -q '^FAIL' "$T/out.txt" && [[ $(grep -c '^ok' "$T/out.txt") == 25 ]]  # (-Xcheck:jni warns in between)

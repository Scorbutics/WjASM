#!/usr/bin/env bash
# EGL and OpenGL ES 2 for translated code (rt/gles.inc): glprobe.c as a host program and as a translated arm64 library
# in Chrome, and their third frames compared.   run.sh [Chrome flags...]
set -euo pipefail
N=$(cd "$(dirname "$0")/../.." && pwd); S=$(cd "$N/../.." && pwd); B=$S/build/nativelib/c; T=$B/gl; mkdir -p "$T"
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}/toolchains/llvm/prebuilt/linux-x86_64
G=$N/test/gl
mkdir -p "$T/inc" && cp -r "$NDK"/sysroot/usr/include/{EGL,GLES2,KHR} "$T/inc/"
clang -O1 -w -DHOST -DEGL_NO_X11 -D__unix__ -I"$T/inc" "$G/glprobe.c" -o "$T/host" -ldl -lm
EGL_PLATFORM=surfaceless "$T/host" > "$T/host.rgba"
"$NDK/bin/clang" --target=aarch64-linux-android30 -O2 -shared -fPIC "$G/glprobe.c" -o "$T/libglprobe.so" -ldl -lm
W=$T "$N/lift.sh" "$T/libglprobe.so" glprobe 0x7e5700000000 gl_start > "$T/lift.log" 2>&1 || { tail -n 5 "$T/lift.log"; exit 1; }
source "$HOME/emsdk/emsdk_env.sh" > /dev/null 2>&1
emcc -pthread -O3 -Wno-override-module -c "$T/glprobe.lib.bc" -o "$T/glprobe.o"
INC="-std=c++20 -I$S/build/wasm/images/static-jdk/include -I$S/build/wasm/images/static-jdk/include/linux -I$N/rt -I$B/elfconv/backend/remill/include -Wno-deprecated-declarations"
em++ -pthread $INC -DECV_GLES -mexception-handling -O2 -c "$N/rt/ecv_rt.cpp" -o "$T/rt.o"
em++ -pthread $INC -O2 -c "$G/run.cpp" -o "$T/run.o"
em++ -pthread -O2 -o "$T/probe.js" "$T"/{run,rt,glprobe}.o -sENVIRONMENT=web,worker -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=128MB \
  -sSTACK_SIZE=2MB -sPROXY_TO_PTHREAD -sPTHREAD_POOL_SIZE=2 -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 -sFULL_ES2=1 -sGL_ENABLE_GET_PROC_ADDRESS=0 \
  --js-library "$N/rt/fibers.js" --js-library "$N/rt/sockets.js" -sPRINTF_LONG_DOUBLE=1 -Wno-pthreads-mem-growth
echo '<!doctype html><script>onerror=(m)=>fetch("/log",{method:"POST",body:"error: "+m});var Module={printErr:(m)=>fetch("/log",{method:"POST",body:"stderr: "+m})}</script><script src="probe.js"></script>' > "$T/index.html"
rm -f "$T/frame.rgba"
node "$G/serve.mjs" "$T" "${CHROME:-google-chrome}" "$@"
python3 - "$T/host.rgba" "$T/frame.rgba" <<'PY'
import sys
a, b = (open(f, "rb").read() for f in sys.argv[1:])
d = [abs(x - y) for x, y in zip(a, b)]
print("pixels: %d bytes, %d differ, the most by %d; %d colours" % (len(a), sum(1 for x in d if x), max(d), len(set(a[i:i + 4] for i in range(0, len(a), 4)))))
sys.exit(len(a) != len(b) or max(d) > 2)
PY

#!/bin/sh
# The AOSP sources of Robolectric's host native runtime, as shallow blob-less clones, at the tag that
# matches the android-all jar the renderer runs: android-all 15 is ALR1.240830.041 (build.prop), an
# internal build of 30 Aug 2024 whose nearest public tag is android-15.0.0_r1 (AP3A.240905.015). The
# JNI signatures must match the Java classes exactly — r36 (2025) already differs (RenderNode's
# callPositionChanged2 takes 10 ints there, 8 in android-all).
#
#   aosp-wasm/fetch.sh build/aosp        clones what is missing, moves what exists to $T
set -e
T=${T:-android-15.0.0_r1}
mkdir -p "$1" && cd "$1"
FULL="bionic external/dng_sdk external/expat external/fmtlib external/freetype external/googletest
  external/harfbuzz_ng external/icu external/image_io external/libcxx external/libexif external/libjpeg-turbo
  external/libpng external/libultrahdr external/modp_b64 external/piex external/skia external/vulkan-headers
  external/webp external/wuffs-mirror-release-c external/zlib frameworks/minikin frameworks/native
  hardware/libhardware libnativehelper system/core system/incremental_delivery system/libbase
  system/libziparchive system/logging system/server_configurable_flags system/unwinding"
SPARSE_base="core/jni include libs/androidfw libs/hostgraphics libs/hwui libs/nativehelper_jvm media/jni native/android native/graphics"
SPARSE_av="media/ndk/include"

get() { # path [sparse dirs]
  p=$1; shift
  if [ ! -d "$p/.git" ]; then
    git clone -q --depth 1 --filter=blob:none ${1:+--sparse} --branch "$T" "https://android.googlesource.com/platform/$p" "$p"
    [ -n "$1" ] && git -C "$p" sparse-checkout set "$@"
  elif [ "$(git -C "$p" describe --tags --exact-match 2>/dev/null)" != "$T" ]; then
    git -C "$p" fetch -q --depth 1 --filter=blob:none origin tag "$T"
    git -C "$p" -c advice.detachedHead=false checkout -q -f "$T"
  fi
  echo "$p @ $T"
}
for p in $FULL; do get "$p" & done
get frameworks/base $SPARSE_base &
get frameworks/av $SPARSE_av &
wait
echo ALL_DONE

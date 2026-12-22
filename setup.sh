#!/usr/bin/env bash
# Everything build.sh needs, from a fresh clone: fetched (pinned, checksums checked), unpacked and patched
# into deps/ and browser-jvm/. Idempotent: what is there already is kept.
#   ./setup.sh run     what running a released site needs: browser-jvm, the boot JDK, the v0.1.0 release
#   ./setup.sh         the build's dependencies too; then:
#     ./build.sh host && ./build.sh configure && jit/install-hotspot.sh
#     SNAP=1 ./build.sh make static-jdk-image && ./package.sh snap-plain
# The build also needs, from the system (Debian's names; `APT=1 ./setup.sh` installs them, as root): PACKAGES below.
set -euo pipefail
S="$(cd "$(dirname "$0")" && pwd)"
WHAT="${1:-build}"
EMSDK="$HOME/emsdk" EMSDK_VERSION=7.0.1
BROWSER_JVM=f04b2d4380f0c2717126c6e5dfabe7b03d3b9aa5
RELEASE="${RELEASE:-v0.1.0}"
PACKAGES="clang libclang-rt-dev autoconf m4 make zip unzip file python3 patch curl git xz-utils libasound2-dev libcups2-dev
  libfontconfig1-dev libfreetype-dev libx11-dev libxext-dev libxrender-dev libxrandr-dev libxtst-dev libxt-dev libxi-dev"
D="$S/deps"; mkdir -p "$D"
say() { echo "setup: $*"; }

# fetch URL SHA256 FILE
fetch() {
  if [[ -f "$3" ]] && echo "$2  $3" | sha256sum --quiet -c 2>/dev/null; then return; fi
  say "downloading ${1##*/}"
  curl -fSL --retry 3 --no-progress-meter "$1" -o "$3.part" || exit 1
  echo "$2  $3.part" | sha256sum --quiet -c || { echo "setup: $1: not the file expected" >&2; exit 1; }
  mv "$3.part" "$3"
}

# browser-jvm: its Node host is used at run time (snap/jvm-node.js), its port/ by the build.
if [[ ! -d "$S/browser-jvm" ]]; then
  git clone -q https://github.com/uhvesta/browser-jvm "$S/browser-jvm"
  git -C "$S/browser-jvm" checkout -q "$BROWSER_JVM"
fi
# A copy without .git (a worktree's) is taken as it is.
if [[ -d "$S/browser-jvm/.git" && "$(git -C "$S/browser-jvm" rev-parse HEAD)" != "$BROWSER_JVM" ]]; then
  echo "setup: browser-jvm is not at $BROWSER_JVM" >&2; exit 1
fi

if [[ ! -x "$D/jdk-27.0.1.1+4/bin/java" ]]; then
  fetch "https://github.com/adoptium/temurin27-binaries/releases/download/jdk-27.0.1.1%2B4/OpenJDK27U-jdk_x64_linux_hotspot_27.0.1.1_4.tar.gz" \
    005e57ee860978acfeeff1be2b30f770664fe2b941e9b803c61c76992086d107 "$D/temurin.tar.gz"
  tar xzf "$D/temurin.tar.gz" -C "$D"
fi

if [[ "$WHAT" == run ]]; then
  mkdir -p "$S/out/release"
  for f in java.js java.wasm jdk.bundle.gz SHA256SUMS; do
    [[ -f "$S/out/release/$f" ]] || curl -fSL --retry 3 --no-progress-meter "https://github.com/Scorbutics/WjASM/releases/download/$RELEASE/$f" -o "$S/out/release/$f"
  done
  (cd "$S/out/release" && sha256sum --quiet -c SHA256SUMS)
  say "ready: node bench/run.js out/release"; exit 0
fi

if [[ "${APT:-0}" == 1 ]]; then
  apt-get update -q && DEBIAN_FRONTEND=noninteractive apt-get install -y -q $PACKAGES
fi
for t in clang clang++ autoconf m4 make zip unzip file python3 patch; do
  command -v "$t" >/dev/null || { echo "setup: no $t (APT=1 installs what is missing)" >&2; exit 1; }
done

if [[ ! -x "$EMSDK/emsdk" ]]; then git clone -q https://github.com/emscripten-core/emsdk "$EMSDK"; fi
if ! grep -q "^\"$EMSDK_VERSION\"" "$EMSDK/upstream/emscripten/emscripten-version.txt" 2>/dev/null; then
  "$EMSDK/emsdk" install "$EMSDK_VERSION" && "$EMSDK/emsdk" activate "$EMSDK_VERSION"
fi
# Host clang links with lld: emsdk's.
mkdir -p "$D/hostbin" && ln -sfn "$EMSDK/upstream/bin/lld" "$D/hostbin/ld.lld"

# The JDK's source: the commit and checksum browser-jvm pins, its patches, then ours.
if [[ ! -f "$D/jdksrc/.wjasm-patched" ]]; then
  eval "$(python3 - "$S/browser-jvm/MODULE.bazel" <<'PY'
import re, sys
s = open(sys.argv[1]).read()
c = re.search(r'OPENJDK_COMMIT = "([0-9a-f]+)"', s).group(1)
h = re.search(r'name = "openjdk_src".*?sha256 = "([0-9a-f]+)"', s, re.S).group(1)
print(f'JDK_COMMIT={c} JDK_SHA={h}')
PY
)"
  rm -rf "$D/jdksrc" && mkdir "$D/jdksrc"
  if (fetch "https://github.com/openjdk/jdk27u/archive/$JDK_COMMIT.tar.gz" "$JDK_SHA" "$D/jdk27u.tar.gz"); then
    tar xzf "$D/jdk27u.tar.gz" -C "$D/jdksrc" --strip-components=1
  else
    # Where archives are refused but git is not (a cloud session): the same commit, which git itself checks.
    say "no archive: fetching the commit with git"
    git init -q "$D/jdksrc"
    git -C "$D/jdksrc" fetch -q --depth 1 https://github.com/openjdk/jdk27u "$JDK_COMMIT"
    git -C "$D/jdksrc" -c advice.detachedHead=false checkout -q "$JDK_COMMIT"
    rm -rf "$D/jdksrc/.git"
  fi
  say "patching the JDK's source"
  for p in "$S"/browser-jvm/third_party/openjdk/patches/*.patch "$S/aot/hotspot-aot.patch"; do
    patch -s -p1 -d "$D/jdksrc" < "$p"
  done
  touch "$D/jdksrc/.wjasm-patched"
fi

# libffi, which Zero calls native code through. -pthread: the JVM is linked with shared memory.
if [[ ! -f "$D/libffi-wasm/lib/libffi.a" ]]; then
  fetch https://github.com/libffi/libffi/releases/download/v3.8.2/libffi-3.8.2.tar.gz \
    a699fda2b090c4b46cb79cf60c4dacfce480eb05742c0de66acf3af174a47f92 "$D/libffi.tar.gz"
  B="$D/libffi-build"; rm -rf "$B" && mkdir "$B" && tar xzf "$D/libffi.tar.gz" -C "$B" --strip-components=1
  (cd "$B" && source "$EMSDK/emsdk_env.sh" >/dev/null 2>&1
   CFLAGS="-Wall -O2 -pthread -fexceptions" emconfigure ./configure --host=wasm32-unknown-emscripten \
     --prefix="$D/libffi-wasm" --enable-static --disable-shared --disable-dependency-tracking --disable-builddir \
     --disable-multi-os-directory --disable-raw-api --disable-docs > configure.log 2>&1 &&
   emmake make -j"$(nproc)" install > make.log 2>&1) || { echo "setup: libffi failed: see $B/*.log" >&2; exit 1; }
fi
say "ready: ./build.sh host && ./build.sh configure && jit/install-hotspot.sh"

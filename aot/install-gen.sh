#!/usr/bin/env bash
# Put a compiler output (aotgen_*.cpp) into HotSpot's cpu/zero, rebuild java.wasm and package it as
# out/<site> (default snap-aot).   aot/install-gen.sh <gen dir> [site]
set -euo pipefail
S="$(cd "$(dirname "$0")/.." && pwd)"
GEN="$(cd "$1" && pwd)"; SITE="${2:-snap-aot}"
Z="$S/deps/jdksrc/src/hotspot/cpu/zero"
find "$Z" -maxdepth 1 -name 'aotgen_*.cpp' -delete
cp "$GEN"/aotgen_*.cpp "$Z"/
cd "$S"
# A platform's natives come in as for any build: SHIMS and EXTRA_LINK (build.sh), passed through.
SNAP=1 ./build.sh make static-jdk-image > build/aot-build.log 2>&1 || { grep -E "error|Error" build/aot-build.log | head -40; exit 1; }
JMODS_EXTRA="$S/build/desktop-jmod" ./package.sh "$SITE" java.desktop > build/package-aot.log 2>&1
ls -la "out/$SITE/java.wasm"

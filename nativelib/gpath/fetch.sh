#!/usr/bin/env bash
# Fetch androidx graphics-path's C++ sources (Apache-2.0) into build/nativelib/gpath-src, at the last
# commit that changed them before graphics-path 1.1.0's binaries (794e380, 2024-04-24; later commits only
# move the build to ClangBuildService and add -O3).
set -euo pipefail
S="$(cd "$(dirname "$0")/../.." && pwd)"
C=794e3806700833665f48f56f7dd3581642a6057f
OUT="$S/build/nativelib/gpath-src"
B="https://raw.githubusercontent.com/androidx/androidx/$C/graphics/graphics-path"
mkdir -p "$OUT/math"
for f in Conic.cpp Conic.h Path.h PathIterator.cpp PathIterator.h pathway.cpp scalar.h \
         math/TVecHelpers.h math/compiler.h math/vec2.h; do
  curl -sSf -o "$OUT/$f" "$B/src/main/cpp/$f"
done
curl -sSf -o "$OUT/build.gradle" "$B/build.gradle"
echo "$OUT"

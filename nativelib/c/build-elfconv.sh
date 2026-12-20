#!/usr/bin/env bash
# Builds elfconv's lifter (aarch64 only) and the rebias tool in the jammy toolchain (fetch-toolchain.sh first).
set -euo pipefail
N=$(cd "$(dirname "$0")" && pwd)
B=$N/../../build/nativelib/c
cd "$B/elfconv"
[[ -d build ]] || "$N/jammy.sh" env ELFCONV_AARCH64=1 ./scripts/build.sh || true  # its remill test targets fail: ignored
cd build && "$N/jammy.sh" ninja -k 0 > /dev/null || true  # again: the remill test targets fail, the rest builds
test -x lifter/elflift
mkdir -p "$B/tools"
for t in rebias split pieces; do
  "$N/jammy.sh" bash -c "clang++ -O1 -std=c++17 \$(llvm-config --cxxflags) $N/tools/$t.cpp -o $B/tools/$t \$(llvm-config --ldflags --libs core irreader bitwriter transformutils)"
done
echo "elflift: $B/elfconv/build/lifter/elflift  rebias: $B/tools/rebias"

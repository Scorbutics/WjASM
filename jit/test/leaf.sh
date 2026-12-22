#!/usr/bin/env bash
# jit/jit_leaf.cpp against the Java code it stands for (leaf.cpp), natively. No HotSpot, a few seconds.
set -euo pipefail
S="$(cd "$(dirname "$0")/../.." && pwd)"
mkdir -p "$S/build/jit-check"
clang++ -std=c++17 -O1 -g -Wno-psabi -fsanitize=address,undefined -fno-sanitize=alignment -o "$S/build/jit-check/leaf" "$S/jit/test/leaf.cpp" "$S/jit/jit_leaf.cpp"
"$S/build/jit-check/leaf"

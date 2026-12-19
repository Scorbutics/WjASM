#!/usr/bin/env bash
# Option C's tools: elfconv at a fixed commit, patched (elfconv.patch), and the toolchain it builds with
# (Ubuntu 22.04, LLVM 16, CMake 3.22): the first three layers of elfconv's own image, ghcr.io/yomaytk/elfconv,
# unpacked into $JAMMY without Docker (jammy.sh runs commands in it with bubblewrap). About 1.7 GB.
# (The spike fetched these layers by hand the same way; this script writes those steps down.)
set -euo pipefail
N=$(cd "$(dirname "$0")" && pwd)
B=$N/../../build/nativelib/c
JAMMY=${JAMMY:-$HOME/.cache/wjasm-c/jammy-llvm16}
COMMIT=8bfe808601181678ab3ec7b17d52646e2d47fe02
mkdir -p "$B"
if [[ ! -d $B/elfconv ]]; then
  git clone https://github.com/yomaytk/elfconv "$B/elfconv"
  git -C "$B/elfconv" checkout -q $COMMIT
  git -C "$B/elfconv" apply "$N/elfconv.patch"
fi
if [[ ! -x $JAMMY/usr/lib/llvm-16/bin/clang ]]; then
  mkdir -p "$JAMMY"
  T=$(curl -s "https://ghcr.io/token?scope=repository:yomaytk/elfconv:pull" | python3 -c 'import json,sys; print(json.load(sys.stdin)["token"])')
  A=(-H "Authorization: Bearer $T")
  IDX=$(curl -s "${A[@]}" -H "Accept: application/vnd.oci.image.index.v1+json,application/vnd.docker.distribution.manifest.list.v2+json" \
    https://ghcr.io/v2/yomaytk/elfconv/manifests/latest)
  M=$(echo "$IDX" | python3 -c 'import json,sys; d=json.load(sys.stdin); print(next(m["digest"] for m in d["manifests"] if m["platform"]["architecture"]=="amd64"))')
  LAYERS=$(curl -s "${A[@]}" -H "Accept: application/vnd.oci.image.manifest.v1+json,application/vnd.docker.distribution.manifest.v2+json" \
    "https://ghcr.io/v2/yomaytk/elfconv/manifests/$M" | python3 -c 'import json,sys; [print(l["digest"]) for l in json.load(sys.stdin)["layers"][:3]]')
  for L in $LAYERS; do
    curl -sL "${A[@]}" "https://ghcr.io/v2/yomaytk/elfconv/blobs/$L" | tar -xz -C "$JAMMY" --no-same-owner --exclude='dev/*'
  done
fi
echo "elfconv: $B/elfconv  toolchain: $JAMMY"

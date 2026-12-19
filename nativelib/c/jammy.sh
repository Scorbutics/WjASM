#!/usr/bin/env bash
# Runs a command in elfconv's own toolchain (Ubuntu 22.04, LLVM 16, CMake 3.22: the first three layers of
# ghcr.io/yomaytk/elfconv, unpacked by nativelib/c/fetch-toolchain.sh into $JAMMY), unprivileged with
# bubblewrap. /mnt/dev and $HOME are bound at the same paths.
#   nativelib/c/jammy.sh <command...>
set -euo pipefail
JAMMY=${JAMMY:-$HOME/.cache/wjasm-c/jammy-llvm16}
exec bwrap --bind "$JAMMY" / --dev /dev --proc /proc --tmpfs /tmp --bind /mnt/dev /mnt/dev --bind "$HOME" "$HOME" \
  --ro-bind /etc/resolv.conf /etc/resolv.conf --setenv PATH /usr/lib/llvm-16/bin:/usr/local/bin:/usr/bin:/bin \
  --setenv HOME "$HOME" --chdir "$PWD" "$@"

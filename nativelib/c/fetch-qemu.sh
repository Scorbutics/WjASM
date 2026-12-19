#!/usr/bin/env bash
# The second arm64 reference: QEMU's user mode, from Ubuntu's or Debian's archive (apt checks its signature), unpacked
# into build/nativelib/qemu. Needs no root; nothing is installed.
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd)/build/nativelib/qemu
mkdir -p "$Q/deb" "$Q/root"
(cd "$Q/deb" && rm -f ./*.deb && apt-get download qemu-user)
dpkg-deb --fsys-tarfile "$Q"/deb/qemu-user_*.deb | tar -x -C "$Q/root" ./usr/bin/qemu-aarch64 ./usr/share/doc/qemu-user/copyright
rm -rf "$Q/deb"
"$Q/root/usr/bin/qemu-aarch64" --version | head -n 1

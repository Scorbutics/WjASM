#!/usr/bin/env python3
"""Option C: records in a library's module which .so it was made from, for the loader (rt/jvm.inc) to check.

    stamp.py MODULE.wasm LIB.so

Appends a custom section "ecv.so": the .so's size and so_hash() of its bytes, two little-endian u64. A module that
is stamped already is refused. The loader computes the same of the lib<name>.so beside lib<name>.so.wasm, and refuses
a module made from another file (an app updated, its old translation left beside it).
"""
import struct
import sys

SECTION = b"ecv.so"
M64 = (1 << 64) - 1


def so_hash(data):
    """Not a cryptographic hash: it tells one build of a library from another, fast enough to run at each load (and
    the same in rt/jvm.inc)."""
    data += b"\0" * (-len(data) % 8)
    h = len(data) ^ 0x6A09E667F3BCC908
    for (w,) in struct.iter_unpack("<Q", data):
        h = ((h ^ w) * 0x9E3779B97F4A7C15) & M64
        h ^= h >> 29
    return h


def uleb(n):
    out = bytearray()
    while True:
        b, n = n & 0x7F, n >> 7
        out.append(b | (0x80 if n else 0))
        if not n:
            return bytes(out)


def stamp(wasm, so):
    with open(so, "rb") as f:
        data = f.read()
    with open(wasm, "rb") as f:
        module = f.read()
    if not module.startswith(b"\0asm\1\0\0\0"):
        sys.exit("%s: not a WebAssembly module" % wasm)
    if stamped(module):
        sys.exit("%s: stamped already" % wasm)
    body = uleb(len(SECTION)) + SECTION + struct.pack("<QQ", len(data), so_hash(data))
    with open(wasm, "ab") as f:
        f.write(b"\0" + uleb(len(body)) + body)


def stamped(module):
    p = 8
    while p < len(module):
        sid, p = module[p], p + 1
        size = shift = 0
        while True:
            b, p = module[p], p + 1
            size |= (b & 0x7F) << shift
            shift += 7
            if not b & 0x80:
                break
        if sid == 0 and module[p:p + 1 + len(SECTION)] == bytes([len(SECTION)]) + SECTION:
            return True
        p += size
    return False


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    stamp(*sys.argv[1:])

#!/usr/bin/env python3
"""Option C: records in a library's module which .so it was made from, for the loader (rt/jvm.inc) to check.

    stamp.py MODULE.wasm LIB.so [--image REBASED.so] [--main MAIN.wasm]

Appends a custom section "ecv.so": the .so's size and so_hash() of its bytes, two little-endian u64. A module that
is stamped already is refused. The loader computes the same of the lib<name>.so beside lib<name>.so.wasm, and refuses
a module made from another file (an app updated, its old translation left beside it).

--image: a module whose embedded ELF was left out (tools/pieces.cpp) gets a section "ecv.elf": how REBASED.so (lift.sh's,
the image the library was translated from) differs from LIB.so, from which the loader makes it again. Its size (uleb), the
number of runs (uleb), then for each run the bytes skipped since the last one (uleb), its length (uleb) and its bytes.
--main: a cold module (tools/pieces.cpp) gets a section "ecv.main": so_hash() of its main module, which the loader checks.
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


def section(name, body):
    body = uleb(len(name)) + name + body
    return b"\0" + uleb(len(body)) + body


def image_runs(so, image):
    """How IMAGE differs from SO, in runs (near differences together)."""
    if len(image) < len(so):
        sys.exit("the rebased image is smaller than the library")
    runs, at, i, n = [], 0, 0, len(so)
    while i < n:
        if so[i] == image[i]:
            i += 1
            continue
        start = end = i
        while i < n and i - end <= 8:  # (a few equal bytes in a run cost less than a new run)
            if so[i] != image[i]:
                end = i
            i += 1
        runs.append(uleb(start - at) + uleb(end + 1 - start) + image[start:end + 1])
        at = end + 1
    if len(image) > n:
        runs.append(uleb(n - at) + uleb(len(image) - n) + image[n:])
    return uleb(len(image)) + uleb(len(runs)) + b"".join(runs)


def stamp(wasm, so, image=None, main=None):
    with open(so, "rb") as f:
        data = f.read()
    with open(wasm, "rb") as f:
        module = f.read()
    if not module.startswith(b"\0asm\1\0\0\0"):
        sys.exit("%s: not a WebAssembly module" % wasm)
    if stamped(module):
        sys.exit("%s: stamped already" % wasm)
    out = section(SECTION, struct.pack("<QQ", len(data), so_hash(data)))
    if image:
        with open(image, "rb") as f:
            out += section(b"ecv.elf", image_runs(data, f.read()))
    if main:
        with open(main, "rb") as f:
            out += section(b"ecv.main", struct.pack("<Q", so_hash(f.read())))
    with open(wasm, "ab") as f:
        f.write(out)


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
    a = sys.argv[1:]
    opt = {k: a[a.index(k) + 1] for k in ("--image", "--main") if k in a}
    pos = [x for i, x in enumerate(a) if not x.startswith("--") and (i == 0 or a[i - 1] not in opt)]
    if len(pos) != 2:
        sys.exit(__doc__)
    stamp(*pos, image=opt.get("--image"), main=opt.get("--main"))

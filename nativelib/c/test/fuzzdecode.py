#!/usr/bin/env python3
"""Option C: the lifter must survive any instruction word (a library's data can be read as code).
Writes an arm64 assembly file of one-instruction functions: random words, and words of a real library with a few
bits flipped. Branches are left out (their targets would be the test's own gaps). To lift it:
  fuzzdecode.py SEED COUNT lib.so > f.S; clang --target=aarch64-linux-android30 -shared -nostdlib -o f.so f.S
  W=dir nativelib/c/lift.sh f.so fuzz 0x7e5720000000 f_0
usage: fuzzdecode.py SEED COUNT lib.so"""
import random
import struct
import sys

random.seed(int(sys.argv[1]))
count, b = int(sys.argv[2]), open(sys.argv[3], "rb").read()
code = []
shoff, = struct.unpack_from("<Q", b, 40)
for i in range(struct.unpack_from("<H", b, 60)[0]):
    _, typ, flags, _, off, size = struct.unpack_from("<IIQQQQ", b, shoff + 64 * i)
    if typ == 1 and flags & 4:
        code += [w for w, in struct.iter_unpack("<I", b[off:off + size // 4 * 4])]
words = set()
while len(words) < count:
    w = random.getrandbits(32)
    if len(words) % 2:
        w = random.choice(code)
        for _ in range(random.randint(1, 3)):
            w ^= 1 << random.randrange(32)
    if w >> 26 & 7 == 5 and w >> 24 != 0xD5:  # branches and exceptions
        continue
    words.add(w)
print(".text")
for i, w in enumerate(sorted(words)):
    print(f".globl f_{i}\n.type f_{i},%function\nf_{i}: .inst {w:#010x}\n ret\n.size f_{i},.-f_{i}")

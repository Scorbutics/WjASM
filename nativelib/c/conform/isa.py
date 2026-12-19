#!/usr/bin/env python3
"""Option C conformance for the instruction set itself, not only the instructions of the libraries at hand:
an arm64 library holding a few encodings of every instruction form that a CPU (CPU below) has.

Every combination of an instruction's bits 31-10 (the operation, its options and the second register) is
disassembled, the two low registers being random, and the valid ones are sorted into forms as in gen.py. The
library is then an input of gen.py like any other: nativelib/c/conform/build.sh OUT.so
usage: isa.py OUT.so [PER_FORM [SEED]]"""
import collections
import os
import random
import re
import struct
import subprocess
import sys
import tempfile

out = sys.argv[1]
per_form = int(sys.argv[2]) if len(sys.argv) > 2 else 3
random.seed(int(sys.argv[3]) if len(sys.argv) > 3 else 1)
NDK = os.path.expanduser("~/Android/Sdk/ndk/28.2.13676358/toolchains/llvm/prebuilt/linux-x86_64/bin/")
CPU = ["--mcpu=cortex-a76", "--mattr=+aes,+sha2,+sha3"]  # armv8.2-a, what Android phones have had since 2019
here = os.path.dirname(os.path.abspath(__file__))
gen = open(os.path.join(here, "gen.py")).read()
exec(gen[gen.index("SKIP_MN = "):gen.index("seen, users = ")])  # SKIP_MN, MEM, form()

forms, seen = collections.defaultdict(list), collections.Counter()
with tempfile.TemporaryDirectory(dir=os.path.dirname(os.path.abspath(out))) as d:
    for low in range(2):
        elf = bytearray()
        for hi in range(1 << 22):
            if hi >> 16 & 7 == 5 and hi >> 14 != 0xD5:  # branches and exceptions; 0xD5: the system instructions
                continue
            elf += struct.pack("<I", hi << 10 | random.getrandbits(10))
        open(d + "/w.bin", "wb").write(elf)
        open(d + "/w.S", "w").write('.text\nf: .inst 0xd503201f\n.incbin "%s/w.bin"\n' % d)
        subprocess.run([NDK + "clang", "--target=aarch64-linux-android30", "-c", "-o", d + "/w.o", d + "/w.S"], check=True)
        # .incbin is data to the mapping symbols; without any, all of it is code.
        subprocess.run([NDK + "llvm-objcopy", "--strip-all", d + "/w.o"], check=True)
        p = subprocess.Popen([NDK + "llvm-objdump", "-D", "-j", ".text", *CPU, d + "/w.o"], stdout=subprocess.PIPE, text=True)
        for line in p.stdout:
            m = re.match(r"\s*[0-9a-f]+:\s+([0-9a-f]{8})\s+(\S+)\s*(.*)", line)
            if not m or m[2] in ("<unknown>", "udf", "sysl") or SKIP_MN.match(m[2]) or (MEM.match(m[2]) and "[" not in m[3]):
                continue
            k = form(m[2], m[3])
            seen[k] += 1  # a uniform sample of each form's encodings
            if len(forms[k]) < per_form:
                forms[k].append(m[1])
            elif random.randrange(seen[k]) < per_form:
                forms[k][random.randrange(per_form)] = m[1]
    words = sorted({w for v in forms.values() for w in v})
    open(d + "/o.S", "w").write(".text\n" + "".join(
        f".globl f_{w}\n.type f_{w},%function\nf_{w}: .inst 0x{w}\n ret\n.size f_{w},.-f_{w}\n" for w in words))
    subprocess.run([NDK + "clang", "--target=aarch64-linux-android30", "-shared", "-nostdlib", "-o", out, d + "/o.S"], check=True)
print(len(forms), "forms,", len(words), "encodings,", sum(seen.values()), "valid words seen")

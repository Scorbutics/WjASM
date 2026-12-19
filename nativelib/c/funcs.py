#!/usr/bin/env python3
"""List the function entry points of a stripped AArch64 ELF (a rebased .so), for the lifter.

A stripped NDK library exports few functions (JNI_OnLoad, Java_*); its natives registered through
RegisterNatives are static functions found only through data. Entry points are collected from:
  - defined FUNC symbols in .dynsym and .symtab;
  - global symbols without a type in executable sections: assembly that has no .type (Ruby's coroutine_transfer);
  - .eh_frame FDE initial locations (readelf --debug-dump=frames);
  - R_AARCH64_RELATIVE addends that land in an executable segment (function pointers in data:
    JNINativeMethod tables, vtables, init arrays), unless inside the range of an FDE: those are labels
    (GCC's computed goto: Ruby's interpreter loop);
  - BL targets in executable sections (a linear sweep: every 0b100101 imm26 word). Assembly keeps constants
    there (OpenSSL's P-256 table is 150 KB), and some read as calls: one from outside every FDE into the
    middle of another function's is such a constant;
  - B targets in another function that no FDE covers: assembly without unwind information, reached by a tail
    call only (libunwind's register restore, in some builds).
Prints "name addr" lines (fn_<addr> for unnamed ones).
usage: funcs.py lib.so
"""
import bisect
import re
import struct
import subprocess
import sys

path = sys.argv[1]
b = open(path, "rb").read()
e_phoff, e_shoff = struct.unpack_from("<QQ", b, 32)
e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHHHH", b, 54)
ph = [struct.unpack_from("<IIQQQQQQ", b, e_phoff + i * e_phentsize) for i in range(e_phnum)]
sh = [struct.unpack_from("<IIQQQQIIQQ", b, e_shoff + i * e_shentsize) for i in range(e_shnum)]
# Executable *sections*, not segments: .rodata shares the R E segment, and its strings are RELATIVE targets too.
execs = [(s[3], s[3] + s[5]) for s in sh if s[2] & 4]
in_exec = lambda a: a % 4 == 0 and any(lo <= a < hi for lo, hi in execs)
shstr = sh[e_shstrndx][4]
secname = lambda s: b[shstr + s[0]:b.index(b"\0", shstr + s[0])].decode()

out = subprocess.run(["readelf", "--debug-dump=frames", path], capture_output=True, text=True).stdout
fdes = sorted((int(m.group(1), 16), int(m.group(2), 16))
              for m in re.finditer(r"FDE cie=\w+ pc=([0-9a-f]+)\.\.([0-9a-f]+)", out))
fde_starts = [lo for lo, _ in fdes]


def inside_function(a):
    i = bisect.bisect_right(fde_starts, a) - 1
    return i >= 0 and fdes[i][0] < a < fdes[i][1]


fde_set = set(fde_starts)
covered = lambda a: inside_function(a) or a in fde_set
found, untyped = {}, {}
for s in sh:
    if s[1] in (2, 11):  # SYMTAB, DYNSYM
        stro = sh[s[6]][4]
        for o in range(s[4], s[4] + s[5], 24):
            st_name, st_info, _, st_shndx, st_value = struct.unpack_from("<IBBHQ", b, o)
            if st_shndx and (st_info & 0xF) == 2 and st_value:
                found[st_value] = b[stro + st_name:b.index(b"\0", stro + st_name)].decode().split("@")[0]
            elif st_shndx and st_info & 0xF == 0 and st_info >> 4 and in_exec(st_value) and not inside_function(st_value):
                untyped[st_value] = b[stro + st_name:b.index(b"\0", stro + st_name)].decode().split("@")[0]
    if s[1] == 4:  # RELA
        for o in range(s[4], s[4] + s[5], 24):
            _, info, addend = struct.unpack_from("<QQq", b, o)
            if (info & 0xFFFFFFFF) == 1027 and in_exec(addend) and not inside_function(addend):
                found.setdefault(addend, None)
    if s[2] & 4 and s[1] == 1:  # SHF_EXECINSTR, PROGBITS: BL targets
        for o in range(s[4], s[4] + s[5], 4):
            w = struct.unpack_from("<I", b, o)[0]
            if w >> 26 == 0b100101:
                imm = w & 0x3FFFFFF
                imm = imm - (1 << 26) if imm & (1 << 25) else imm
                pc = s[3] + (o - s[4])
                t = pc + imm * 4
                if in_exec(t) and not (inside_function(t) and not covered(pc)):
                    found.setdefault(t, None)
for lo in fde_starts:
    found.setdefault(lo, None)
for a, name in untyped.items():
    found[a] = found.get(a) or name
starts = sorted(found)
owner = lambda a: bisect.bisect_right(starts, a)
for s in sh:
    if s[2] & 4 and s[1] == 1:
        for o in range(s[4], s[4] + s[5], 4):
            w = struct.unpack_from("<I", b, o)[0]
            if w >> 26 == 0b000101:
                pc = s[3] + (o - s[4])
                t = pc + ((w & 0x3FFFFFF) - ((w & 1 << 25) << 1)) * 4
                if in_exec(t) and t not in found and owner(t) != owner(pc) and not covered(t):
                    found[t] = None
for a in sorted(found):
    print(found[a] or f"fn_{a:x}", f"{a:#x}")

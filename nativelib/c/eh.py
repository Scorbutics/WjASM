#!/usr/bin/env python3
"""Where translated code can be re-entered other than by a call, for C++ exceptions and longjmp.

An unwinder or longjmp ends by loading every register and jumping into the middle of a function whose
activation is further up the stack. The translated function must be able to start there, so those places
are found beforehand:
  - landing pads: the call-site tables (.gcc_except_table) the .eh_frame's FDEs point to;
  - the return address of every call to setjmp, _setjmp or sigsetjmp (through the PLT).
Prints, for a rebased .so and the function list funcs.py made of it:
  guard FUNC      a function that has such places: it runs inside a host try (rt/ecv_rt.cpp)
  reentry ADDR    one of them
  restore FUNC    a function that loads all registers and returns to another address
                  (libunwind's __libunwind_Registers_arm64_jumpto)
  switch FUNC     a function that may return on another stack than its caller's (stack.py, rt/fibers.inc)
usage: eh.py lib.so lib.funcs
"""
import bisect
import re
import struct
import sys

import stack

SETJMP = {"setjmp", "_setjmp", "sigsetjmp"}


class Reader:
    def __init__(self, image, addr):
        self.image, self.a = image, addr

    def take(self, n):
        v = self.image(self.a, n)
        self.a += n
        return v

    def u8(self):
        return self.take(1)[0]

    def uleb(self):
        r = s = 0
        while True:
            c = self.u8()
            r |= (c & 0x7F) << s
            s += 7
            if not c & 0x80:
                return r

    def sleb(self):
        r = s = 0
        while True:
            c = self.u8()
            r |= (c & 0x7F) << s
            s += 7
            if not c & 0x80:
                return r - (1 << s) if c & 0x40 else r

    def enc(self, e):
        """A DW_EH_PE pointer; None if omitted. Indirect ones give the pointer's address."""
        if e == 0xFF:
            return None
        at, f = self.a, e & 0x0F
        if f == 0x01:
            v = self.uleb()
        elif f == 0x09:
            v = self.sleb()
        else:
            c = {0x00: "<Q", 0x02: "<H", 0x03: "<I", 0x04: "<Q", 0x0A: "<h", 0x0B: "<i", 0x0C: "<q"}[f]
            v = struct.unpack(c, self.take(struct.calcsize(c)))[0]
        if v and e & 0x70 == 0x10:
            v += at
        elif v and e & 0x70:
            raise ValueError("DW_EH_PE encoding %#x" % e)
        return v & 0xFFFFFFFFFFFFFFFF


def analyse(path, funcs):
    b = open(path, "rb").read()
    phoff, shoff = struct.unpack_from("<QQ", b, 32)
    _, _, _, shentsize, shnum, shstrndx = struct.unpack_from("<HHHHHH", b, 52)
    sh = [struct.unpack_from("<IIQQQQIIQQ", b, shoff + i * shentsize) for i in range(shnum)]
    name = lambda off, o: b[off + o:b.index(b"\0", off + o)].decode()
    secs = {name(sh[shstrndx][4], s[0]): s for s in sh}
    alloc = [s for s in sh if s[2] & 2 and s[1] != 8]

    def image(a, n):
        for s in alloc:
            if s[3] <= a and a + n <= s[3] + s[5]:
                return b[s[4] + a - s[3]:s[4] + a - s[3] + n]
        raise ValueError("address %#x is in no section" % a)

    starts = sorted(int(l.split()[1], 16) for l in open(funcs))
    owner = lambda a: starts[bisect.bisect_right(starts, a) - 1]
    reentry, split, pads, ends = {}, [], 0, {}

    if ".eh_frame" in secs:
        s = secs[".eh_frame"]
        a, end, cies = s[3], s[3] + s[5], {}
        while a + 4 <= end:
            n = struct.unpack("<I", image(a, 4))[0]
            if n == 0:
                a += 4
                continue
            if n == 0xFFFFFFFF:
                raise ValueError("64-bit .eh_frame")
            r = Reader(image, a + 4)
            idp = r.a
            cid = struct.unpack("<I", r.take(4))[0]
            if cid == 0:
                r.u8()  # version
                aug = b""
                while (c := r.take(1)) != b"\0":
                    aug += c
                r.uleb(), r.sleb(), r.uleb()  # code and data alignment, return address register
                fde, lsda = 0, 0xFF
                if aug[:1] == b"z":
                    r.uleb()
                    for c in aug[1:].decode():
                        if c == "L":
                            lsda = r.u8()
                        elif c == "P":
                            r.enc(r.u8())
                        elif c == "R":
                            fde = r.u8()
                cies[a] = (aug[:1] == b"z", fde, lsda)
            else:
                z, fde, lsda = cies[idp - cid]
                lo = r.enc(fde)
                size = r.enc(fde & 0x0F)
                ends[lo] = lo + size
                if z:
                    r.uleb()
                table = r.enc(lsda) if lsda != 0xFF else None
                if table:
                    t = Reader(image, table)
                    base = t.enc(t.u8())
                    base = lo if base is None else base
                    if t.u8() != 0xFF:
                        t.uleb()
                    cs = t.u8()
                    stop = t.uleb()
                    stop += t.a
                    while t.a < stop:
                        t.enc(cs), t.enc(cs)
                        pad = t.enc(cs)
                        t.uleb()
                        if pad:
                            pad += base
                            pads += 1
                            reentry[pad] = owner(pad)
                            if not lo <= pad < lo + size or owner(pad) != lo:
                                split.append((lo, pad, owner(pad)))
            a += 4 + n

    # setjmp: PLT stubs (adrp x16; ldr x17, [x16, #lo]) -> the import in the slot they load.
    slots, local, labels = {}, {}, set()  # labels: functions with an address inside them in data, for computed jumps
    for s in sh:
        if s[1] != 4:
            continue
        sym, strs = sh[s[6]], sh[sh[s[6]][6]]
        for o in range(s[4], s[4] + s[5], 24):
            off, info, addend = struct.unpack_from("<QQq", b, o)
            if info & 0xFFFFFFFF == 1027 and addend >= starts[0] and owner(addend) != addend:
                labels.add(owner(addend))
            if info & 0xFFFFFFFF in (1025, 1026):
                st = struct.unpack_from("<I", b, sym[4] + 24 * (info >> 32))[0]
                slots[off] = name(strs[4], st).split("@")[0]
                local[off] = struct.unpack_from("<Q", b, sym[4] + 24 * (info >> 32) + 8)[0]
    stubs, own = {}, {}  # own: the stubs of functions the library defines itself
    if ".plt" in secs:
        s = secs[".plt"]
        w = struct.unpack_from("<%dI" % (s[5] // 4), b, s[4])
        for i in range(len(w) - 1):
            if w[i] & 0x9F00001F == 0x90000010 and w[i + 1] & 0xFFC003FF == 0xF9400211:
                imm = (w[i] >> 5 & 0x7FFFF) << 2 | w[i] >> 29 & 3
                imm -= (imm & 1 << 20) << 1
                pc = s[3] + 4 * i
                at = (pc & ~0xFFF) + (imm << 12) + (w[i + 1] >> 10 & 0xFFF) * 8
                stubs[pc] = slots.get(at)
                if local.get(at):
                    own[pc] = local[at]
    jumps, restore = 0, []
    for s in sh:
        if not s[2] & 4 or s[1] != 1:
            continue
        w = struct.unpack_from("<%dI" % (s[5] // 4), b, s[4])
        for i, x in enumerate(w):
            pc = s[3] + 4 * i
            if x >> 26 == 0b100101:
                imm = x & 0x3FFFFFF
                imm -= (imm & 1 << 25) << 1
                if stubs.get(pc + 4 * imm) in SETJMP:
                    jumps += 1
                    reentry[pc + 4] = owner(pc + 4)
                    if owner(pc + 4) != owner(pc):
                        split.append((owner(pc), pc + 4, owner(pc + 4)))
            elif x == 0xD65F03C0:  # ret, after `mov sp, xN` (not x29) and an x30 loaded through another register
                f = w[max(0, (owner(pc) - s[3]) // 4):i]
                if any(y & 0xFFFFFC1F == 0x9100001F and y >> 5 & 31 != 29 for y in f[-8:]) and any(
                        (y & 0xFFC0001F == 0xF940001E and y >> 5 & 31 != 31) or
                        (y & 0xFFC00000 == 0xA9400000 and 30 in (y & 31, y >> 10 & 31) and y >> 5 & 31 not in (29, 31))
                        for y in f) and not any(  # and which saves no x30: a switch of stacks does
                        y & 0x7FC00000 in (0x29000000, 0x29800000, 0x28800000) and 30 in (y & 31, y >> 10 & 31) or
                        y & 0xFFC0001F == 0xF900001E or y & 0xFFE0001F == 0xF800001E for y in f):
                    restore.append(owner(pc))
    functions = {}
    for s in sh:
        if s[2] & 4 and s[1] == 1:
            w = struct.unpack_from("<%dI" % (s[5] // 4), b, s[4])
            i, stop = bisect.bisect_left(starts, s[3]), s[3] + s[5]
            while i < len(starts) and starts[i] < stop:
                f, i = starts[i], i + 1
                end = min(ends.get(f, stop), starts[i] if i < len(starts) else stop, stop)
                functions[f] = (w[(f - s[3]) // 4:(end - s[3]) // 4], f in labels)
    switch = stack.switches(functions, own) - set(restore)
    return {"reentry": reentry, "restore": restore, "split": split, "pads": pads, "setjmp": jumps,
            "switch": sorted(switch)}


if __name__ == "__main__":
    r = analyse(sys.argv[1], sys.argv[2])
    for f, at, o in r["split"]:
        print("eh.py: %#x is a re-entry point of %#x but lies in %#x" % (at, f, o), file=sys.stderr)
    print("eh.py: %d landing pads, %d setjmp calls, %d functions to guard, %d register restores" % (
        r["pads"], r["setjmp"], len(set(r["reentry"].values())), len(r["restore"])), file=sys.stderr)
    for f in sorted(set(r["reentry"].values())):
        print("guard %#x" % f)
    for a in sorted(r["reentry"]):
        print("reentry %#x" % a)
    for f in sorted(set(r["restore"])):
        print("restore %#x" % f)
    for f in r["switch"]:
        print("switch %#x" % f)
        print("eh.py: %#x may change to another stack, which needs JSPI" % f, file=sys.stderr)
    sys.exit(1 if r["split"] else 0)

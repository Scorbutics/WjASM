#!/usr/bin/env python3
"""Rebase an ELF64 shared object to a fixed load address, as a prelinker does.

Option C runs a translated library with guest address == wasm address. Its code is position independent,
but the translator bakes the PC of every instruction into the generated wasm. So the library is moved to
the address it will occupy in the wasm memory *before* it is lifted:
  - program headers, section addresses and the entry point move by BASE;
  - the dynamic section's address entries move by BASE;
  - defined symbols (.dynsym and .symtab) move by BASE;
  - every relocation's r_offset moves by BASE, and R_*_RELATIVE addends too (they are addresses).
Instructions are not touched: PC-relative code (ADRP/ADD, branches, eh_frame) moves with the image.
The type becomes ET_EXEC: the file now has one valid load address.

usage: rebase.py in.so out.so BASE [ENTRY_SYMBOL]
  BASE: e.g. 0x20000000, a multiple of the largest p_align. ENTRY_SYMBOL (default JNI_OnLoad, else the
  first defined function) becomes e_entry: elfconv's lifter wants one.
"""
import struct
import sys

PT_LOAD, PT_DYNAMIC = 1, 2
SHT_SYMTAB, SHT_RELA, SHT_DYNSYM = 2, 4, 11
SHN_UNDEF, SHN_ABS = 0, 0xFFF1
R_AARCH64_RELATIVE, R_X86_64_RELATIVE = 1027, 8
# Dynamic tags whose value is an address.
DT_ADDR = {3, 4, 5, 6, 7, 12, 13, 17, 23, 25, 26, 32, 36,  # PLTGOT HASH STRTAB SYMTAB RELA INIT FINI REL JMPREL INIT_ARRAY FINI_ARRAY PREINIT_ARRAY RELR
           0x6FFFFEF5, 0x6FFFFFF0, 0x6FFFFFFC, 0x6FFFFFFE,  # GNU_HASH VERSYM VERDEF VERNEED
           0x6FFFFEF6, 0x6FFFFEF7,  # TLSDESC_PLT TLSDESC_GOT
           0x6000000F, 0x60000011}  # ANDROID_REL ANDROID_RELA


def main():
    src, dst, base = sys.argv[1], sys.argv[2], int(sys.argv[3], 0)
    b = bytearray(open(src, "rb").read())
    assert b[:4] == b"\x7fELF" and b[4] == 2 and b[5] == 1, "ELF64 little-endian only"
    (e_type, e_machine, _, e_entry, e_phoff, e_shoff, _, _, e_phentsize, e_phnum, e_shentsize, e_shnum,
     _) = struct.unpack_from("<HHIQQQIHHHHHH", b, 16)
    assert e_type == 3, "not a shared object (ET_DYN)"
    relative = R_AARCH64_RELATIVE if e_machine == 183 else R_X86_64_RELATIVE

    for i in range(e_phnum):
        o = e_phoff + i * e_phentsize
        p_type, _, _, p_vaddr, p_paddr, _, p_memsz, p_align = struct.unpack_from("<IIQQQQQQ", b, o)
        if p_type == PT_LOAD and base % max(p_align, 1):
            sys.exit(f"BASE {base:#x} is not a multiple of p_align {p_align:#x}")
        if p_memsz or p_vaddr:
            struct.pack_into("<QQ", b, o + 16, p_vaddr + base, p_paddr + base)

    shdrs = []
    for i in range(e_shnum):
        o = e_shoff + i * e_shentsize
        sh = list(struct.unpack_from("<IIQQQQIIQQ", b, o))
        shdrs.append(sh)
        if sh[3]:  # sh_addr
            struct.pack_into("<Q", b, o + 16, sh[3] + base)

    for sh_name, sh_type, _, sh_addr, sh_offset, sh_size, sh_link, _, _, sh_entsize in shdrs:
        if sh_type in (SHT_SYMTAB, SHT_DYNSYM):
            for o in range(sh_offset, sh_offset + sh_size, 24):
                st_shndx, st_value = struct.unpack_from("<HQ", b, o + 6)
                # A thread_local symbol's value (STT_TLS, 6) is an offset in the TLS segment, not an address.
                if st_shndx not in (SHN_UNDEF, SHN_ABS) and st_value and b[o + 4] & 0xF != 6:
                    struct.pack_into("<Q", b, o + 8, st_value + base)
        elif sh_type == SHT_RELA:
            for o in range(sh_offset, sh_offset + sh_size, 24):
                r_offset, r_info, r_addend = struct.unpack_from("<QQq", b, o)
                r_addend += base if (r_info & 0xFFFFFFFF) == relative else 0
                struct.pack_into("<QQq", b, o, r_offset + base, r_info, r_addend)
        elif sh_type == 6:  # SHT_DYNAMIC
            for o in range(sh_offset, sh_offset + sh_size, 16):
                tag, val = struct.unpack_from("<qQ", b, o)
                if tag == 0:
                    break
                if tag in DT_ADDR and val:
                    struct.pack_into("<Q", b, o + 8, val + base)

    entry_name = sys.argv[4] if len(sys.argv) > 4 else "JNI_OnLoad"
    entry = 0
    for sh_name, sh_type, _, _, sh_offset, sh_size, sh_link, _, _, _ in shdrs:
        if sh_type != SHT_DYNSYM:
            continue
        stro = shdrs[sh_link][4]
        for o in range(sh_offset, sh_offset + sh_size, 24):
            st_name, st_info, _, st_shndx, st_value = struct.unpack_from("<IBBHQ", b, o)
            name = b[stro + st_name:b.index(b"\0", stro + st_name)].decode()
            if st_shndx != SHN_UNDEF and (st_info & 0xF) == 2 and (name == entry_name or not entry):
                entry = st_value  # already moved by BASE above
                if name == entry_name:
                    break
    struct.pack_into("<Q", b, 24, entry)
    struct.pack_into("<H", b, 16, 2)  # ET_EXEC
    open(dst, "wb").write(b)


if __name__ == "__main__":
    main()

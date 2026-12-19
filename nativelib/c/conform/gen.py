#!/usr/bin/env python3
"""Option C conformance: one test per distinct data-processing instruction of the given arm64 libraries.

Each test function t_<word>(in, out) loads x0-x29 and v0-v31 from `in`, sets NZCV by comparing two input words, runs the instruction word
(.inst) once, and stores the same registers to `out`. Memory instructions whose base register is not
sp/x30 run with that base register pointing at `in` (so they read the test's own input), an index register
holding a small offset (and, if only its low half counts, noise above), and after a store the memory it wrote is
part of the output. Branches, system instructions, PC-relative ones and anything touching sp/x30 are left out.

An instruction form (the mnemonic and the kinds of its operands) is tested with up to FORM of the encodings a
library has, spread over them: beyond that they differ in register numbers and immediates only.

The same tests run as a static arm64 program (the oracle, under unkernel) and as a translated .so
(nativelib/c/lift.sh), and run.c prints every output register for every input: diff the two.
The tests are split into OUT_DIR/part0, part1, ... (PART tests each): one lifted module holding them all
takes too much memory. Each part is a program of its own.
usage: gen.py OUT_DIR lib.so [lib.so ...]
"""
import os
import re
import subprocess
import sys

out_dir, libs = sys.argv[1], sys.argv[2:]
PART = 1500
FORM = 24
OD = os.path.expanduser("~/Android/Sdk/ndk/28.2.13676358/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-objdump")
# Exclusive loads and stores are left out (a pair of instructions around a monitor); atomics are tested
# as memory instructions.
SKIP_MN = re.compile(r"^(b|bl|br|blr|ret|cbn?z|tbn?z|b\..*|adrp?|mrs|msr|nop|bti|hint|pac.*|aut.*|dmb|dsb|isb|svc|brk|hlt|udf|"
                     r"prfm|ic|ld[a]?x[rp].*|st[l]?x[rp].*|clrex|sys|stg|stzg|st2g|stz2g|ldg|irg|addg|subg|.*\.word)$")
MEM = re.compile(r"^(ld|st|swp|cas)")
MEM_RMW = re.compile(r"^(swp|cas|ld(add|clr|eor|set|[su]m(ax|in)))")  # would store the address itself
WRITEBACK = re.compile(r"\]!|\],\s*(#|x\d)")
INDEX = re.compile(r"\[x\d+,\s*([xw])(\d+)(?:,\s*(\w+)(?:\s*#(0x[0-9a-f]+|\d+))?)?\]")


def form(mn, ops):
    """The instruction without its register numbers and immediates. A register list that wraps is another form."""
    r = [int(x) for x in re.findall(r"v(\d+)", (re.search(r"\{([^}]*)\}", ops) or [""])[0])]
    k = re.sub(r"\b([wxbhsdqv])\d+\b", r"\1N", re.sub(r"\s*//.*", "", ops))
    k = re.sub(r"#-?[0-9][0-9a-fx.]*(e[+-]?\d+)?", lambda m: "#-I" if "-" in m[0][:2] else "#I", k)
    return mn, re.sub(r"\[\d+\]", "[L]", k), any(b < a for a, b in zip(r, r[1:]))


seen, users = {}, {}
for lib in libs:
    forms = {}
    dis = subprocess.run([OD, "-d", lib], capture_output=True, text=True).stdout
    for line in dis.splitlines():
        m = re.match(r"\s*[0-9a-f]+:\s+([0-9a-f]{8})\s+(\S+)\s*(.*)", line)
        if not m:
            continue
        word, mn, ops = m.groups()
        if mn == "<unknown>" or SKIP_MN.match(mn) or re.search(r"\b(w?sp|x30|w30|lr)\b", ops):
            continue
        base = None
        if mn == "dc":  # zva is a store; the others change no state
            if not ops.startswith("zva"):
                continue
            base = ops.split()[1]
        elif MEM.match(mn):
            b = re.search(r"\[(x\d+)", ops)
            if not b:
                continue
            base = b.group(1)
            index = INDEX.search(ops)
            in_data = re.search(r"\b[xw]%s\b" % base[1:], ops.split("[")[0])
            if (WRITEBACK.search(ops) and in_data) or (index and index[2] == base[1:]) or (
                    re.search(r"\],\s*%s$" % base, ops)) or (in_data and MEM_RMW.match(mn)):
                continue  # unpredictable; or an address that cannot be kept small
        forms.setdefault(form(mn, ops), {})[word] = (mn, ops, base, os.path.basename(lib))
    for words in forms.values():
        w = sorted(words)
        for word in {w[i * len(w) // min(len(w), FORM)] for i in range(min(len(w), FORM))}:
            seen.setdefault(word, words[word])
            users.setdefault(word, set()).add(os.path.basename(lib))
# CONFORM_SKIP: a file of instruction words already tested with this lifter (translate_app.py's cache).
skip = set(open(os.environ["CONFORM_SKIP"]).read().split()) if os.environ.get("CONFORM_SKIP") else set()
tested_before = sum(w in skip for w in seen)
seen = {w: v for w, v in seen.items() if w not in skip}

everything = sorted(seen.items())
for start in range(0, len(everything), PART):
    tests = everything[start:start + PART]
    part_dir = os.path.join(out_dir, "part%d" % (start // PART))
    os.makedirs(part_dir, exist_ok=True)
    S = [".text"]
    for word, (mn, ops, base, lib) in tests:
        n = "t_" + word
        S += [f".globl {n}", f".type {n},%function", ".p2align 2", f"{n}:  // {lib}: {mn} {ops}",
              "  stp x29, x30, [sp, #-192]!", "  stp x19, x20, [sp, #16]", "  stp x21, x22, [sp, #32]",
              "  stp x23, x24, [sp, #48]", "  stp x25, x26, [sp, #64]", "  stp x27, x28, [sp, #80]",
              "  stp d8, d9, [sp, #96]", "  stp d10, d11, [sp, #112]", "  stp d12, d13, [sp, #128]",
              "  stp d14, d15, [sp, #144]", "  stp x0, x1, [sp, #160]", "  mov x30, x0",
              "  ldp x2, x3, [x30, #240]", "  cmp x2, x3"]  # flags from the input (remill has no msr nzcv)
        S += [f"  ldp q{i}, q{i + 1}, [x30, #{256 + 16 * i}]" for i in range(0, 32, 2)]
        S += [f"  ldp x{i}, x{i + 1}, [x30, #{8 * i}]" for i in range(0, 30, 2)]
        if base:
            S.append(f"  add {base}, x30, #0x8000")  # middle of the input buffer
            index, imm = INDEX.search(ops), re.search(r"\[x\d+,\s*#(-?(?:0x)?[0-9a-f]+)\]", ops)
            ea = f"  mov x30, {base}"
            if index:  # -1024..1023 elements; unsigned if the instruction extends with zeros
                kind, i, ext, amount = index.groups()
                S.append(f"  {'ubfx' if ext == 'uxtw' else 'sbfx'} {kind}{i}, {kind}{i}, #0, #11")
                if kind == "w":
                    S.append(f"  movk x{i}, #0xbeef, lsl #48")
                ea = f"  add x30, {base}, {kind}{i}, {ext or 'lsl'} #{int(amount or '0', 0)}"
            elif imm:
                v = int(imm[1], 0)
                ea = f"  {'sub' if v < 0 else 'add'} x30, {base}, #{abs(v) & 0xfff}"
                if abs(v) >> 12:
                    ea += f"\n  {'sub' if v < 0 else 'add'} x30, x30, #{abs(v) >> 12}, lsl #12"
            S += [ea, "  str x30, [sp, #176]"]
        S += [f"  .inst 0x{word}"]
        in_data = base and mn != "dc" and re.search(r"\b[xw]%s\b" % base[1:], ops.split("[")[0])  # loaded into, or stored
        if base and (not in_data or mn.startswith("st")):  # (a store leaves its base register unchanged)
            S += ["  ldr x30, [sp, #160]", f"  sub {base}, {base}, x30"]  # the base address differs between runs
        S += ["  ldr x30, [sp, #168]"]
        S += [f"  stp x{i}, x{i + 1}, [x30, #{8 * i}]" for i in range(0, 30, 2)]
        S += ["  cset w0, eq", "  strb w0, [x30, #240]", "  cset w0, cs", "  strb w0, [x30, #241]",
              "  cset w0, mi", "  strb w0, [x30, #242]", "  cset w0, vs", "  strb w0, [x30, #243]",
              "  str xzr, [x30, #248]"]
        if base and not in_data and not re.match(r"ld(r|p|a?p?ur|nt|[1-4]|ap?r|tr|xr)", mn):  # the 64 bytes at its address
            S += ["  ldr x0, [sp, #176]", "  mov x1, xzr"] + ["  ldr x2, [x0], #8", "  eor x1, x2, x1, ror #7"] * 8 + [
                "  str x1, [x30, #248]"]
        S += [f"  stp q{i}, q{i + 1}, [x30, #{256 + 16 * i}]" for i in range(0, 32, 2)]
        S += ["  ldp x19, x20, [sp, #16]", "  ldp x21, x22, [sp, #32]", "  ldp x23, x24, [sp, #48]",
              "  ldp x25, x26, [sp, #64]", "  ldp x27, x28, [sp, #80]", "  ldp d8, d9, [sp, #96]",
              "  ldp d10, d11, [sp, #112]", "  ldp d12, d13, [sp, #128]", "  ldp d14, d15, [sp, #144]",
              "  ldp x29, x30, [sp], #192", "  ret", f".size {n}, .-{n}"]
    open(os.path.join(part_dir, "conform.S"), "w").write("\n".join(S) + "\n")
    with open(os.path.join(part_dir, "tests.inc"), "w") as f:
        for word, (mn, ops, base, lib) in tests:
            f.write(f'T({word}, "{lib}: {mn} {ops}")\n')
with open(os.path.join(out_dir, "users.txt"), "w") as f:  # each test word, and every library that uses it
    for word in sorted(users):
        f.write("%s %s\n" % (word, " ".join(sorted(users[word]))))
print(len(seen), "tests,", tested_before, "tested before", file=sys.stderr)

"""Which functions may leave the thread on another stack.

Nothing here knows a library or a way of writing a switch. A function is cleared only if, at every way out of it,
  - SP is the SP it was entered with, or its caller's frame pointer, plus a constant: it is still on its caller's stack; or
  - it returns to its caller, whatever it made of SP: code a compiler shares between functions does that. Then nothing has
    to change on our side, and the functions that call it are examined, knowing that SP is lost after the call.
All others are reported, and the runtime (rt/fibers.inc) compares SP when they return, so one reported for nothing costs a
comparison. The proof follows SP, the return address and their copies, in registers and in the function's own frame, along
every path.

A value is (base, offset), base "sp", "fp" (x29) or "ra" (x30) as of the function's entry; JUMP, an address computed for a
jump table; or None: anything.
"""

JUMP = "jump"
SP = 31
LEAVES, MOVES = "leaves", "moves"


def sext(v, n):
    return v - (1 << n) if v >> (n - 1) & 1 else v


def moves_sp(w):
    """Sets SP otherwise than by adding a constant to it."""
    if w & 0x1F != SP:
        return False
    if w & 0x3F800000 == 0x11000000:  # add, sub (immediate)
        return w >> 5 & 31 != SP
    if w & 0x7F800000 in (0x12000000, 0x32000000, 0x52000000):  # and, orr, eor (immediate)
        return True
    return w & 0x3FE00000 == 0x0B200000  # add, sub (extended register)


def step(w, v, slots):
    """One instruction that is not a branch. v: x0-x30 and SP; slots: the function's frame, by offset from the entry's SP."""
    d, n, m = w & 31, w >> 5 & 31, w >> 16 & 31
    plus = lambda a, k: (a[0], a[1] + k) if isinstance(a, tuple) else None

    def put(r, x):  # a register where 31 is the zero register
        if r != 31:
            v[r] = x

    op = w >> 25 & 15
    if op in (8, 9):  # data processing, immediate
        if w & 0x1F800000 == 0x11000000:  # add, sub
            k = (w >> 10 & 0xFFF) << (12 if w >> 22 & 1 else 0)
            x = plus(v[n], -k if w >> 30 & 1 else k) if w >> 31 else None
            if w >> 29 & 1:
                put(d, x)
            else:
                v[d] = x
        elif w & 0x1F800000 == 0x12000000 and w >> 29 & 3 != 3:  # and, orr, eor: 31 is SP
            v[d] = None
        else:
            put(d, None)
    elif op & 7 == 5:  # data processing, register
        if w & 0xFFE0FFE0 == 0xAA0003E0:  # mov
            put(d, v[m] if m != 31 else None)
        elif w & 0x1FE00000 == 0x0B200000:  # add, sub (extended register): 31 is SP, unless flags are set
            x = JUMP if w & 0xFFE00000 == 0x8B200000 and d != SP else None
            if w >> 29 & 1:
                put(d, None)
            else:
                v[d] = x
        else:
            put(d, JUMP if w & 0xFF200000 == 0x8B000000 else None)
    elif op & 5 == 4:  # loads and stores
        kind, vec = w >> 27 & 7, w >> 26 & 1

        def transfer(regs, size, at, load):
            for i, r in enumerate(regs):
                a = plus(at, i * size)
                key = a[1] if a and a[0] == "sp" else None
                if load:
                    if not vec:
                        put(r, slots.get(key) if size == 8 else None)
                elif key is not None:
                    for k in range(key - 15, key + size):
                        slots.pop(k, None)
                    if not vec and size == 8 and r != 31 and isinstance(v[r], tuple):
                        slots[key] = v[r]

        if kind == 5:  # pairs
            size = (4 << (w >> 30)) if vec else (8 if w >> 31 else 4)
            k, mode = sext(w >> 15 & 0x7F, 7) * size, w >> 23 & 3
            base = v[n]
            transfer((d, w >> 10 & 31), size, base if mode == 1 else plus(base, k), w >> 22 & 1)
            if mode & 1:
                v[n] = plus(base, k)
        elif kind == 7:  # one register
            size = 16 if vec and w >> 23 & 1 else 1 << (w >> 30)
            load = w >> 22 & 1 if vec else w >> 22 & 3
            base = v[n]
            if w >> 24 & 1:
                transfer((d,), size, plus(base, (w >> 10 & 0xFFF) * size), load)
            elif w >> 21 & 1:  # register offset; atomics, which load
                transfer((d,), size, None, load or w >> 10 & 3 != 2)
            else:
                k, mode = sext(w >> 12 & 0x1FF, 9), w >> 10 & 3
                transfer((d,), size, base if mode == 1 else plus(base, k), load)
                if mode & 1:
                    v[n] = plus(base, k)
        elif vec:
            if kind == 1 and w >> 23 & 1:  # structures, with write-back
                v[n] = None
        elif kind == 3:  # literal
            put(d, None)
        else:  # exclusive, ordered, compare and swap
            for r in (d, w >> 10 & 31, m):
                put(r, None)
    elif op & 7 == 7:  # floating point and vectors: the few with a general register for result
        if w & 0x5F200000 == 0x1E000000 or w & 0x5F20FC00 == 0x1E200000 or w & 0xBFE0D400 == 0x0E000400 or (
                w & 0xBFE08400 == 0x0E000400):
            put(d, None)
    elif w & 0xFFF00000 == 0xD5300000:  # mrs
        put(d, None)


def leaves_stack(words, labels, movers=()):
    """Whether the function may return on another stack (LEAVES), or to its caller with SP moved (MOVES), or neither (None).

    words: its instructions. labels: addresses inside it are in data, so it jumps to loaded ones. movers: the functions
    that move SP, by their distance from this one in instructions.
    """
    count = len(words)
    states, work, met = {}, [], [None]

    def meet(a, b):
        return [x if x == y else None for x, y in zip(a[0], b[0])], {k: x for k, x in a[1].items() if b[1].get(k) == x}

    def reach(i, s):
        """True if i is outside: a way out, taken in state s."""
        if not 0 <= i < count:
            return True
        new = meet(states[i], s) if i in states else (list(s[0]), dict(s[1]))
        if states.get(i) != new:
            states[i] = new
            work.append(i)
        return False

    def note(s):  # what holds at every call and table jump: the state in blocks only those lead to
        met[0] = meet(met[0], s) if met[0] else (list(s[0]), dict(s[1]))

    out, seeds, i0 = {}, [], 0

    def leave(i, s, back=30, lost=False):  # at i, by a return through register back, or a jump that leaves x30 for it
        if lost or not isinstance(s[0][SP], tuple) or s[0][SP][0] == "ra":
            out[i] = MOVES if s[0][back] == ("ra", 0) else LEAVES

    result = lambda o: LEAVES if LEAVES in o.values() else MOVES if o else None
    entry = [None] * 32
    entry[29], entry[30], entry[SP] = ("fp", 0), ("ra", 0), ("sp", 0)
    reach(0, (entry, {}))
    while True:
        while work:
            i = work.pop()
            w = words[i]
            s = list(states[i][0]), dict(states[i][1])
            out.pop(i, None)
            if w >> 26 == 0b000101:  # b
                t = i + sext(w & 0x3FFFFFF, 26)
                # (After a call that does not return, unoptimized code jumps to the function's end.)
                if reach(t, s) and not (t == count and i and words[i - 1] >> 26 == 0b100101):
                    leave(i, s, lost=t in movers)
                continue
            if w & 0xFE000000 == 0xD6000000 and w >> 21 & 3 != 1:  # br, ret and their authenticated forms
                n = w >> 5 & 31
                if w >> 21 & 3 == 2:
                    leave(i, s, n if n != 31 else 30)
                    continue
                note(s)
                if not (w >> 24 & 1 == 0 and (labels or s[0][n] == JUMP)):
                    leave(i, s)
                continue
            if w >> 26 == 0b100101 or w & 0xFE000000 == 0xD6000000:  # bl, blr
                if w >> 26 == 0b100101 and i + sext(w & 0x3FFFFFF, 26) in movers:  # (which may not keep x19-x28 either)
                    s = [x if r == 29 else None for r, x in enumerate(s[0])], s[1]
                note(s)
                for r in range(19):
                    s[0][r] = None
                s[0][30] = None
            elif w & 0xFE000000 == 0x54000000 or w & 0x7E000000 == 0x34000000:  # b.cond, cbz
                t = i + sext(w >> 5 & 0x7FFFF, 19)
                if reach(t, s):
                    leave(i, s, lost=t in movers)
            elif w & 0x7E000000 == 0x36000000:  # tbz
                t = i + sext(w >> 5 & 0x3FFF, 14)
                if reach(t, s):
                    leave(i, s, lost=t in movers)
            elif w >> 16 == 0 or w & 0xFFE0001F == 0xD4200000:  # udf, brk
                continue
            else:
                step(w, *s)
            reach(i + 1, s)
        # Table targets and landing pads: what no branch leads to. Data after the last instruction reads as such a block too.
        if not met[0]:
            return result(out)
        while i0 < count and i0 in states:
            i0 += 1
        if not work and i0 < count:
            seeds.append(i0)
        for i in seeds:
            reach(i, met[0])
        if not work:
            return result(out)


def switches(functions, stubs):
    """The addresses of those that may leave the stack.

    functions: address -> (instructions, labels). stubs: what jumps to one of them (the PLT), address -> function.
    """
    todo = {f for f, (w, _) in functions.items() if any(map(moves_sp, w))}
    movers, leaves = set(), set()
    while todo:
        more = set()
        for f in todo:
            w, labels = functions[f]
            r = leaves_stack(w, labels, {(m - f) // 4 for m in movers})
            if r == LEAVES:
                leaves.add(f)
            elif r == MOVES and f not in movers:
                more.add(f)
        movers |= more
        if not more:
            return leaves - movers
        movers |= {p for p, f in stubs.items() if f in movers}
        todo = set()
        for f, (w, _) in functions.items():
            for i, x in enumerate(w):
                if x >> 26 & 31 == 0b00101 and f + 4 * (i + sext(x & 0x3FFFFFF, 26)) in movers:
                    todo.add(f)
                    break
    return leaves

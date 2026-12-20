// Option 3, a spike: arm64 translated to wasm while the program runs, a function at its first call, without LLVM.
// Built with -DECV_JIT (and ECV_MODULES): dispatch() calls jit_function() for an address no module has, in a library loaded
// without one (ecv_desc's function table empty). The function is found from its entry by following its branches, and
// becomes a WebAssembly module of its own with one function of the lifted functions' type, (arena, State *, pc, lib), put in
// the program through the module loader (modules.inc): its own slot of the function table, on every thread, kept in snapshots.
//
// - The guest's registers stay in State, as for the lifted code, the interpreter and the runtime's thunks: any of them can
//   call any other, and each instruction is translated on its own.
// - Blocks are the cases of a loop around a br_table; a block that follows its predecessor is entered by falling through.
// - BL and BLR go through __remill_function_call (dispatch); B to another function, BR, and the end of what was found go
//   through it and return (a tail call). RET returns.
// - An instruction it has no translation for calls ecv_jit_slow, which runs it with the interpreter (ecv_interp.inc), or
//   stops the program if that cannot either; only if it is ever reached.
// - Function starts: the library's symbols and .eh_frame's FDEs; code that runs into another start ends there. An address
//   inside an FDE (a case of a jump table) makes that function again, with one more entry; the address gets the function's
//   body, without the wrapper below.
// - C++ exceptions and longjmp as for the lifted code (eh.py, rebias.cpp), found when a library is first met: a function with
//   landing pads or calls to setjmp runs under ecv_guard, which enters it again at those places; libunwind's jumpto ends in
//   ecv_resume.
// - A function that sets SP otherwise than by a constant and may return elsewhere than to its caller runs under
//   ecv_same_stack (fibers.inc): coroutines and fibers, with JSPI in the browser.
// Not in the spike: floating point and SIMD arithmetic in wasm (each instruction goes to the interpreter), an exclusive
// reservation across a call, registers kept in locals.
#ifdef ECV_JIT
#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#else
#define EMSCRIPTEN_KEEPALIVE __attribute__((used))
#endif
namespace jit {

struct Out {
  std::vector<uint8_t> b;
  void op(uint8_t o) { b.push_back(o); }
  void u(uint64_t v) {
    do {
      uint8_t c = v & 0x7f;
      v >>= 7;
      b.push_back(c | (v ? 0x80 : 0));
    } while (v);
  }
  void s(int64_t v) {
    for (;;) {
      uint8_t c = v & 0x7f;
      v >>= 7;
      const bool done = (v == 0 && !(c & 0x40)) || (v == -1 && (c & 0x40));
      b.push_back(c | (done ? 0 : 0x80));
      if (done) return;
    }
  }
  void str(const char *t) {
    u(strlen(t));
    b.insert(b.end(), t, t + strlen(t));
  }
  void bytes(const Out &o) {
    u(o.b.size());
    b.insert(b.end(), o.b.begin(), o.b.end());
  }
};

// The function's parameters and locals.
enum { ARENA = 0, ST = 1, PCARG = 2, LIB = 3, BB = 4, T0 = 5, T1, T2, T3, T4, MA, MV, NLOCALS };
// Imports (function indices).
enum { F_CALL = 0, F_JUMP = 1, F_SLOW = 2, F_MULH = 3, F_OP1 = 4, F_GUARD = 5, F_RESUME = 6, F_SAME_STACK = 7, NIMPORTS = 8 };
// ecv_jit_op1's kinds.
enum { RBIT32, RBIT64, REV16, REV32_IN64, REV64, REV_W };

static const uint32_t XOFF = offsetof(State, gpr.x0.qword), SPOFF = offsetof(State, gpr.sp.qword),
                      PCOFF = offsetof(State, gpr.pc.qword), VOFF = offsetof(State, simd.v),
                      NOFF = offsetof(State, sr.n), ZOFF = offsetof(State, sr.z), COFF = offsetof(State, sr.c),
                      VFOFF = offsetof(State, sr.v), TPOFF = offsetof(State, sr.tpidr_el0.qword);

struct Gen {
  Out c;
  int depth = 0;  // labels between here and the loop of blocks
  uint64_t pc = 0;
  // wasm
  void lget(int i) { c.op(0x20), c.u(i); }
  void lset(int i) { c.op(0x21), c.u(i); }
  void ltee(int i) { c.op(0x22), c.u(i); }
  void k64(int64_t v) { c.op(0x42), c.s(v); }
  void k32(int32_t v) { c.op(0x41), c.s(v); }
  void mem(uint8_t o, uint32_t off, int align = 0) { c.op(o), c.u(align), c.u(off); }
  void atom(uint8_t o, int align) { c.op(0xfe), c.op(o), c.u(align), c.u(0); }
  void call(int f) { c.op(0x10), c.u(f); }
  // Registers: r 31 is XZR, or SP where the instruction says so.
  void x(int r, bool sp = false) {
    if (r == 31 && !sp) return k64(0);
    lget(ST), mem(0x29, r == 31 ? SPOFF : XOFF + 16 * r, 3);
  }
  void xw(int r, bool sf, bool sp = false) {  // as the operation's width: W zero-extended
    x(r, sp);
    if (!sf) k64(0xffffffff), c.op(0x83);
  }
  void set_x(int r, int from, bool sp = false, bool sf = true) {  // from: a local
    if (r == 31 && !sp) return;
    lget(ST), lget(from);
    if (!sf) k64(0xffffffff), c.op(0x83);
    mem(0x37, r == 31 ? SPOFF : XOFF + 16 * r, 3);
  }
  void flag(uint32_t off) { lget(ST), c.op(0x2d), c.u(0), c.u(off); }  // i32
  void set_flag(uint32_t off) { mem(0x3c, off); }                       // after ST and the i64 value
  // NZCV from a result (masked to the width) and the operands of an addition (b already inverted for a subtraction).
  void nz(int r, bool sf) {
    lget(ST), lget(r), k64(sf ? 63 : 31), c.op(0x88), k64(1), c.op(0x83), set_flag(NOFF);
    lget(ST), lget(r), c.op(0x50), c.op(0xad), set_flag(ZOFF);
  }
  void logic_flags(int r, bool sf) {
    nz(r, sf);
    lget(ST), k64(0), set_flag(COFF);
    lget(ST), k64(0), set_flag(VFOFF);
  }
  // r = a + b + carry (carry: 0, 1, or -1 for State's C), and the flags if S; the width's result in r.
  void add(int a, int b, int carry, int r, bool sf, bool S) {
    lget(a), lget(b), c.op(0x7c);
    if (carry == 1) k64(1), c.op(0x7c);
    if (carry == -1) flag(COFF), c.op(0xad), c.op(0x7c);
    lset(r);
    if (!S) {
      if (!sf) lget(r), k64(0xffffffff), c.op(0x83), lset(r);
      return;
    }
    if (sf) {  // C: the sum wrapped
      lget(ST);
      if (carry == 0) lget(r), lget(a), c.op(0x54);
      else if (carry == 1) lget(r), lget(a), c.op(0x58);
      else {
        lget(r), lget(a), c.op(0x54);
        flag(COFF), lget(r), lget(a), c.op(0x51), c.op(0x71), c.op(0x72);
      }
      c.op(0xad), set_flag(COFF);
    } else {
      lget(ST), lget(r), k64(32), c.op(0x88), k64(1), c.op(0x83), set_flag(COFF);
      lget(r), k64(0xffffffff), c.op(0x83), lset(r);
    }
    lget(ST), lget(a), lget(r), c.op(0x85), lget(b), lget(r), c.op(0x85), c.op(0x83), k64(sf ? 63 : 31), c.op(0x88), k64(1),
        c.op(0x83), set_flag(VFOFF);
    nz(r, sf);
  }
  // A condition (i32 on the stack).
  void cond(int cc) {
    switch (cc >> 1) {
      case 0: flag(ZOFF); break;
      case 1: flag(COFF); break;
      case 2: flag(NOFF); break;
      case 3: flag(VFOFF); break;
      case 4: flag(COFF), flag(ZOFF), c.op(0x45), c.op(0x71); break;
      case 5: flag(NOFF), flag(VFOFF), c.op(0x46); break;
      case 6: flag(ZOFF), c.op(0x45), flag(NOFF), flag(VFOFF), c.op(0x46), c.op(0x71); break;
      case 7: k32(1); return;  // AL (and NV)
    }
    if (cc & 1) c.op(0x45);
  }
  // The value of shift kind (LSL LSR ASR ROR) by n of the i64 on the stack, at the width.
  void shift(int kind, int n, bool sf) {
    if (!n) return;
    if (!sf) {
      if (kind == 2) k64(32), c.op(0x86), k64(32), c.op(0x87);  // sign-extend W first
      if (kind == 3) {  // a 32-bit rotation
        c.op(0xa7), k32(n), c.op(0x78), c.op(0xad);
        return;
      }
    }
    k64(n), c.op(kind == 0 ? 0x86 : kind == 1 ? 0x88 : kind == 2 ? 0x87 : 0x8a);
    if (!sf) k64(0xffffffff), c.op(0x83);
  }
  // The address of a load or store: base Rn (SP for 31) plus imm, in T0; writeback after, by the caller.
  void addr_imm(int rn, int64_t imm) {
    x(rn, true);
    if (imm) k64(imm), c.op(0x7c);
    lset(T0);
  }
};

static uint32_t bits(uint32_t w, int hi, int lo) { return w >> lo & ((1u << (hi - lo + 1)) - 1); }
static int64_t sx(uint64_t v, int n) { return (int64_t) (v << (64 - n)) >> (64 - n); }

// The Arm manual's DecodeBitMasks, for a logical immediate. false: not a valid one.
static bool bitmask(int N, int imms, int immr, bool sf, uint64_t &out) {
  int len = 31 - __builtin_clz((N << 6) | (~imms & 0x3f));
  if (len < 1 || (!sf && N)) return false;
  const int size = 1 << len, levels = size - 1, S = imms & levels, R = immr & levels;
  if (S == levels) return false;
  uint64_t welem = (S + 1 == 64) ? ~0ULL : ((1ULL << (S + 1)) - 1);
  if (R) welem = ((welem >> R) | (welem << (size - R))) & (size == 64 ? ~0ULL : ((1ULL << size) - 1));
  uint64_t v = 0;
  for (int i = 0; i < (sf ? 64 : 32); i += size) v |= welem << i;
  out = sf ? v : v & 0xffffffff;
  return true;
}

// Loads (sign: 0 zero-extend, 1 to 64, 2 to 32) and stores of 1 << size bytes, at T0, for Rt; V: a SIMD register.
static void load(Gen &g, int size, int sign, bool V, int rt) {
  static const uint8_t zx[] = {0x31, 0x33, 0x35, 0x29}, sx_[] = {0x30, 0x32, 0x34, 0x29};
  if (V) {
    const uint32_t off = VOFF + 16 * rt;
    g.lget(ST), g.lget(T0), g.c.op(0xa7);
    if (size == 4) {
      g.mem(0x29, 0), g.mem(0x37, off);
      g.lget(ST), g.lget(T0), g.c.op(0xa7), g.mem(0x29, 8), g.mem(0x37, off + 8);
    } else {
      g.mem(zx[size], 0), g.mem(0x37, off);
      g.lget(ST), g.k64(0), g.mem(0x37, off + 8);
    }
    return;
  }
  if (rt == 31) return;
  g.lget(ST), g.lget(T0), g.c.op(0xa7), g.mem(sign ? sx_[size] : zx[size], 0);
  if (sign == 2) g.k64(0xffffffff), g.c.op(0x83);
  g.mem(0x37, XOFF + 16 * rt);
}
static void store(Gen &g, int size, bool V, int rt) {
  static const uint8_t st[] = {0x3c, 0x3d, 0x3e, 0x37};
  g.lget(T0), g.c.op(0xa7);
  if (V) {
    const uint32_t off = VOFF + 16 * rt;
    g.lget(ST), g.mem(0x29, off);
    g.mem(st[size == 4 ? 3 : size], 0);
    if (size == 4) g.lget(T0), g.c.op(0xa7), g.lget(ST), g.mem(0x29, off + 8), g.mem(0x37, 8);
    return;
  }
  g.x(rt);
  g.mem(st[size], 0);
}

// One instruction that is not a branch. false: no translation (the caller calls ecv_jit_slow).
static bool insn(Gen &g, uint32_t w) {
  const int rd = bits(w, 4, 0), rn = bits(w, 9, 5), rm = bits(w, 20, 16);
  const bool sf = w >> 31;
  const uint64_t pc = g.pc;
  // System: hints, barriers, the thread pointer, NZCV.
  if ((w & 0xfffff01f) == 0xd503201f) return true;                        // NOP and the other hints
  if ((w & 0xfffff0ff) == 0xd503305f) return g.k64(-1), g.lset(MA), true;       // CLREX: no reservation
  if ((w & 0xfffff01f) == 0xd503301f) return g.c.op(0xfe), g.c.op(3), g.c.op(0), true;  // DMB DSB ISB
  if ((w & 0xffffffe0) == 0xd53bd040) return g.lget(ST), g.mem(0x29, TPOFF, 3), g.lset(T0), g.set_x(rd, T0), true;
  if ((w & 0xffffffe0) == 0xd51bd040) return g.lget(ST), g.x(rd), g.mem(0x37, TPOFF, 3), true;
  if ((w & 0xffffffe0) == 0xd53b4200) {  // MRS NZCV
    g.flag(NOFF), g.c.op(0xad), g.k64(31), g.c.op(0x86), g.flag(ZOFF), g.c.op(0xad), g.k64(30), g.c.op(0x86), g.c.op(0x84);
    g.flag(COFF), g.c.op(0xad), g.k64(29), g.c.op(0x86), g.c.op(0x84), g.flag(VFOFF), g.c.op(0xad), g.k64(28), g.c.op(0x86),
        g.c.op(0x84), g.lset(T0), g.set_x(rd, T0);
    return true;
  }
  if ((w & 0xffffffe0) == 0xd51b4200) {  // MSR NZCV
    const uint32_t offs[] = {NOFF, ZOFF, COFF, VFOFF};
    for (int i = 0; i < 4; i++) g.lget(ST), g.x(rd), g.k64(31 - i), g.c.op(0x88), g.k64(1), g.c.op(0x83), g.set_flag(offs[i]);
    return true;
  }
  if ((w & 0xffffffc0) == 0xd53b4400) return g.k64(0), g.lset(T0), g.set_x(rd, T0), true;  // MRS FPCR, FPSR: 0
  if ((w & 0xffffffc0) == 0xd51b4400) return true;                                          // MSR FPCR, FPSR: ignored

  // ADR, ADRP
  if ((w & 0x1f000000) == 0x10000000) {
    const int64_t imm = sx((bits(w, 23, 5) << 2) | bits(w, 30, 29), 21);
    g.k64(sf ? (int64_t) ((pc & ~0xfffULL) + (imm << 12)) : (int64_t) (pc + imm)), g.lset(T0), g.set_x(rd, T0);
    return true;
  }
  // Add/subtract (immediate)
  if ((w & 0x1f800000) == 0x11000000) {
    const bool sub = w >> 30 & 1, S = w >> 29 & 1;
    const uint64_t imm = (uint64_t) bits(w, 21, 10) << (w >> 22 & 1 ? 12 : 0);
    g.xw(rn, sf, true), g.lset(T1);
    g.k64(sub ? (int64_t) (~imm & (sf ? ~0ULL : 0xffffffffULL)) : (int64_t) imm), g.lset(T2);
    g.add(T1, T2, sub, T0, sf, S);
    g.set_x(rd, T0, !S, sf);
    return true;
  }
  // Logical (immediate)
  if ((w & 0x1f800000) == 0x12000000) {
    uint64_t imm;
    if (!bitmask(w >> 22 & 1, bits(w, 15, 10), bits(w, 21, 16), sf, imm)) return false;
    const int opc = bits(w, 30, 29);
    g.xw(rn, sf), g.k64((int64_t) imm), g.c.op(opc == 1 ? 0x84 : opc == 2 ? 0x85 : 0x83), g.lset(T0);
    if (opc == 3) g.logic_flags(T0, sf);
    g.set_x(rd, T0, opc != 3, sf);
    return true;
  }
  // Move wide
  if ((w & 0x1f800000) == 0x12800000) {
    const int opc = bits(w, 30, 29), hw = bits(w, 22, 21);
    if (opc == 1 || (!sf && hw > 1)) return false;
    const uint64_t imm = (uint64_t) bits(w, 20, 5) << (16 * hw);
    if (opc == 3) g.xw(rd, sf), g.k64((int64_t) ~(0xffffULL << (16 * hw))), g.c.op(0x83), g.k64((int64_t) imm), g.c.op(0x84);
    else g.k64(opc == 0 ? (int64_t) ~imm : (int64_t) imm);
    g.lset(T0), g.set_x(rd, T0, false, sf);
    return true;
  }
  // Bitfield: SBFM BFM UBFM
  if ((w & 0x1f800000) == 0x13000000) {
    const int opc = bits(w, 30, 29), r = bits(w, 21, 16), s = bits(w, 15, 10), W = sf ? 64 : 32;
    if (opc == 3 || (w >> 22 & 1) != sf || r >= W || s >= W) return false;
    int len, pos, from;  // the field: len bits of the source from bit `from`, put at bit `pos`
    if (s >= r) len = s - r + 1, from = r, pos = 0;
    else len = s + 1, from = 0, pos = W - r;
    g.xw(rn, sf);
    if (opc == 0) {  // signed: the field's top bit extended above it, the result at the width
      g.k64(64 - from - len), g.c.op(0x86), g.k64(64 - len), g.c.op(0x87);
      if (pos) g.k64(pos), g.c.op(0x86);
    } else {
      g.k64(from), g.c.op(0x88), g.k64(len == 64 ? -1 : (int64_t) ((1ULL << len) - 1)), g.c.op(0x83);
      if (pos) g.k64(pos), g.c.op(0x86);
    }
    if (opc == 1) {  // BFM: into Rd
      const uint64_t m = (len == 64 ? ~0ULL : ((1ULL << len) - 1)) << pos;
      g.xw(rd, sf), g.k64((int64_t) ~m), g.c.op(0x83), g.c.op(0x84);
    }
    g.lset(T0), g.set_x(rd, T0, false, sf);
    return true;
  }
  // EXTR
  if ((w & 0x1fa00000) == 0x13800000) {
    const int lsb = bits(w, 15, 10), W = sf ? 64 : 32;
    if ((w >> 22 & 1) != sf || lsb >= W) return false;
    g.xw(rm, sf);
    if (lsb) g.k64(lsb), g.c.op(0x88), g.xw(rn, sf), g.k64(W - lsb), g.c.op(0x86), g.c.op(0x84);
    g.lset(T0), g.set_x(rd, T0, false, sf);
    return true;
  }
  // Logical (shifted register)
  if ((w & 0x1f000000) == 0x0a000000) {
    const int opc = bits(w, 30, 29), n = bits(w, 15, 10);
    if (!sf && n >= 32) return false;
    g.xw(rm, sf), g.shift(bits(w, 23, 22), n, sf);
    if (w >> 21 & 1) g.k64(sf ? -1LL : 0xffffffffLL), g.c.op(0x85);  // BIC ORN EON BICS
    g.lset(T1), g.xw(rn, sf), g.lget(T1), g.c.op(opc == 1 ? 0x84 : opc == 2 ? 0x85 : 0x83), g.lset(T0);
    if (opc == 3) g.logic_flags(T0, sf);
    g.set_x(rd, T0, false, sf);
    return true;
  }
  // Add/subtract (shifted register; extended register)
  if ((w & 0x1f000000) == 0x0b000000) {
    const bool sub = w >> 30 & 1, S = w >> 29 & 1, ext = w >> 21 & 1;
    if (ext) {
      const int option = bits(w, 15, 13), amount = bits(w, 12, 10);
      if (amount > 4) return false;
      g.x(rm);
      const int size = option & 3;
      if (size < 3) {
        const int b = 8 << size;
        if (option & 4) g.k64(64 - b), g.c.op(0x86), g.k64(64 - b), g.c.op(0x87);
        else g.k64((int64_t) ((1ULL << b) - 1)), g.c.op(0x83);
      }
      if (amount) g.k64(amount), g.c.op(0x86);
      if (!sf) g.k64(0xffffffff), g.c.op(0x83);
      g.xw(rn, sf, true), g.lset(T1);
    } else {
      const int kind = bits(w, 23, 22), n = bits(w, 15, 10);
      if (kind == 3 || (!sf && n >= 32)) return false;
      g.xw(rm, sf), g.shift(kind, n, sf);
      g.xw(rn, sf), g.lset(T1);
    }
    if (sub) g.k64(sf ? -1LL : 0xffffffffLL), g.c.op(0x85);
    g.lset(T2), g.add(T1, T2, sub, T0, sf, S);
    g.set_x(rd, T0, ext && !S, sf);
    return true;
  }
  // ADC SBC (and S)
  if ((w & 0x1fe0fc00) == 0x1a000000) {
    const bool sub = w >> 30 & 1, S = w >> 29 & 1;
    g.xw(rn, sf), g.lset(T1), g.xw(rm, sf);
    if (sub) g.k64(sf ? -1LL : 0xffffffffLL), g.c.op(0x85);
    g.lset(T2), g.add(T1, T2, -1, T0, sf, S), g.set_x(rd, T0, false, sf);
    return true;
  }
  // CCMP CCMN (register, immediate)
  if ((w & 0x1fe00410) == 0x1a400000) {
    const bool sub = w >> 30 & 1;
    if (!(w >> 29 & 1)) return false;
    g.cond(bits(w, 15, 12));
    g.c.op(0x04), g.c.op(0x40);
    g.xw(rn, sf), g.lset(T1);
    if (w >> 11 & 1) g.k64(rm);
    else g.xw(rm, sf);
    if (sub) g.k64(sf ? -1LL : 0xffffffffLL), g.c.op(0x85);
    g.lset(T2), g.add(T1, T2, sub, T0, sf, true);
    g.c.op(0x05);
    const uint32_t offs[] = {NOFF, ZOFF, COFF, VFOFF};
    for (int i = 0; i < 4; i++) g.lget(ST), g.k64(w >> (3 - i) & 1), g.set_flag(offs[i]);
    g.c.op(0x0b);
    return true;
  }
  // CSEL CSINC CSINV CSNEG
  if ((w & 0x1fe00800) == 0x1a800000) {
    if (w >> 29 & 1) return false;
    const int op = w >> 30 & 1, o2 = w >> 10 & 1;
    g.xw(rn, sf);
    g.xw(rm, sf);
    if (op) g.k64(sf ? -1LL : 0xffffffffLL), g.c.op(0x85);
    if (o2) g.k64(op ? 1 : 1), g.c.op(0x7c);
    if (!sf) g.k64(0xffffffff), g.c.op(0x83);
    g.cond(bits(w, 15, 12)), g.c.op(0x1b), g.lset(T0), g.set_x(rd, T0, false, sf);
    return true;
  }
  // Data processing, 2 sources: UDIV SDIV LSLV LSRV ASRV RORV
  if ((w & 0x5fe00000) == 0x1ac00000) {
    const int opcode = bits(w, 15, 10);
    if (w >> 29 & 1) return false;
    if (opcode == 2 || opcode == 3) {
      const bool sgn = opcode == 3;
      g.x(rn), g.lset(T1), g.x(rm), g.lset(T2);
      if (!sf) {
        for (int t : {T1, T2}) {
          g.lget(t), g.k64(32), g.c.op(0x86), g.k64(32), g.c.op(sgn ? 0x87 : 0x88), g.lset(t);
        }
      }
      // b == 0: 0; signed, b == -1: -a (wraps as arm64's does); else a / b.
      g.lget(T2), g.c.op(0x50), g.c.op(0x04), g.c.op(0x7e), g.k64(0), g.c.op(0x05);
      if (sgn) {
        g.lget(T2), g.k64(-1), g.c.op(0x51), g.c.op(0x04), g.c.op(0x7e), g.k64(0), g.lget(T1), g.c.op(0x7d), g.c.op(0x05);
        g.lget(T1), g.lget(T2), g.c.op(0x7f), g.c.op(0x0b);
      } else {
        g.lget(T1), g.lget(T2), g.c.op(0x80);
      }
      g.c.op(0x0b), g.lset(T0), g.set_x(rd, T0, false, sf);
      return true;
    }
    if (opcode >= 8 && opcode <= 11) {
      g.xw(rn, sf);
      if (!sf && opcode == 10) g.k64(32), g.c.op(0x86), g.k64(32), g.c.op(0x87);
      g.x(rm), g.k64(sf ? 63 : 31), g.c.op(0x83);
      if (!sf && opcode == 11) {  // 32-bit rotation
        g.lset(T1), g.c.op(0xa7), g.lget(T1), g.c.op(0xa7), g.c.op(0x78), g.c.op(0xad);
      } else {
        g.c.op(opcode == 8 ? 0x86 : opcode == 9 ? 0x88 : opcode == 10 ? 0x87 : 0x8a);
      }
      g.lset(T0), g.set_x(rd, T0, false, sf);
      return true;
    }
    return false;
  }
  // Data processing, 1 source: RBIT REV16 REV REV32 CLZ CLS
  if ((w & 0x5fff0000) == 0x5ac00000) {
    const int opcode = bits(w, 15, 10);
    if (opcode == 4) {
      if (sf) g.x(rn), g.c.op(0x79);
      else g.x(rn), g.c.op(0xa7), g.c.op(0x67), g.c.op(0xad);
    } else if (opcode == 5) {  // CLS: clz(x ^ (x >> 1)) - 1, at the width
      g.xw(rn, sf);
      if (!sf) g.k64(32), g.c.op(0x86);
      g.lset(T1), g.lget(T1), g.lget(T1), g.k64(1), g.c.op(0x87), g.c.op(0x85);
      if (!sf) g.k64(0xffffffff00000000LL), g.c.op(0x83), g.k64(0xffffffff), g.c.op(0x84);
      g.c.op(0x79), g.k64(1), g.c.op(0x7d);
    } else if (opcode <= 3) {
      int kind;
      if (opcode == 0) kind = sf ? RBIT64 : RBIT32;
      else if (opcode == 1) kind = REV16;
      else if (opcode == 2) kind = sf ? REV32_IN64 : REV_W;
      else if (sf) kind = REV64;
      else return false;
      g.k32(kind), g.xw(rn, sf), g.call(F_OP1);
      if (!sf) g.k64(0xffffffff), g.c.op(0x83);
    } else {
      return false;
    }
    g.lset(T0), g.set_x(rd, T0, false, sf);
    return true;
  }
  // Data processing, 3 sources: MADD MSUB SMADDL SMSUBL SMULH UMADDL UMSUBL UMULH
  if ((w & 0x1f000000) == 0x1b000000) {
    const int op31 = bits(w, 23, 21), o0 = w >> 15 & 1, ra = bits(w, 14, 10);
    if (bits(w, 30, 29)) return false;
    if (op31 == 2 || op31 == 6) {
      if (!sf || o0) return false;
      g.x(rn), g.x(rm), g.k32(op31 == 2), g.call(F_MULH), g.lset(T0), g.set_x(rd, T0);
      return true;
    }
    if (op31 == 0) {
      g.xw(ra, sf), g.xw(rn, sf), g.xw(rm, sf), g.c.op(0x7e), g.c.op(o0 ? 0x7d : 0x7c);
    } else if ((op31 == 1 || op31 == 5) && sf) {
      const uint8_t e = op31 == 1 ? 0xac : 0xad;
      g.x(ra), g.x(rn), g.c.op(0xa7), g.c.op(e), g.x(rm), g.c.op(0xa7), g.c.op(e), g.c.op(0x7e), g.c.op(o0 ? 0x7d : 0x7c);
    } else {
      return false;
    }
    g.lset(T0), g.set_x(rd, T0, false, sf);
    return true;
  }

  // Loads and stores. size: log2 of the bytes.
  const int size = bits(w, 31, 30);
  const bool V = w >> 26 & 1;
  auto ldst = [&](int opc, int bytes_log2, bool vec) {  // after the address is in T0
    if (vec) {
      (opc & 1) ? load(g, bytes_log2, 0, true, rd) : store(g, bytes_log2, true, rd);
    } else if (opc == 0) {
      store(g, bytes_log2, false, rd);
    } else {
      load(g, bytes_log2, opc == 1 ? 0 : opc == 2 ? 1 : 2, false, rd);
    }
  };
  auto vsize = [&](int opc) { return (opc & 2) ? 4 : size; };  // a SIMD register's size (log2 bytes)
  auto valid = [&](int opc) {
    if (V) return !((opc & 2) && size);
    return !(size == 3 && opc >= 2) && !(size == 2 && opc == 3);  // (PRFM and unallocated: handled before)
  };
  // Unsigned immediate
  if ((w & 0x3b000000) == 0x39000000) {
    const int opc = bits(w, 23, 22);
    if (!V && size == 3 && opc == 2) return true;  // PRFM
    if (!valid(opc)) return false;
    const int sz = V ? vsize(opc) : size;
    g.addr_imm(rn, (int64_t) bits(w, 21, 10) << sz);
    ldst(opc, sz, V);
    return true;
  }
  // Unscaled, post-index, unprivileged, pre-index
  if ((w & 0x3b200000) == 0x38000000) {
    const int opc = bits(w, 23, 22), mode = bits(w, 11, 10);
    const int64_t imm = sx(bits(w, 20, 12), 9);
    if (!V && size == 3 && opc == 2) return mode == 0 || mode == 2;  // PRFUM
    if (!valid(opc)) return false;
    const int sz = V ? vsize(opc) : size;
    g.addr_imm(rn, mode == 1 ? 0 : imm);
    ldst(opc, sz, V);
    if (mode == 1 || mode == 3) {
      g.lget(T0);
      if (mode == 1) g.k64(imm), g.c.op(0x7c);
      g.lset(T0), g.set_x(rn, T0, true);
    }
    return true;
  }
  // Register offset
  if ((w & 0x3b200c00) == 0x38200800) {
    const int opc = bits(w, 23, 22), option = bits(w, 15, 13);
    if (!V && size == 3 && opc == 2) return true;  // PRFM
    if (!valid(opc) || !(option & 2)) return false;
    const int sz = V ? vsize(opc) : size;
    g.x(rm);
    if (option == 2) g.k64(0xffffffff), g.c.op(0x83);                                    // UXTW
    if (option == 6) g.k64(32), g.c.op(0x86), g.k64(32), g.c.op(0x87);                    // SXTW
    if (w >> 12 & 1 && sz) g.k64(sz), g.c.op(0x86);
    g.x(rn, true), g.c.op(0x7c), g.lset(T0);
    ldst(opc, sz, V);
    return true;
  }
  // Literal
  if ((w & 0x3b000000) == 0x18000000) {
    const int opc = bits(w, 31, 30);
    g.k64((int64_t) (pc + (sx(bits(w, 23, 5), 19) << 2))), g.lset(T0);
    if (V) {
      if (opc == 3) return false;
      load(g, opc == 0 ? 2 : opc == 1 ? 3 : 4, 0, true, rd);
    } else if (opc == 3) {
      return true;  // PRFM
    } else {
      load(g, opc == 1 ? 3 : 2, opc == 2 ? 1 : 0, false, rd);
    }
    return true;
  }
  // Pairs
  if ((w & 0x3a000000) == 0x28000000) {
    const int opc = bits(w, 31, 30), mode = bits(w, 24, 23), rt2 = bits(w, 14, 10);
    const bool L = w >> 22 & 1;
    int sz, sign = 0;
    if (V) {
      if (opc == 3) return false;
      sz = 2 + opc;
    } else if (opc == 0) {
      sz = 2;
    } else if (opc == 1 && L) {
      sz = 2, sign = 1;
    } else if (opc == 2) {
      sz = 3;
    } else {
      return false;
    }
    const int64_t imm = sx(bits(w, 21, 15), 7) << sz;
    g.addr_imm(rn, mode == 1 ? 0 : imm);
    for (int k = 0; k < 2; k++) {
      const int rt = k ? rt2 : rd;
      if (k) g.lget(T0), g.k64(1LL << sz), g.c.op(0x7c), g.lset(T1);
      // (the second at T0 + size: swap T1 in for the access)
      if (k) g.lget(T0), g.lset(T3), g.lget(T1), g.lset(T0);
      if (L) load(g, sz, sign, V, rt);
      else store(g, sz, V, rt);
      if (k) g.lget(T3), g.lset(T0);
    }
    if (mode == 1 || mode == 3) {
      g.lget(T0);
      if (mode == 1) g.k64(imm), g.c.op(0x7c);
      g.lset(T0), g.set_x(rn, T0, true);
    }
    return true;
  }
  // Exclusive and ordered: LDXR LDAXR STXR STLXR LDAR STLR (not pairs)
  if ((w & 0x3f000000) == 0x08000000) {
    const bool o2 = w >> 23 & 1, L = w >> 22 & 1, o1 = w >> 21 & 1;
    if (o1) return false;
    static const uint8_t aload[] = {0x14, 0x15, 0x16, 0x11}, astore[] = {0x1b, 0x1c, 0x1d, 0x18},
                         cmpx[] = {0x4c, 0x4d, 0x4e, 0x49};
    g.x(rn, true), g.lset(T0);
    if (L) {  // a load: the exclusive monitor is its address and value
      g.lget(T0), g.c.op(0xa7), g.atom(aload[size], size), g.lset(T1);
      if (!o2) g.lget(T0), g.lset(MA), g.lget(T1), g.lset(MV);
      g.set_x(rd, T1);
      return true;
    }
    if (o2) {  // STLR
      g.lget(T0), g.c.op(0xa7), g.x(rd), g.atom(astore[size], size);
      return true;
    }
    // STXR Ws, Xt, [Xn]: stored if the memory still holds what the load read, at the same address.
    g.lget(T0), g.lget(MA), g.c.op(0x51), g.c.op(0x04), g.c.op(0x7e);
    g.lget(T0), g.c.op(0xa7), g.lget(MV), g.x(rd), g.atom(cmpx[size], size), g.lget(MV), g.c.op(0x52), g.c.op(0xad);
    g.c.op(0x05), g.k64(1), g.c.op(0x0b);
    g.lset(T1), g.k64(-1), g.lset(MA), g.set_x(rm, T1, false, false);
    return true;
  }
  return false;
}

struct Fn {
  ecv_lib *l;
  uint64_t entry;
  std::set<uint64_t> entries;  // where it may be entered, besides its start: the targets of indirect jumps met so far
  std::set<uint64_t> seen, leaders;
  bool guarded = false;  // it has places an unwinder or longjmp resumes it at: it runs under ecv_guard
  bool restore = false;  // it loads every register and goes elsewhere (libunwind's jumpto): ecv_resume instead
  bool switches = false;  // it may return on another stack: it runs under ecv_same_stack (fibers.inc)
};

static uint32_t word_at(uint64_t a) {
  uint32_t w;
  memcpy(&w, (const void *) (uintptr_t) a, 4);
  return w;
}

// Branches: kind and target. 0 none, 1 B, 2 BL, 3 conditional (B.cond CBZ CBNZ TBZ TBNZ), 4 RET, 5 BR, 6 BLR.
static int branch(uint32_t w, uint64_t pc, uint64_t &to) {
  if ((w & 0x7c000000) == 0x14000000) return to = pc + (sx(w & 0x3ffffff, 26) << 2), w >> 31 ? 2 : 1;
  if ((w & 0xff000010) == 0x54000000) return to = pc + (sx(bits(w, 23, 5), 19) << 2), 3;
  if ((w & 0x7e000000) == 0x34000000) return to = pc + (sx(bits(w, 23, 5), 19) << 2), 3;
  if ((w & 0x7e000000) == 0x36000000) return to = pc + (sx(bits(w, 18, 5), 14) << 2), 3;
  if ((w & 0xfffffc1f) == 0xd65f0000) return 4;
  if ((w & 0xfffffc1f) == 0xd61f0000) return 5;
  if ((w & 0xfffffc1f) == 0xd63f0000) return 6;
  return 0;
}

// Where code is re-entered other than by a call, as eh.py finds it for the lifted code, here when a library is first met:
// landing pads (the call-site tables .eh_frame's FDEs point to), by the function they are in, and the PLT stubs of setjmp
// (the address after a call to one is re-entered by longjmp).
struct Eh {
  std::map<uint64_t, std::set<uint64_t>> pads;  // an FDE's start: its landing pads
  std::set<uint64_t> setjmp;                    // stubs
  std::vector<uint64_t> fdes;                   // every FDE's start
  std::map<uint64_t, uint64_t> ranges;          // every FDE: its start, its end
};
static uint64_t peek(uint64_t a, int n) {
  uint64_t v = 0;
  memcpy(&v, (const void *) (uintptr_t) a, n);
  return v;
}
struct Rd {  // DWARF, in the loaded library
  uint64_t a;
  uint8_t u8() { return (uint8_t) peek(a++, 1); }
  uint64_t uleb() {
    uint64_t r = 0;
    for (int s = 0;; s += 7) {
      const uint8_t c = u8();
      r |= (uint64_t) (c & 0x7f) << s;
      if (!(c & 0x80)) return r;
    }
  }
  int64_t sleb() {
    uint64_t r = 0;
    int s = 0;
    uint8_t c;
    do c = u8(), r |= (uint64_t) (c & 0x7f) << s, s += 7;
    while (c & 0x80);
    return s < 64 && (c & 0x40) ? (int64_t) (r | (~0ULL << s)) : (int64_t) r;
  }
  bool enc(uint8_t e, uint64_t &v) {  // a DW_EH_PE pointer; false if omitted
    if (e == 0xff) return false;
    const uint64_t at = a;
    switch (e & 15) {
      case 1: v = uleb(); break;
      case 9: v = (uint64_t) sleb(); break;
      case 0: case 4: case 12: v = peek(a, 8), a += 8; break;
      case 2: v = peek(a, 2), a += 2; break;
      case 3: v = peek(a, 4), a += 4; break;
      case 10: v = (uint64_t) (int64_t) (int16_t) peek(a, 2), a += 2; break;
      case 11: v = (uint64_t) (int64_t) (int32_t) peek(a, 4), a += 4; break;
      default: die("jit: DW_EH_PE encoding 0x%x", e);
    }
    if (v && (e & 0x70) == 0x10) v += at;
    else if (v && (e & 0x70)) die("jit: DW_EH_PE encoding 0x%x", e);
    return true;
  }
};
static const Eh &eh_of(ecv_lib *l) {
  static std::map<ecv_lib *, Eh> all;
  auto it = all.find(l);
  if (it != all.end()) return it->second;
  Eh &eh = all[l];
  const uint8_t *elf = l->d->elf;
  uint64_t shoff;
  uint16_t shentsize, shnum, shstrndx;
  memcpy(&shoff, elf + 0x28, 8), memcpy(&shentsize, elf + 0x3a, 2), memcpy(&shnum, elf + 0x3c, 2), memcpy(&shstrndx, elf + 0x3e, 2);
  struct Sh {
    uint32_t name, type;
    uint64_t flags, addr, off, size;
    uint32_t link, info;
    uint64_t align, ent;
  };
  std::vector<Sh> sh(shnum);
  for (int i = 0; i < shnum; i++) memcpy(&sh[i], elf + shoff + (size_t) i * shentsize, sizeof(Sh));
  auto name = [&](const Sh &x) { return (const char *) elf + sh[shstrndx].off + x.name; };
  for (const Sh &x : sh) {
    if (strcmp(name(x), ".eh_frame")) continue;
    std::map<uint64_t, std::tuple<bool, uint8_t, uint8_t>> cies;  // z, the FDEs' encoding, the LSDA's
    for (uint64_t a = x.addr + l->bias, end = a + x.size; a + 4 <= end;) {
      const uint32_t n = (uint32_t) peek(a, 4);
      if (!n) {
        a += 4;
        continue;
      }
      if (n == 0xffffffff) die("jit: a 64-bit .eh_frame");
      Rd r{a + 4};
      const uint64_t idp = r.a;
      const uint32_t cid = (uint32_t) peek(r.a, 4);
      r.a += 4;
      if (!cid) {
        r.u8();
        std::string aug;
        for (char c; (c = (char) r.u8());) aug += c;
        r.uleb(), r.sleb(), r.uleb();
        uint8_t fde = 0, lsda = 0xff;
        if (aug[0] == 'z') {
          r.uleb();
          for (char c : aug.substr(1)) {
            uint64_t ignored;
            if (c == 'L') lsda = r.u8();
            else if (c == 'P') r.enc(r.u8(), ignored);
            else if (c == 'R') fde = r.u8();
          }
        }
        cies[a] = {aug[0] == 'z', fde, lsda};
      } else {
        auto [z, fde, lsda] = cies.at(idp - cid);
        uint64_t lo = 0, size = 0, table = 0;
        r.enc(fde, lo), r.enc(fde & 15, size);
        if (lo) eh.fdes.push_back(lo), eh.ranges[lo] = std::max(eh.ranges[lo], lo + size);
        if (z) r.uleb();
        if (lsda != 0xff && r.enc(lsda, table) && table) {
          Rd t{table};
          uint64_t base = lo, cs_end, v;
          if (t.enc(t.u8(), v)) base = v;
          if (t.u8() != 0xff) t.uleb();
          const uint8_t cs = t.u8();
          cs_end = t.uleb();
          cs_end += t.a;
          while (t.a < cs_end) {
            uint64_t start, len, pad = 0;
            t.enc(cs, start), t.enc(cs, len), t.enc(cs, pad), t.uleb();
            if (pad) eh.pads[lo].insert(base + pad);
          }
        }
      }
      a += 4 + n;
    }
  }
  // setjmp's stubs: the slot each loads (adrp x16; ldr x17, [x16, #lo]), and the import a slot is for.
  std::map<uint64_t, std::string> slots;
  for (const Sh &x : sh) {
    if (x.type != 4) continue;
    const Sh &sym = sh[x.link], &strs = sh[sym.link];
    for (uint64_t o = x.off; o + 24 <= x.off + x.size; o += 24) {
      uint64_t off, info;
      memcpy(&off, elf + o, 8), memcpy(&info, elf + o + 8, 8);
      if ((info & 0xffffffff) != 1025 && (info & 0xffffffff) != 1026) continue;
      uint32_t st;
      memcpy(&st, elf + sym.off + 24 * (info >> 32), 4);
      std::string n = (const char *) elf + strs.off + st;
      slots[off] = n.substr(0, n.find('@'));
    }
  }
  for (const Sh &x : sh) {
    if (strcmp(name(x), ".plt")) continue;
    for (uint64_t i = 0; i + 8 <= x.size; i += 4) {
      const uint64_t pc = x.addr + i;
      const uint32_t w0 = (uint32_t) peek(pc + l->bias, 4), w1 = (uint32_t) peek(pc + l->bias + 4, 4);
      if ((w0 & 0x9f00001f) != 0x90000010 || (w1 & 0xffc003ff) != 0xf9400211) continue;
      int64_t imm = (int64_t) ((w0 >> 5 & 0x7ffff) << 2 | (w0 >> 29 & 3));
      imm -= (imm & 1 << 20) << 1;
      const uint64_t slot = (pc & ~0xfffULL) + (imm << 12) + (w1 >> 10 & 0xfff) * 8;
      auto s = slots.find(slot);
      if (s != slots.end() && (s->second == "setjmp" || s->second == "_setjmp" || s->second == "sigsetjmp"))
        eh.setjmp.insert(pc + l->bias);
    }
  }
  return eh;
}

// The library's function starts, at run-time addresses: its symbols, and the starts of .eh_frame's FDEs (a stripped
// library has them for every function). A B to one is a tail call; code that runs into one ends there.
static const std::set<uint64_t> &starts(ecv_lib *l) {
  static std::map<ecv_lib *, std::set<uint64_t>> all;
  auto it = all.find(l);
  if (it != all.end()) return it->second;
  std::set<uint64_t> &s = all[l];
  const uint8_t *elf = l->d->elf;
  uint64_t shoff;
  uint16_t shentsize, shnum;
  memcpy(&shoff, elf + 0x28, 8), memcpy(&shentsize, elf + 0x3a, 2), memcpy(&shnum, elf + 0x3c, 2);
  for (int i = 0; i < shnum; i++) {
    const uint8_t *sh = elf + shoff + (size_t) i * shentsize;
    uint32_t type, link;
    uint64_t off, size, ent;
    memcpy(&type, sh + 4, 4), memcpy(&off, sh + 0x18, 8), memcpy(&size, sh + 0x20, 8), memcpy(&link, sh + 0x28, 4),
        memcpy(&ent, sh + 0x38, 8);
    if ((type != 2 && type != 11) || !ent) continue;
    for (uint64_t k = 0; k < size / ent; k++) {
      const uint8_t *sym = elf + off + k * ent;
      uint64_t value;
      memcpy(&value, sym + 8, 8);
      if ((sym[4] & 0xf) == 2 && value) s.insert(value + l->bias);  // STT_FUNC
    }
  }
  for (auto &p : eh_of(l).pads) s.insert(p.first);
  for (uint64_t f : eh_of(l).fdes) s.insert(f);
  return s;
}

// It sets SP otherwise than by adding a constant to it (stack.py's moves_sp). Where stack.py proves most such functions
// stay on their caller's stack, the JIT runs under ecv_same_stack every one that may also return elsewhere (may_leave),
// which costs a comparison when it returns.
static bool moves_sp(uint32_t w) {
  if ((w & 31) != 31) return false;
  if ((w & 0x3F800000) == 0x11000000) return (w >> 5 & 31) != 31;                          // add, sub (immediate)
  if ((w & 0x7F800000) == 0x12000000 || (w & 0x7F800000) == 0x32000000 || (w & 0x7F800000) == 0x52000000) return true;
  if ((w & 0x7FE00000) == 0x0B200000 || (w & 0x7FE00000) == 0x4B200000) return true;      // add, sub (extended)
  return false;
}

// It may return elsewhere than to its caller: it may write X30 (a load into it, a call, anything with X30 for destination;
// a store does not), or returns through another register. A function that sets SP but returns to its caller is a helper
// a compiler shares (stack.py), not a change of stack.
static bool may_leave(uint32_t w) {
  uint64_t to;
  const int k = branch(w, 0, to);
  if (k == 4) return (w >> 5 & 31) != 30;
  if (k == 2 || k == 6) return true;
  if (k) return false;
  if ((w & 0x0a000000) == 0x08000000) {  // loads and stores
    const bool pair = (w & 0x3a000000) == 0x28000000, load = w >> 22 & 1;
    return load && ((w & 31) == 30 || (pair && (w >> 10 & 31) == 30));
  }
  return (w & 31) == 30;
}

// libunwind's jumpto, as eh.py tells it: a RET after `mov sp, xN` (N not 29) and X30 loaded through a register other than
// SP and X29, in a function that saves no X30 (a switch of stacks does).
static bool is_restore(const Fn &f) {
  for (uint64_t r : f.seen) {
    if (peek(r, 4) != 0xd65f03c0 || r < f.entry || r - f.entry > 4096) continue;
    bool mov_sp = false, loads = false, saves = false;
    for (uint64_t a = f.entry; a < r; a += 4) {
      const uint32_t y = (uint32_t) peek(a, 4);
      if (r - a <= 32 && (y & 0xfffffc1f) == 0x9100001f && (y >> 5 & 31) != 29) mov_sp = true;
      if (((y & 0xffc0001f) == 0xf940001e && (y >> 5 & 31) != 31) ||
          ((y & 0xffc00000) == 0xa9400000 && ((y & 31) == 30 || (y >> 10 & 31) == 30) && (y >> 5 & 31) != 29 && (y >> 5 & 31) != 31))
        loads = true;
      const uint32_t p = y & 0x7fc00000;
      if (((p == 0x29000000 || p == 0x29800000 || p == 0x28800000) && ((y & 31) == 30 || (y >> 10 & 31) == 30)) ||
          (y & 0xffc0001f) == 0xf900001e || (y & 0xffe0001f) == 0xf800001e)
        saves = true;
    }
    if (mov_sp && loads && !saves) return true;
  }
  return false;
}

static void find_blocks(Fn &f) {
  const std::set<uint64_t> &fs = starts(f.l);
  std::vector<uint64_t> todo{f.entry};
  f.leaders.insert(f.entry);
  for (uint64_t e : f.entries) f.leaders.insert(e), todo.push_back(e);
  const uint64_t lo = f.l->base, hi = f.l->base + f.l->span;
  while (!todo.empty()) {
    uint64_t a = todo.back();
    todo.pop_back();
    while (a >= lo && a + 4 <= hi && !f.seen.count(a) && f.seen.size() < 50000 && (a == f.entry || !fs.count(a))) {
      f.seen.insert(a);
      uint64_t to = 0;
      const int k = branch(word_at(a), a, to);
      if (k == 1) {
        if (!(fs.count(to) && to != f.entry) && to >= lo && to < hi) f.leaders.insert(to), todo.push_back(to);
        break;
      }
      if (k == 3) {
        if (to >= lo && to < hi) f.leaders.insert(to), todo.push_back(to);
        f.leaders.insert(a + 4);
      }
      if (k == 4 || k == 5) break;
      a += 4;
    }
  }
}

// A call of the runtime with (arena, state, to, lib): to (i64) is on the stack after state.
static void runtime_call(Gen &g, int f, uint64_t to) {
  g.lget(ARENA), g.lget(ST), g.k64((int64_t) to), g.lget(LIB), g.call(f);
}
static void runtime_call_reg(Gen &g, int f, int r) {
  g.lget(ARENA), g.lget(ST), g.x(r), g.lget(LIB), g.call(f);
}

static std::vector<uint8_t> compile(Fn &f, size_t &native, size_t &slow) {
  {  // its re-entry points: landing pads, and the returns from setjmp
    const Eh &eh = eh_of(f.l);
    auto p = eh.pads.find(f.entry);
    size_t before = f.entries.size();
    if (p != eh.pads.end()) f.entries.insert(p->second.begin(), p->second.end()), f.guarded = true;
    find_blocks(f);
    for (uint64_t a : f.seen) {
      uint64_t to;
      if (branch((uint32_t) peek(a, 4), a, to) == 2 && eh.setjmp.count(to)) f.entries.insert(a + 4), f.guarded = true;
    }
    if (f.entries.size() != before) f.seen.clear(), f.leaders.clear(), find_blocks(f);
    f.restore = !f.guarded && is_restore(f);
    if (!f.restore) {
      bool sets_sp = false, leaves = false;
      for (uint64_t a : f.seen) sets_sp |= moves_sp((uint32_t) peek(a, 4)), leaves |= may_leave((uint32_t) peek(a, 4));
      f.switches = sets_sp && leaves;
    }
    if (f.guarded && f.switches) die("jit: 0x%llx has landing pads and may change stack: not in the spike", (unsigned long long) f.entry);
  }
  std::vector<uint64_t> order;  // the blocks, by address
  for (uint64_t a : f.leaders)
    if (f.seen.count(a)) order.push_back(a);
  std::map<uint64_t, int> index;
  for (size_t i = 0; i < order.size(); i++) index[order[i]] = (int) i;
  const int n = (int) order.size();
  const int entry = index[f.entry];

  Gen g;
  // The block to start with: the one at pc, for an entry other than the start.
  g.k32(entry), g.lset(BB);
  for (uint64_t e : f.entries)
    if (index.count(e) && e != f.entry) {
      g.lget(PCARG), g.k64((int64_t) e), g.c.op(0x51), g.c.op(0x04), g.c.op(0x40), g.k32(index[e]), g.lset(BB), g.c.op(0x0b);
    }
  g.c.op(0x03), g.c.op(0x40);  // loop
  for (int i = 0; i < n; i++) g.c.op(0x02), g.c.op(0x40);
  g.lget(BB), g.c.op(0x0e), g.c.u(n);
  for (int i = 0; i < n; i++) g.c.u(i);
  g.c.u(0);
  g.c.op(0x0b);
  for (int k = 0; k < n; k++) {
    // Here: inside blocks k+1 .. n-1 and the loop.
    const int to_loop = n - 1 - k;
    auto go = [&](uint64_t to, int extra) {  // to a block of this function, from inside `extra` more labels
      g.k32(index.at(to)), g.lset(BB), g.c.op(0x0c), g.c.u(to_loop + extra);
    };
    uint64_t a = order[k];
    bool ended = false;
    for (;; a += 4) {
      if (a != order[k] && (f.leaders.count(a) || !f.seen.count(a))) break;
      const uint32_t w = word_at(a);
      uint64_t to = 0;
      const int kind = branch(w, a, to);
      g.pc = a;
      if (kind == 1) {  // B
        if (index.count(to) && f.seen.count(to)) go(to, 0);
        else runtime_call(g, F_CALL, to), g.c.op(0x0f);
        ended = true;
        native++;
        break;
      }
      if (kind == 2 || kind == 6) {  // BL BLR
        g.lget(ST), g.k64((int64_t) (a + 4)), g.mem(0x37, XOFF + 16 * 30, 3);
        if (kind == 2) runtime_call(g, F_CALL, to);
        else {
          g.x(bits(w, 9, 5)), g.lset(T4);  // (before X30 changes: BLR X30)
          g.lget(ARENA), g.lget(ST), g.lget(T4), g.lget(LIB), g.call(F_CALL);
        }
        native++;
        continue;
      }
      if (kind == 3) {
        if ((w & 0xff000010) == 0x54000000) {
          g.cond(w & 15);
        } else if ((w & 0x7e000000) == 0x34000000) {  // CBZ CBNZ
          g.xw(w & 31, w >> 31), g.c.op(0x50);
          if (w >> 24 & 1) g.c.op(0x45);
        } else {  // TBZ TBNZ
          const int b = (w >> 31) << 5 | bits(w, 23, 19);
          g.x(w & 31), g.k64(b), g.c.op(0x88), g.k64(1), g.c.op(0x83), g.c.op(0xa7);
          if (!(w >> 24 & 1)) g.c.op(0x45);
        }
        g.c.op(0x04), g.c.op(0x40);
        if (index.count(to)) go(to, 1);
        else runtime_call(g, F_CALL, to), g.c.op(0x0f);
        g.c.op(0x0b);
        native++;
        continue;
      }
      if (kind == 4) {
        g.lget(ST), g.x(bits(w, 9, 5)), g.mem(0x37, PCOFF, 3);  // PC: where it returns (a change of stack goes by it)
        if (f.restore) g.lget(ST), g.call(F_RESUME);  // the registers are loaded: go to X30 in the frame that has it
        g.c.op(0x0f), ended = true, native++;
        break;
      }
      if (kind == 5) {  // BR: to an entry of this function, a jump here; else through the runtime (which may add it)
        g.x(bits(w, 9, 5)), g.lset(T4);
        for (uint64_t e : f.entries)
          if (index.count(e)) {
            g.lget(T4), g.k64((int64_t) e), g.c.op(0x51), g.c.op(0x04), g.c.op(0x40), go(e, 1), g.c.op(0x0b);
          }
        g.lget(ARENA), g.lget(ST), g.lget(T4), g.lget(LIB), g.call(F_JUMP), g.c.op(0x0f), ended = true, native++;
        break;
      }
      const size_t mark = g.c.b.size();
      if (insn(g, w)) {
        native++;
      } else {
        g.c.b.resize(mark);
        g.lget(ST), g.k64((int64_t) a), g.k32((int32_t) w), g.call(F_SLOW);
        slow++;
      }
    }
    if (!ended) {
      if (index.count(a) && f.seen.count(a)) {
        if (index[a] != k + 1) go(a, 0);  // else the next block, by falling through
      } else {
        runtime_call(g, F_CALL, a), g.c.op(0x0f);  // past what was found
      }
    }
    if (k < n - 1) g.c.op(0x0b);  // the end of block k+1: the next block's code follows
  }
  g.c.op(0x0b);  // loop
  g.c.op(0x00);  // (each block ends with a branch or a return)
  g.c.op(0x0b);
  // Guarded or switching: the function in the table calls ecv_guard or ecv_same_stack with the body, the next slot.
  const bool wrapped = f.guarded || f.switches;
  const int nf = wrapped ? 2 : 1;

  // The module: a dylink.0 section for the loader, imports, one function in the table at __table_base.
  Out m;
  m.b = {0, 'a', 's', 'm', 1, 0, 0, 0};
  auto section = [&](uint8_t id, const Out &body) { m.op(id), m.bytes(body); };
  {
    Out s, info;
    s.str("dylink.0");
    info.u(16), info.u(4), info.u(nf), info.u(0);  // memory 16 bytes (unused), alignment, its table slots
    s.op(1), s.bytes(info);
    section(0, s);
  }
  {
    Out t;
    t.u(6);
    t.op(0x60), t.u(4), t.op(0x7f), t.op(0x7f), t.op(0x7e), t.op(0x7f), t.u(0);  // 0: (arena, st, pc, lib)
    t.op(0x60), t.u(3), t.op(0x7f), t.op(0x7e), t.op(0x7f), t.u(0);              // 1: slow (st, pc, word)
    t.op(0x60), t.u(3), t.op(0x7e), t.op(0x7e), t.op(0x7f), t.u(1), t.op(0x7e);  // 2: mulh (a, b, signed) -> i64
    t.op(0x60), t.u(2), t.op(0x7f), t.op(0x7e), t.u(1), t.op(0x7e);              // 3: op1 (kind, x) -> i64
    t.op(0x60), t.u(5), t.op(0x7f), t.op(0x7f), t.op(0x7f), t.op(0x7e), t.op(0x7f), t.u(0);  // 4: ecv_guard (body, ...)
    t.op(0x60), t.u(1), t.op(0x7f), t.u(0);                                      // 5: ecv_resume (st)
    section(1, t);
  }
  {
    Out im;
    im.u(4 + NIMPORTS);
    im.str("env"), im.str("memory"), im.op(2), im.op(3), im.u(0), im.u(65536);
    im.str("env"), im.str("__indirect_function_table"), im.op(1), im.op(0x70), im.op(0), im.u(0);
    im.str("env"), im.str("__memory_base"), im.op(3), im.op(0x7f), im.op(0);
    im.str("env"), im.str("__table_base"), im.op(3), im.op(0x7f), im.op(0);
    const char *names[] = {"__remill_function_call", "__remill_jump", "ecv_jit_slow", "ecv_jit_mulh", "ecv_jit_op1",
                           "ecv_guard", "ecv_resume", "ecv_same_stack"};
    const int types[] = {0, 0, 1, 2, 3, 4, 5, 4};
    for (int i = 0; i < NIMPORTS; i++) im.str("env"), im.str(names[i]), im.op(0), im.u(types[i]);
    section(2, im);
  }
  {
    Out fs;
    fs.u(nf);
    for (int i = 0; i < nf; i++) fs.u(0);
    section(3, fs);
  }
  {
    Out el;
    el.u(1), el.u(0), el.op(0x23), el.u(1), el.op(0x0b), el.u(nf);  // at global 1, __table_base
    for (int i = 0; i < nf; i++) el.u(NIMPORTS + i);
    section(9, el);
  }
  {
    Out body, code;
    body.u(2), body.u(1), body.op(0x7f), body.u(NLOCALS - BB - 1), body.op(0x7e);
    body.b.insert(body.b.end(), g.c.b.begin(), g.c.b.end());
    code.u(nf);
    if (wrapped) {  // ecv_guard or ecv_same_stack (__table_base + 1, arena, st, pc, lib)
      Out w;
      w.u(0), w.op(0x23), w.u(1), w.op(0x41), w.s(1), w.op(0x6a);
      for (int i = 0; i < 4; i++) w.op(0x20), w.u(i);
      w.op(0x10), w.u(f.guarded ? F_GUARD : F_SAME_STACK), w.op(0x0b);
      code.bytes(w);
    }
    code.bytes(body);
    section(10, code);
  }
  return m.b;
}

static size_t total_native, total_slow, total_functions, total_bytes;
static double total_ms;

}  // namespace jit

// What the JIT's modules import from the program: exported whenever the JIT is built in (not in rt/exports.txt).
extern "C" {
// An instruction the JIT has no translation for, when it runs.
EMSCRIPTEN_KEEPALIVE void ecv_jit_slow(State *st, uint64_t pc, uint32_t w) {
  st->gpr.pc.qword = pc;
  if (ecv_interp(st, w, false)) return;
  if (ecv_untranslated) ecv_untranslated(w);
  else die("jit: no translation of the instruction %08x at 0x%llx", w, (unsigned long long) pc);
}
EMSCRIPTEN_KEEPALIVE uint64_t ecv_jit_mulh(uint64_t a, uint64_t b, int sgn) {
  if (sgn) return (uint64_t) (((__int128) (int64_t) a * (int64_t) b) >> 64);
  return (uint64_t) (((unsigned __int128) a * b) >> 64);
}
EMSCRIPTEN_KEEPALIVE uint64_t ecv_jit_op1(int kind, uint64_t x) {
  switch (kind) {
    case jit::RBIT32: return __builtin_bitreverse32((uint32_t) x);
    case jit::RBIT64: return __builtin_bitreverse64(x);
    case jit::REV16: return ((x & 0x00ff00ff00ff00ffULL) << 8) | ((x >> 8) & 0x00ff00ff00ff00ffULL);
    case jit::REV32_IN64: return ((uint64_t) __builtin_bswap32((uint32_t) (x >> 32)) << 32) | __builtin_bswap32((uint32_t) x);
    case jit::REV64: return __builtin_bswap64(x);
    case jit::REV_W: return __builtin_bswap32((uint32_t) x);
  }
  return 0;
}
// What the JIT did so far (for tests).
void ecv_jit_stats(size_t *functions, size_t *native, size_t *slow, size_t *bytes, double *ms) {
  *functions = jit::total_functions, *native = jit::total_native, *slow = jit::total_slow, *bytes = jit::total_bytes,
  *ms = jit::total_ms;
}
}

// What the JIT would make of a library's code, without running it: each word of its code sections counted as
// translated (native), left to the interpreter (slow) or unknown, and the unknown ones by their top 11 bits.
extern "C" void ecv_jit_scan(const uint8_t *elf, size_t size, size_t counts[3], FILE *report) {
  uint64_t phoff, shoff;
  uint16_t phentsize, phnum, shentsize, shnum;
  memcpy(&phoff, elf + 0x20, 8), memcpy(&shoff, elf + 0x28, 8), memcpy(&phentsize, elf + 0x36, 2),
      memcpy(&phnum, elf + 0x38, 2), memcpy(&shentsize, elf + 0x3a, 2), memcpy(&shnum, elf + 0x3c, 2);
  auto at = [&](uint64_t va) -> const uint8_t * {  // a virtual address in the file
    for (int i = 0; i < phnum; i++) {
      const uint8_t *ph = elf + phoff + (size_t) i * phentsize;
      uint32_t type;
      uint64_t off, vaddr, filesz;
      memcpy(&type, ph, 4), memcpy(&off, ph + 8, 8), memcpy(&vaddr, ph + 0x10, 8), memcpy(&filesz, ph + 0x20, 8);
      if (type == 1 && va >= vaddr && va + 4 <= vaddr + filesz && off + (va - vaddr) + 4 <= size) return elf + off + (va - vaddr);
    }
    return nullptr;
  };
  std::map<uint64_t, uint64_t> fns;  // the code sections (SHF_EXECINSTR): start, size
  for (int i = 0; i < shnum; i++) {
    const uint8_t *sh = elf + shoff + (size_t) i * shentsize;
    uint64_t flags, addr, sz;
    memcpy(&flags, sh + 8, 8), memcpy(&addr, sh + 0x10, 8), memcpy(&sz, sh + 0x20, 8);
    if (flags & 4) fns[addr] = sz;
  }
  std::map<uint32_t, std::pair<size_t, uint32_t>> unknown;  // top bits: count, an example
  counts[0] = counts[1] = counts[2] = 0;
  uint64_t done = 0;  // aliases: a word once
  for (auto [start, fsize] : fns)
    for (uint64_t a = std::max(start, done); a < start + fsize; a += 4) {
      const uint8_t *p = at(a);
      if (!p) break;
      uint32_t w;
      memcpy(&w, p, 4);
      uint64_t to;
      jit::Gen g;
      g.pc = a;
      if (jit::branch(w, a, to) || jit::insn(g, w)) counts[0]++;
      else if (static State scratch; ecv_interp(&scratch, w, true)) counts[1]++;
      else {
        counts[2]++;
        auto &u = unknown[w >> 21];
        if (!u.first++) u.second = w;
      }
      done = a + 4;
    }
  if (!report) return;
  std::vector<std::pair<size_t, uint32_t>> by;
  for (auto &[top, u] : unknown) by.push_back({u.first, u.second});
  std::sort(by.rbegin(), by.rend());
  for (size_t i = 0; i < by.size() && i < 40; i++) fprintf(report, "  %8zu  like %08x\n", by[i].first, by[i].second);
}

namespace jit {
struct Compiled {
  EcvFunc fn, body;  // body: without ecv_guard, for an entry other than the start (fn's guard is the frame's own, upstream)
  uint64_t entry;
  std::set<uint64_t> entries;
};
static std::unordered_map<uint64_t, Compiled *> by_entry;  // every address a function may be entered at: its newest version
static std::unordered_map<uint64_t, Compiled *> owner;     // an instruction: the first function found to have it
}  // namespace jit

// The function at addr in l, translated now if it is not yet. An address inside a function translated already (the target
// of an indirect jump: a case of a switch) makes that function again, with one more entry. Each thread keeps those it has
// met.
static EcvFunc jit_function(ecv_lib *l, uint64_t addr) {
  static thread_local std::unordered_map<uint64_t, EcvFunc> mine;
  auto it = mine.find(addr);
  if (it != mine.end()) return it->second;
  std::lock_guard<std::mutex> g(module_lock);
  auto at = jit::by_entry.find(addr);
  if (at != jit::by_entry.end()) return mine[addr] = addr == at->second->entry ? at->second->fn : at->second->body;
  timespec t0, t1;
  clock_gettime(CLOCK_MONOTONIC, &t0);
  // Inside a function: the one whose FDE has it, or else the first one found to have it.
  uint64_t start = addr;
  const std::set<uint64_t> *before = nullptr;
  if (!jit::starts(l).count(addr)) {
    const auto &ranges = jit::eh_of(l).ranges;
    auto r = ranges.upper_bound(addr);
    if (r != ranges.begin() && addr < (--r)->second) start = r->first;
    else if (auto o = jit::owner.find(addr); o != jit::owner.end()) start = o->second->entry;
    if (auto c = jit::by_entry.find(start); c != jit::by_entry.end()) before = &c->second->entries;
  }
  jit::Fn f{l, start, {}, {}, {}};
  if (before) f.entries = *before;
  f.entries.insert(addr);
  size_t native = 0, slow = 0;
  std::vector<uint8_t> code = jit::compile(f, native, slow);
  auto *bytes = (uint8_t *) malloc(code.size());  // kept: each thread compiles it
  memcpy(bytes, code.data(), code.size());
  attach_modules();
  char name[64];
  snprintf(name, sizeof name, "jit 0x%llx", (unsigned long long) addr);
  const int n = add_module(bytes, code.size(), name, -1);
  modules_here = n + 1;
  module_count.store(n + 1, std::memory_order_release);
  const auto fn = (EcvFunc) (uintptr_t) modules[n].table;
  auto *c = new jit::Compiled{fn, f.guarded || f.switches ? (EcvFunc) ((uintptr_t) fn + 1) : fn, f.entry, f.entries};
  for (uint64_t e : f.entries) jit::by_entry[e] = c;
  jit::by_entry[f.entry] = c;
  for (uint64_t a : f.seen) jit::owner.emplace(a, c);
  clock_gettime(CLOCK_MONOTONIC, &t1);
  static const bool trace = getenv("ECV_JIT_TRACE");
  if (trace)
    fprintf(stderr, "jit: %s+0x%llx%s: %zu instructions (%zu to the interpreter), %zu blocks, %zu entries, %zu bytes%s%s%s\n",
            l->d->name, (unsigned long long) (f.entry - l->base), f.entry == addr ? "" : " again", native + slow, slow,
            f.leaders.size(), f.entries.size(), code.size(), f.guarded ? ", guarded" : "", f.switches ? ", may switch" : "",
            f.restore ? ", restores" : "");
  if (trace)
    fprintf(stderr, "jit: so far %zu functions, %zu instructions (%zu to the interpreter), %zu bytes of wasm, %.1f ms\n",
            jit::total_functions + 1, jit::total_native + native + jit::total_slow + slow, jit::total_slow + slow,
            jit::total_bytes + code.size(), jit::total_ms + (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6);
  jit::total_functions++, jit::total_native += native, jit::total_slow += slow, jit::total_bytes += code.size();
  jit::total_ms += (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
  return mine[addr] = addr == f.entry ? c->fn : c->body;
}
#endif

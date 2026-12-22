// Part of bytecode_jit.cpp's Translator (included in the class): JDK methods compiled in place of their call,
// and volatile fields. Nothing here can park the thread or let a GC run but the real call, where it is made.

  // ---- atomics. The form for a type: int and references, long, byte, short (WjitInline's op:: atomic_*).
  static uint32_t form(char t) { return t == 'J' || t == 'D' ? 1 : t == 'Z' || t == 'B' ? 2 : t == 'C' || t == 'S' ? 3 : 0; }
  void atomic(uint32_t what, char t, uint32_t offset) {
    static const uint32_t align[] = {2, 3, 0, 1};
    u8(op::prefix_fe); body_.u32(what + form(t)); body_.u32(align[form(t)]); body_.u32(offset);
  }
  // The value on the wasm stack from what an atomic reads (zero-extended bits) to the Java type, and back.
  void from_bits(char t) {
    if (t == 'F') u8(op::f32_reinterpret_i32);
    else if (t == 'D') u8(op::f64_reinterpret_i64);
    else if (t == 'B') u8(op::i32_extend8_s);
    else if (t == 'S') u8(op::i32_extend16_s);
  }
  void to_bits(char t) {
    if (t == 'F') u8(op::i32_reinterpret_f32);
    else if (t == 'D') u8(op::i64_reinterpret_f64);
    else if (t == 'Z') { i32c(1); u8(op::i32_and); }
  }
  // As a compareAndSet compares them: zero-extended.
  void compared(char t) {
    if (t == 'B') { i32c(0xff); u8(op::i32_and); }
    else if (t == 'S') { i32c(0xffff); u8(op::i32_and); }
  }

  // A resolved volatile field: sequentially consistent, as the interpreter's.
  bool volatile_field(const Insn& i, const St& pre, const std::vector<char>& p, const WjitInline& r) {
    const std::vector<char>& s = pre.stack;
    int d = (int) s.size();
    bool store = i.op == PUTFIELD || i.op == PUTSTATIC, ref = is_ref(r.t);
    if (store && ref && m_.layout.card_shift == 0) return false;
    if (i.op == GETSTATIC || i.op == PUTSTATIC) { oop_at(r.a); set(ta_); }
    else { read(s, store ? d - 2 : d - 1); set(ta_); null_check(i.bci, ta_, s); }
    if (!store) {
      get(ta_); atomic(op::atomic_load, r.t, r.b); from_bits(r.t);
      write(p, (int) p.size() - 1);
      return true;
    }
    if (ref) { get(ta_); i32c((int32_t) r.b); u8(op::i32_add); set(ta_); }
    get(ta_); read(s, d - 1); to_bits(r.t); atomic(op::atomic_store, r.t, ref ? 0 : r.b);
    if (ref) card_mark(ta_);
    return true;
  }

  // The call i, whose meaning r names; false: nothing emitted, the caller of this makes the real call.
  bool intrinsic(const Insn& i, const St& pre, const std::vector<char>& p, const WjitInline& r) {
    const std::vector<char>& s = pre.stack;
    const Layout& l = m_.layout;
    int d = (int) s.size(), at = d - (int) i.pops.size();  // the first argument, and where the result goes
    switch (r.kind) {
      case WJIT_BITS:
        read(s, d - 1);
        u8(s[d - 1] == 'F' ? op::i32_reinterpret_f32 : s[d - 1] == 'D' ? op::i64_reinterpret_f64
           : s[d - 1] == 'I' ? op::f32_reinterpret_i32 : op::f64_reinterpret_i64);
        write(p, d - 1);
        return true;
      case WJIT_GET_CLASS:
        if (l.klass < 0) return false;
        read(s, d - 1); set(ta_);
        null_check(i.bci, ta_, s);
        klass_of(ta_); mem(op::i32_load, 2, (uint32_t) l.klass_mirror); mem(op::i32_load, 2, 0); write(p, d - 1);
        return true;
      default: break;
    }
    // The object and offset of an Unsafe method, its first arguments: the address into ta_ (the Unsafe itself checked).
    auto address = [&] {
      read(s, at); set(ta_); null_check(i.bci, ta_, s);
      read(s, at + 1); read(s, at + 2); u8(op::i32_wrap_i64); u8(op::i32_add); set(ta_);
    };
    auto otherwise_call = [&] { otherwise(); invoke(i, pre, p, r.a); close(); };
    bool ref = is_ref(r.t), wide = r.t == 'J' || r.t == 'D';
    bool stores = r.b == WJIT_I_STORE || (r.b >= WJIT_I_CAS && r.b <= WJIT_I_GET_SET);
    if (ref && stores && l.card_shift == 0) return false;
    switch (r.b) {
      case WJIT_I_LOAD:
        address();
        get(ta_);
        if (r.d) { atomic(op::atomic_load, r.t, 0); from_bits(r.t); } else unaligned(r.t, false);
        if (r.t == 'Z') { i32c(0); u8(op::i32_ne); }
        write(p, at);
        return true;
      case WJIT_I_STORE:
        address();
        get(ta_); read(s, at + 3);
        if (r.d) { to_bits(r.t); atomic(op::atomic_store, r.t, 0); }
        else { if (r.t == 'Z') to_bits(r.t); unaligned(r.t, true); }
        if (ref) card_mark(ta_);
        return true;
      case WJIT_I_CAS: case WJIT_I_EXCHANGE:
        address();
        get(ta_); read(s, at + 3); compared(r.t); read(s, at + 4);
        atomic(op::atomic_cmpxchg, r.t, 0);
        if (r.b == WJIT_I_CAS) { read(s, at + 3); compared(r.t); u8(wide ? op::i64_eq : op::i32_eq); }
        else from_bits(r.t);
        write(p, at);
        if (ref) card_mark(ta_);
        return true;
      case WJIT_I_GET_ADD: case WJIT_I_GET_SET:
        address();
        get(ta_); read(s, at + 3);
        atomic(r.b == WJIT_I_GET_ADD ? op::atomic_add : op::atomic_xchg, r.t, 0);
        from_bits(r.t);
        write(p, at);
        if (ref) card_mark(ta_);
        return true;
      case WJIT_I_FENCE:
        read(s, at); set(ta_); null_check(i.bci, ta_, s);
        u8(op::prefix_fe); body_.u32(op::atomic_fence); u8(0x00);
        return true;
      case WJIT_I_THREAD:  // AotFrame's first word: the thread; its oop handle; the oop
        get(P_FRAME); mem(op::i32_load, 2, 0); mem(op::i32_load, 2, r.c); mem(op::i32_load, 2, 0);
        write(p, at);
        return true;
      case WJIT_I_UNARY:
        read(s, at); u8((uint8_t) r.c);
        if (r.d) u8(op::i32_wrap_i64);
        write(p, at);
        return true;
      case WJIT_I_BINARY: read(s, at); read(s, at + 1); u8((uint8_t) r.c); write(p, at); return true;
      case WJIT_I_CHOOSE:
        read(s, at); read(s, at + 1); read(s, at); read(s, at + 1); u8((uint8_t) r.c); u8(op::select);
        write(p, at);
        return true;
      case WJIT_I_ABS:
        if (wide) { i64c(0); read(s, at); u8(op::i64_sub); } else { i32c(0); read(s, at); u8(op::i32_sub); }
        read(s, at);
        read(s, at); if (wide) { i64c(0); u8(op::i64_lt_s); } else { i32c(0); u8(op::i32_lt_s); }
        u8(op::select);
        write(p, at);
        return true;
      case WJIT_I_SWAP: swap_bytes(s, p, at, r.t); return true;
      case WJIT_I_HASH: {  // from the mark word, unless a monitor is there (10 in its last bits) or no hash yet
        bool guarded = (r.a & 1) != 0;
        if (guarded && l.klass < 0) return false;
        i32c(0); set(tk_);
        read(s, at); set(ta_);
        get(ta_);
        open_if();
        if (guarded) { klass_of(ta_); mem(op::i32_load, 2, r.a - 1); i32c((int32_t) r.c); u8(op::i32_eq); open_if(); }
        get(ta_); mem(op::i32_load, 2, 0); set(ti_);
        get(ti_); i32c((int32_t) r.d); u8(op::i32_shr_u); i32c(0);
        get(ti_); i32c(3); u8(op::i32_and); i32c(2); u8(op::i32_ne);
        u8(op::select); set(tk_);
        if (guarded) close();
        close();
        get(tk_);
        open_if(); get(tk_); write(p, at); otherwise_call();
        return true;
      }
      case WJIT_I_FIELD: case WJIT_I_FIELD_IS:
        read(s, at); set(ta_); null_check(i.bci, ta_, s);
        get(ta_); mem(op::i32_load, 2, r.c);
        if (r.b == WJIT_I_FIELD_IS) { read(s, at + 1); u8(op::i32_eq); }
        write(p, at);
        return true;
      case WJIT_I_CHECK_INDEX:
        read(s, at);
        if (wide) { i64c(0); u8(op::i64_ge_s); } else { i32c(0); u8(op::i32_ge_s); }
        read(s, at); read(s, at + 1); u8(wide ? op::i64_lt_s : op::i32_lt_s);
        u8(op::i32_and);
        open_if(); read(s, at); write(p, at); otherwise_call();
        return true;
      case WJIT_I_CHAR: case WJIT_I_PUT_CHAR: {  // an index below half the length (a null's is not read as an array's)
        read(s, at); set(ta_); read(s, at + 1); set(ti_);
        i32c(0); set(tk_);
        get(ta_); open_if();
        get(ti_); get(ta_); mem(op::i32_load, 2, (uint32_t) l.array_length); i32c(1); u8(op::i32_shr_u); u8(op::i32_lt_u); set(tk_);
        close();
        get(tk_); open_if();
        get(ta_); get(ti_); i32c(1); u8(op::i32_shl); u8(op::i32_add);
        if (r.b == WJIT_I_CHAR) { mem(op::i32_load16_u, 0, (uint32_t) l.base_b); write(p, at); }
        else { read(s, at + 2); mem(op::i32_store16, 0, (uint32_t) l.base_b); }
        otherwise_call();
        return true;
      }
      case WJIT_I_LEAF: return leaf(i, pre, p, r, at);
      case WJIT_I_MATH: {
        bool f32 = d > at && s[at] == 'F';
        for (int x = at; x < d; x++) { read(s, x); if (f32) u8(op::f64_promote_f32); }
        if (d == at) { i64c(0); u8(op::f64_reinterpret_i64); }
        i32c((int32_t) r.c);
        u8(op::call_indirect); body_.u32(d - at <= 1 ? m_.math1 : d - at == 2 ? m_.math2 : m_.math3); u8(0x00);
        if (f32) u8(op::f32_demote_f64);
        if (d == at) u8(op::i64_reinterpret_f64);
        write(p, at);
        return true;
      }
      default: return false;
    }
  }
  // An access where the offset may be any (Unsafe): no alignment promised.
  void unaligned(char t, bool store) {
    uint8_t o;
    switch (t) {
      case 'Z': o = store ? op::i32_store8 : op::i32_load8_u; break;
      case 'B': o = store ? op::i32_store8 : op::i32_load8_s; break;
      case 'C': o = store ? op::i32_store16 : op::i32_load16_u; break;
      case 'S': o = store ? op::i32_store16 : op::i32_load16_s; break;
      case 'J': o = store ? op::i64_store : op::i64_load; break;
      case 'F': o = store ? op::f32_store : op::f32_load; break;
      case 'D': o = store ? op::f64_store : op::f64_load; break;
      default: o = store ? op::i32_store : op::i32_load; break;
    }
    mem(o, 0, 0);
  }
  void swap_bytes(const std::vector<char>& s, const std::vector<char>& p, int at, char t) {
    if (t == 'I') {
      read(s, at); i32c(8); u8(op::i32_rotl); i32c(0x00ff00ff); u8(op::i32_and);
      read(s, at); i32c(24); u8(op::i32_rotl); i32c((int32_t) 0xff00ff00); u8(op::i32_and);
      u8(op::i32_or);
      write(p, at);
    } else if (t == 'J') {  // the bytes of each short, the shorts of each int, then the ints
      for (int k = 0; k < 2; k++) {
        int64_t mask = k ? 0x0000ffff0000ffffll : 0x00ff00ff00ff00ffll;
        int n = k ? 16 : 8;
        read(p, at); i64c(mask); u8(op::i64_and); i64c(n); u8(op::i64_shl);
        read(p, at); i64c(n); u8(op::i64_shr_u); i64c(mask); u8(op::i64_and);
        u8(op::i64_or);
        write(p, at);
      }
      read(p, at); i64c(32); u8(op::i64_rotl); write(p, at);
    } else {
      read(s, at); i32c(8); u8(op::i32_shl);
      read(s, at); i32c(8); u8(op::i32_shr_u); i32c(0xff); u8(op::i32_and);
      u8(op::i32_or);
      if (t == 'S') u8(op::i32_extend16_s); else { i32c(0xffff); u8(op::i32_and); }
      write(p, at);
    }
  }
  // A C function on the arguments, or the real call.
  static constexpr int leaf_takes = 6;
  bool leaf(const Insn& i, const St& pre, const std::vector<char>& p, const WjitInline& r, int at) {
    const std::vector<char>& s = pre.stack;
    int n = (int) s.size() - at;
    bool guarded = (r.d & WJIT_LEAF_GUARD) != 0;
    if (n > leaf_takes || (guarded && ((r.a & 1) == 0 || m_.layout.klass < 0))) return false;
    for (int x = 0; x < n; x++) if (s[at + x] == 'F' || s[at + x] == 'D') return false;
    int checks = 0;
    for (int x = 0; x < n; x++) {
      if (!(r.d >> x & 1)) continue;
      read(s, at + x); i32c(0); u8(op::i32_ne);
      if (checks++) u8(op::i32_and);
    }
    auto run = [&] {
      for (int x = 0; x < leaf_takes; x++) {
        if (x >= n) { i32c(0); continue; }
        read(s, at + x);
        if (s[at + x] == 'J') u8(op::i32_wrap_i64);
      }
      i32c((int32_t) r.c);
      u8(op::call_indirect); body_.u32(m_.leaf); u8(0x00);
    };
    if ((r.d & WJIT_LEAF_RESULT) == WJIT_LEAF_VALUE) {
      if (checks) open_if();
      run(); write(p, at);
      if (checks) { otherwise(); invoke(i, pre, p, r.a); close(); }
      return true;
    }
    // It answers whether it did it: the real call, unless it is run and says so.
    i32c(0); set(ti_);
    if (guarded) {
      read(s, at); set(ta_);
      get(ta_); open_if();
      klass_of(ta_); mem(op::i32_load, 2, r.a - 1); i32c((int32_t) r.m); u8(op::i32_eq); open_if();
      run(); set(ti_);
      close(); close();
    } else {
      if (checks) open_if();
      run(); set(ti_);
      if (checks) close();
    }
    get(ti_); open_if();
    if ((r.d & WJIT_LEAF_RESULT) == WJIT_LEAF_REF) { get(ti_); write(p, at); }
    otherwise(); invoke(i, pre, p, r.a); close();
    return true;
  }

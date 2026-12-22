// Part of bytecode_jit.cpp's Translator (included in the class): JDK methods compiled in place of their call.

  // The call i, whose meaning r.kind names; false: nothing emitted, the caller of this does it.
  bool intrinsic(const Insn& i, const St& pre, const std::vector<char>& p, const WjitInline& r) {
    const std::vector<char>& s = pre.stack;
    const Layout& l = m_.layout;
    int d = (int) s.size();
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
      default: return false;
    }
  }

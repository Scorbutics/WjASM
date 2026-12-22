// Part of bytecode_jit.cpp's Translator (included in the class): allocation and monitors in place.

  // WJIT_NEW: in the thread's buffer; false: nothing emitted, the helper does it.
  bool new_object(const Insn& i, const St& pre, const std::vector<char>& p, const WjitInline& r) {
    const Layout& l = m_.layout;
    int d = (int) pre.stack.size();
    if (l.klass != 4 || l.tlab_top < 0 || r.b < 8 || r.b > 128 || r.b % 8 != 0) return false;
    get(P_FRAME); mem(op::i32_load, 2, 0); set(tk_);  // AotFrame's first word: the thread
    get(tk_); mem(op::i32_load, 2, (uint32_t) l.tlab_top); set(ta_);
    get(tk_); mem(op::i32_load, 2, (uint32_t) l.tlab_end); get(ta_); u8(op::i32_sub); i32c((int32_t) r.b); u8(op::i32_ge_u);
    open_if();
    get(tk_); get(ta_); i32c((int32_t) r.b); u8(op::i32_add); mem(op::i32_store, 2, (uint32_t) l.tlab_top);
    get(ta_); i32c((int32_t) l.mark); mem(op::i32_store, 2, 0);
    get(ta_); i32c((int32_t) r.a); mem(op::i32_store, 2, 4);
    for (uint32_t at = 8; at < r.b; at += 8) { get(ta_); i64c(0); mem(op::i64_store, 3, at); }
    u8(0xfe); u8(0x03); u8(0x00);  // atomic.fence: the object before any store that publishes it
    get(ta_); write(p, d);
    otherwise();
    helper(i, pre, p, 0);
    close();
    return true;
  }

// Part of bytecode_jit.cpp's Translator (included in the class): allocation and monitors in place.

  // The object just made, before any store that publishes it: a fence, where the machine may reorder stores.
  void publish() {
    if (m_.layout.weak_memory != 0) { oop_at(m_.layout.weak_memory); open_if(); }
    u8(op::prefix_fe); u8(op::atomic_fence); u8(0x00);
    if (m_.layout.weak_memory != 0) close();
  }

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
    publish();
    get(ta_); write(p, d);
    otherwise();
    helper(i, pre, p, 0);
    close();
    return true;
  }

  // The leaf (jit_alloc.inline.hpp's jit_leaf): no safepoint, no exception. What it cannot do it answers 0 to, having
  // changed nothing, and the helper runs the bytecode. Shared code for what is too long to repeat at each place.
  template <typename A, typename B> void leaf(uint32_t what, A a, B b) {
    get(P_FRAME); i32c((int32_t) what); a(); b(); call(m_.vm_leaf);
  }

  // WJIT_NEW_ARRAY: in the thread's buffer.
  bool new_array(const Insn& i, const St& pre, const std::vector<char>& p, const WjitInline& r) {
    int d = (int) pre.stack.size();
    leaf(WJIT_LEAF_ARRAY | r.c << 4 | r.b << 8, [&] { i32c((int32_t) r.a); }, [&] { read(pre.stack, d - 1); }); set(ta_);
    get(ta_);
    open_if(); get(ta_); write(p, d - 1);
    otherwise(); helper(i, pre, p, 1);
    close();
    return true;
  }

  // An aastore's class check, 1 or 0 on the wasm stack: the class of the value (tw_) has the element class of the
  // array (ta_) among its supers, where the element class says to look: exact for a class (its own place in the
  // display; Object's holds Object in every class), a hit only for an interface (the last one found: the helper puts
  // it there).
  void store_check() {
    klass_of(ta_); mem(op::i32_load, 2, (uint32_t) m_.layout.element_klass); set(tk_);
    klass_of(tw_); get(tk_); mem(op::i32_load, 2, (uint32_t) m_.layout.super_check_offset); u8(op::i32_add); mem(op::i32_load, 2, 0);
    get(tk_); u8(op::i32_eq);
  }
  // The class in tk_ has the interface (or array of interfaces) r.a among its supers: 1 or 0, exact.
  void secondary_check(const WjitInline& r) { leaf(WJIT_LEAF_SUPER, [&] { get(tk_); }, [&] { i32c((int32_t) r.a); }); }

  // LOCKS. A monitor's slot in the frame (BasicObjectLock) is the interpreter's: a GC, a stack walk, an exception, a
  // bail-out find it there. The leaf does C1's fast_lock and fast_unlock (MacroAssembler): the object's mark from
  // unlocked to fast-locked, and the object on the thread's lock stack, or there again when it is already its top.
  void monitor(const Insn& i, const St& pre, const std::vector<char>& p) {
    if (!m_.layout.locks) { helper(i, pre, p, 1); return; }
    leaf(i.op == MONITORENTER ? WJIT_LEAF_LOCK : WJIT_LEAF_UNLOCK, [&] { read(pre.stack, (int) pre.stack.size() - 1); }, [&] { i32c(0); });
    u8(op::i32_eqz);
    open_if(); helper(i, pre, p, 1); close();
  }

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

  // The constant int the instruction before i pushes, when nothing else can lead to i.
  bool constant_before(const Insn& i, int& v) const {
    size_t x = at_.at(i.bci);
    if (x == 0 || block_of_.count(i.bci)) return false;
    const Insn& c = insns_[x - 1];
    if (c.op >= ICONST_M1 && c.op <= ICONST_5) v = c.op - ICONST_M1 - 1;
    else if (c.op == BIPUSH || c.op == SIPUSH) v = c.a;
    else return false;
    return true;
  }
  // WJIT_NEW_ARRAY: the same for an array. A length the buffer cannot hold, or negative: the helper. The bound is
  // C1's (max_array_allocation_length): below it the size does not overflow.
  bool new_array(const Insn& i, const St& pre, const std::vector<char>& p, const WjitInline& r) {
    const Layout& l = m_.layout;
    int d = (int) pre.stack.size();
    if (l.klass != 4 || l.array_length != 8 || l.tlab_top < 0 || r.b < 12) return false;
    const int32_t longest = 0x00ffffff, by_words = 256;  // by_words: beyond, the engine's own fill
    int length = -1;
    bool known = constant_before(i, length);
    if (known && (length < 0 || length > longest)) return false;
    int32_t size = known ? (int32_t) ((r.b + ((uint32_t) length << r.c) + 7) & ~7u) : 0;
    u8(op::block); u8(op::void_); nest_++;
    if (!known) {
      read(pre.stack, d - 1); set(ti_);
      get(ti_); i32c(longest); u8(op::i32_gt_u); u8(op::i32_eqz);
      open_if();
      get(ti_); if (r.c) { i32c((int32_t) r.c); u8(op::i32_shl); }
      i32c((int32_t) r.b + 7); u8(op::i32_add); i32c(-8); u8(op::i32_and); set(tw_);
    }
    auto bytes = [&] { if (known) i32c(size); else get(tw_); };
    get(P_FRAME); mem(op::i32_load, 2, 0); set(tk_);
    get(tk_); mem(op::i32_load, 2, (uint32_t) l.tlab_top); set(ta_);
    get(tk_); mem(op::i32_load, 2, (uint32_t) l.tlab_end); get(ta_); u8(op::i32_sub); bytes(); u8(op::i32_ge_u);
    open_if();
    get(tk_); get(ta_); bytes(); u8(op::i32_add); mem(op::i32_store, 2, (uint32_t) l.tlab_top);
    get(ta_); i32c((int32_t) l.mark); mem(op::i32_store, 2, 0);
    get(ta_); i32c((int32_t) r.a); mem(op::i32_store, 2, 4);
    auto fill = [&] { get(ta_); i32c(8); u8(op::i32_add); i32c(0); bytes(); i32c(8); u8(op::i32_sub); sat(op::memory_fill); u8(0); };
    if (known) {
      if (size <= 128) for (int32_t at = 8; at < size; at += 8) { get(ta_); i64c(0); mem(op::i64_store, 3, (uint32_t) at); }
      else fill();
    } else {
      get(tw_); i32c(by_words); u8(op::i32_gt_u);
      open_if(); fill();
      otherwise();
      get(tw_); set(tk_);
      u8(op::loop); u8(op::void_);  // down from the end: 16 bytes at least, so the first 8 are never reached
      get(ta_); get(tk_); u8(op::i32_add); i32c(8); u8(op::i32_sub); i64c(0); mem(op::i64_store, 3, 0);
      get(tk_); i32c(8); u8(op::i32_sub); set(tk_);
      get(tk_); i32c(8); u8(op::i32_ne); u8(op::br_if); body_.u32(0);
      u8(op::end);
      close();
    }
    get(ta_); if (known) i32c(length); else get(ti_);
    mem(op::i32_store, 2, (uint32_t) l.array_length);
    publish();
    get(ta_); write(p, d - 1);
    u8(op::br); body_.u32(known ? 1 : 2);
    close();
    if (!known) close();
    helper(i, pre, p, 1);
    close();
    return true;
  }

  // An aastore's class check, 1 or 0 on the wasm stack: the value (tw_) in the array (ta_). The value's class is the
  // element class, or has it among its supers where the element class says to look: exact for a class (Object's
  // place holds Object in every class), a hit only for an interface (the last one found: the helper puts it there).
  void store_check() {
    uint32_t e = scratch(0), v = scratch(1);
    klass_of(tw_); set(v);
    klass_of(ta_); mem(op::i32_load, 2, (uint32_t) m_.layout.element_klass); set(e);
    get(v); get(e); u8(op::i32_eq);
    get(v); get(e); mem(op::i32_load, 2, (uint32_t) m_.layout.super_check_offset); u8(op::i32_add); mem(op::i32_load, 2, 0);
    get(e); u8(op::i32_eq);
    u8(op::i32_or);
  }
  // Klass::lookup_secondary_supers_table with r.a's slot known, on the class in tk_ (not r.a itself): 1 a super, 0
  // not one, 2 undecided (other classes have the slot and the next: the helper goes on).
  void secondary_check(const WjitInline& r) {
    const Layout& l = m_.layout;
    uint32_t b = scratch(0);
    get(tk_); mem(op::i32_load, 2, (uint32_t) l.secondary_bitmap); i32c(31 - (int32_t) (r.m - 1)); u8(op::i32_shl); set(b);
    get(b); i32c(0); u8(op::i32_lt_s);  // the top bit: the slot is taken
    u8(op::if_); u8(I32);
    get(tk_); mem(op::i32_load, 2, (uint32_t) l.secondary_supers);
    get(b); u8(op::i32_popcnt); i32c(2); u8(op::i32_shl); u8(op::i32_add); mem(op::i32_load, 2, 0);  // Array<Klass*>: [length, first, ...
    i32c((int32_t) r.a); u8(op::i32_eq);
    u8(op::if_); u8(I32);
    get(tk_); i32c((int32_t) r.a); mem(op::i32_store, 2, r.b);  // the class's cache of the last one found, read first
    i32c(1);
    u8(op::else_);  // another class's place: r.a may be in the next, if that is taken
    i32c(2); i32c(0);
    get(tk_); mem(op::i32_load, 2, (uint32_t) l.secondary_bitmap); i32c((int32_t) (1u << (r.m & 31))); u8(op::i32_and);
    u8(op::select);
    u8(op::end);
    u8(op::else_);
    i32c(0);
    u8(op::end);
  }

  // LOCKS. A monitor's slot in the frame (BasicObjectLock: a word of the VM's, then the object) is the interpreter's:
  // a GC, a stack walk, an exception, a bail-out find it there. The interpreter takes the free slot nearest the
  // frame's start, so in structured code the monitor at depth k has slot k; that is a guess here (St::locks), checked
  // against the slot itself: the helper, which searches, does the rest. The lock is C1's (MacroAssembler::fast_lock
  // and fast_unlock): the object's mark from unlocked to fast-locked, and the object on the thread's lock stack, or
  // there again when it is already its top. Everything else (inflated, held by another, a full lock stack, null, a
  // slot that is not the expected one) is the helper's: nothing has been written then.
  void monitor(const Insn& i, const St& pre, const std::vector<char>& p) {
    const Layout& l = m_.layout;
    bool enter = i.op == MONITORENTER;
    int taken = pre.locks - (enter ? 0 : 1);  // the slot, from the frame's start
    int slots = m_.locks_at_entry + monitors_;
    if (l.lock_stack_top == 0 || taken < m_.locks_at_entry || taken >= slots) { helper(i, pre, p, 1); return; }
    uint32_t object_at = (uint32_t) (8 * (slots - taken - 1) + 4);
    uint32_t mark = scratch(0);
    read(pre.stack, (int) pre.stack.size() - 1); set(ta_);
    get(P_FRAME); mem(op::i32_load, 2, 0); set(tk_);
    get(tk_); get(tk_); mem(op::i32_load, 2, (uint32_t) l.lock_stack_top); u8(op::i32_add); set(tw_);  // its next free entry
    u8(op::block); u8(op::void_); nest_++;  // done
    u8(op::block); u8(op::void_); nest_++;  // the helper
    auto unless = [&] { u8(op::i32_eqz); u8(op::br_if); body_.u32(0); };
    get(ta_); unless();
    if (enter) {
      get(P_SB); mem(op::i32_load, 2, object_at); u8(op::br_if); body_.u32(0);
      get(tw_); get(tk_); u8(op::i32_sub); i32c((int32_t) l.lock_stack_end); u8(op::i32_lt_u); unless();
      get(tw_); i32c(4); u8(op::i32_sub); mem(op::i32_load, 2, 0); get(ta_); u8(op::i32_ne);
      open_if();
      get(ta_); mem(op::i32_load, 2, 0); set(mark);
      get(mark); i32c(3); u8(op::i32_and); i32c(1); u8(op::i32_eq); u8(op::i32_eqz); u8(op::br_if); body_.u32(1);
      swap_mark(mark, [&] { get(mark); i32c(-4); u8(op::i32_and); });
      u8(op::i32_ne); u8(op::br_if); body_.u32(1);
      close();
      get(tw_); get(ta_); mem(op::i32_store, 2, 0);
      get(P_SB); get(ta_); mem(op::i32_store, 2, object_at);
    } else {
      get(P_SB); mem(op::i32_load, 2, object_at); get(ta_); u8(op::i32_eq); unless();
      get(tw_); i32c(4); u8(op::i32_sub); mem(op::i32_load, 2, 0); get(ta_); u8(op::i32_eq); unless();
      get(tw_); i32c(8); u8(op::i32_sub); mem(op::i32_load, 2, 0); get(ta_); u8(op::i32_ne);  // the word before the first is no object
      open_if();
      get(ta_); mem(op::i32_load, 2, 0); set(mark);
      get(mark); i32c(3); u8(op::i32_and); u8(op::br_if); body_.u32(1);
      swap_mark(mark, [&] { get(mark); i32c(1); u8(op::i32_or); });
      u8(op::i32_ne); u8(op::br_if); body_.u32(1);
      close();
      get(P_SB); i32c(0); mem(op::i32_store, 2, object_at);
    }
    get(tk_); get(tw_); get(tk_); u8(op::i32_sub); i32c(enter ? 4 : -4); u8(op::i32_add); mem(op::i32_store, 2, (uint32_t) l.lock_stack_top);
    u8(op::br); body_.u32(1);
    close();
    helper(i, pre, p, 1);
    close();
  }
  // Compare-and-swap of ta_'s mark from `mark` (then `to`): leaves what was there and `mark`, to compare.
  template <typename F> void swap_mark(uint32_t mark, F to) {
    get(ta_); get(mark); to(); u8(op::prefix_fe); mem(op::i32_atomic_cmpxchg, 2, 0); get(mark);
  }
